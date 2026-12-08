"""Check object file writers against each other, against Swift and against every reader.

A local acceptance tool, not part of CI: a full run over a folder of app scenes takes an hour or more.

Each writer is a command template with {kind}, {encoding}, {input} and {output}; a template without them runs as
`TEMPLATE convert KIND ENCODING IN OUT`. Each reader is a template with {kind} and {file}, printing the read line
(`snapshots N voxels M occupied K sum S`). Inputs are the decodable files in interop/vectors/manifest.txt plus any
extra files or directories given with --extra (object files ending in .vmaxb or .vmaxhvsb, searched recursively).
Nothing is written outside a temporary directory.

    swift build -c release --product vmax-object
    cc -std=c99 -O2 portable/c/vmax_convert.c -o vmax_convert
    cc -std=c99 -O2 portable/c/vmax_summary.c -o vmax_summary
    cargo build --release --manifest-path portable/rust/Cargo.toml --bin vmax_convert --example vmax_summary
    R=portable/rust/target/release
    python3 -I interop/convert_matrix.py \\
        --writer python="python3 -I portable/python/vmax.py" --writer c=./vmax_convert --writer rust=$R/vmax_convert \\
        --reader python="python3 -I portable/python/vmax.py read {kind} {file}" \\
        --reader c="./vmax_summary read {kind} {file}" --reader rust="$R/examples/vmax_summary read {kind} {file}" \\
        --reader swift=".build/release/vmax-object {kind} read {file}" \\
        --scene-reader python="python3 -I portable/python/vmax.py read {kind} {file}" \\
        --swift .build/release/vmax-object --extra DIR --damage 1000

For every input the tool checks that:

- every reader prints the same line, or every reader refuses it;
- every writer writes the same bytes in each encoding, or every writer refuses;
- those bytes equal Swift's, or differ only as docs/writing.md allows (LZ4 records, an LZVN block, an LZFSE stream
  past 1 MiB), and Swift refuses what the writers refuse;
- every reader reads each output back to the input's line, and every conversion between encodings round-trips;
- damaged copies of the outputs (a flipped byte or a cut) are read alike or refused by every reader. The exception is
  damage inside a property list that a lazy decoder never reaches (SPEC §9), which the tool counts on its own line.

Scenes (directories holding scene.json under --extra) are converted with `convert-scene` by every writer given as
a plain command, read with each --scene-reader, and taken compact → original → compact → original.

To check that the app reads what the writers write, add a reader built from the app's own format package with
--reader app="...". This repository does not ship one.
"""

import argparse
import hashlib
import json
import random
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "portable" / "python"))
import vmax  # noqa: E402
import vmax_records  # noqa: E402

ENCODINGS = ("compact", "original", "plist")
LAZY = re.compile(rb"repeat|duplicate|non-ASCII|above 0x7F")


def run(argv):
    p = subprocess.run(argv, capture_output=True)
    crashed = p.returncode not in (0, 1) or b"Traceback" in p.stderr or b"panicked" in p.stderr
    return p.returncode, p.stdout, p.stderr, crashed


class Matrix:
    def __init__(self, args, work):
        pairs = [w.split("=", 1) for w in args.writer]
        self.writers = [(n, c if "{" in c else c + " convert {kind} {encoding} {input} {output}") for n, c in pairs]
        self.scene_writers = [(n, c) for n, c in pairs if "{" not in c]
        self.scene_readers = [(n, c) for n, c in (r.split("=", 1) for r in args.scene_reader)]
        self.readers = [(n, c) for n, c in (r.split("=", 1) for r in args.reader)]
        self.swift = args.swift
        self.work = work
        self.failures = []
        self.counts = {}
        self.serial = 0
        self.pool = ThreadPoolExecutor(args.jobs)

    def count(self, key, n=1):
        self.counts[key] = self.counts.get(key, 0) + n

    def fail(self, message):
        self.failures.append(message)

    def path(self, name):
        self.serial += 1
        return self.work / ("%d-%s" % (self.serial, name))

    def convert(self, writer, kind, encoding, data):
        src, out = self.path("in"), self.path("out")
        src.write_bytes(data)
        argv = shlex.split(writer.format(kind=kind, encoding=encoding, input=shlex.quote(str(src)), output=shlex.quote(str(out))))
        code, _, err, crashed = run(argv)
        result = out.read_bytes() if code == 0 and out.exists() else None
        if code != 0 and out.exists():
            self.fail("%s left an output after refusing" % writer)
        src.unlink()
        if out.exists():
            out.unlink()
        return result, crashed, err

    def swift_convert(self, kind, encoding, data):
        src, out = self.path("in"), self.path("swift")
        src.write_bytes(data)
        code, _, _, _ = run([self.swift, kind, encoding, str(src), str(out)])
        result = out.read_bytes() if code == 0 else None
        src.unlink()
        if out.exists():
            out.unlink()
        return result

    def read_all(self, kind, data):
        f = self.path("read")
        f.write_bytes(data)
        jobs = []
        for name, template in self.readers:
            argv = shlex.split(template.format(kind=kind, file=shlex.quote(str(f))))
            jobs.append((name, self.pool.submit(run, argv)))
        results = [(name, j.result()) for name, j in jobs]
        f.unlink()
        return results

    def lines(self, kind, data, label):
        results = self.read_all(kind, data)
        seen = set()
        for name, (code, out, err, crashed) in results:
            if crashed:
                self.fail("%s crashed reading %s: %s" % (name, label, err[-200:]))
            seen.add(out.strip() if code == 0 else b"REFUSED")
        return seen

    def check_input(self, kind, label, data):
        want = self.lines(kind, data, label)
        if len(want) != 1:
            self.fail("readers disagree on input %s: %s" % (label, sorted(want)))
            return
        want = want.pop()
        if want == b"REFUSED":
            for name, writer in self.writers:
                for encoding in ENCODINGS:
                    got, crashed, _ = self.convert(writer, kind, encoding, data)
                    if crashed or got is not None:
                        self.fail("%s wrote %s from refused input %s" % (name, encoding, label))
            self.count("refused inputs")
            return
        firsts = {}
        for encoding in ENCODINGS:
            outputs = {}
            for name, writer in self.writers:
                got, crashed, err = self.convert(writer, kind, encoding, data)
                if crashed:
                    self.fail("%s crashed converting %s to %s: %s" % (name, label, encoding, err[-200:]))
                outputs[name] = got
            distinct = set(outputs.values())
            if len(distinct) != 1:
                self.fail("writers differ on %s → %s: %s" % (label, encoding, {n: None if o is None else len(o) for n, o in outputs.items()}))
                continue
            got = distinct.pop()
            if self.swift:
                self.compare_swift(kind, encoding, data, got, label)
            if got is None:
                self.count("refused conversions")
                continue
            self.count("identical across writers")
            seen = self.lines(kind, got, "%s → %s" % (label, encoding))
            if seen != {want}:
                self.fail("read line changed for %s → %s: %s, want %s" % (label, encoding, sorted(seen), want))
            else:
                self.count("read back by every reader")
                firsts[encoding] = got
        canon = dict(firsts)
        if "original" in canon:
            canon["compact"] = self.convert(self.writers[0][1], kind, "compact", canon["original"])[0]
            if canon["compact"] is None:
                self.fail("%s: the original output does not convert back to compact" % label)
                return firsts
            if canon["compact"] != firsts.get("compact"):
                self.count("compact inputs passed through unchanged")
        for a, first in canon.items():
            for b in canon:
                if a == b:
                    continue
                for name, writer in self.writers:
                    middle, _, _ = self.convert(writer, kind, b, first)
                    back = None if middle is None else self.convert(writer, kind, a, middle)[0]
                    if middle != canon[b] or back != first:
                        self.fail("%s: %s → %s → %s by %s does not end where it started" % (label, a, b, a, name))
                    else:
                        self.count("round trips")
        return canon

    def compare_swift(self, kind, encoding, data, got, label):
        want = self.swift_convert(kind, encoding, data)
        if want == got:
            self.count("identical to Swift" if got is not None else "refused like Swift")
            return
        if want is None or got is None:
            if want is not None and got is None and self.swift_rejects_own(kind, want):
                self.count("refused where Swift writes a file it rejects")
                return
            self.fail("Swift %s, writers %s: %s → %s" % ("refuses" if want is None else "writes", "refuse" if got is None else "write", label, encoding))
            return
        if encoding == "compact" and lz4_only(want, got):
            self.count("same as Swift except LZ4 bytes")
            return
        reason = documented_difference(encoding, want, got)
        if reason:
            self.count("same as Swift except " + reason)
            return
        self.fail("differs from Swift beyond the documented cases: %s → %s (%d vs %d bytes)" % (label, encoding, len(want), len(got)))

    def swift_rejects_own(self, kind, data):
        f = self.path("own")
        f.write_bytes(data)
        refused = run([self.swift, kind, "read", str(f)])[0] != 0
        f.unlink()
        return refused

    def scene_lines(self, scene, label):
        seen = set()
        for name, template in self.scene_readers:
            code, out, err, crashed = run(shlex.split(template.format(kind="scene", file=shlex.quote(str(scene)))))
            if crashed:
                self.fail("%s crashed reading %s: %s" % (name, label, err[-200:]))
            seen.add(out.strip() if code == 0 else b"REFUSED")
        return seen

    def convert_scene(self, label, encoding, scene):
        trees, kept = {}, None
        for name, base in self.scene_writers:
            out = self.path("scene")
            code, _, err, crashed = run(shlex.split(base) + ["convert-scene", encoding, str(scene), str(out)])
            if crashed:
                self.fail("%s crashed converting %s to %s: %s" % (name, label, encoding, err[-200:]))
            if code != 0 and out.exists():
                self.fail("%s left an output after refusing %s" % (name, label))
            trees[name] = tree(out) if code == 0 and out.exists() else None
            if kept is None and trees[name] is not None:
                kept = out
            elif out.exists():
                shutil.rmtree(out)
        if len({repr(t) for t in trees.values()}) != 1:
            self.fail("writers differ on %s → %s" % (label, encoding))
            return None
        return kept

    def check_scene(self, label, scene):
        want = self.scene_lines(scene, label)
        if len(want) != 1:
            self.fail("readers disagree on %s: %s" % (label, sorted(want)))
            return
        want = want.pop()
        version = scene_version(scene)
        source = tree(scene)
        outs = {}
        for encoding in ("compact", "original"):
            out = self.convert_scene(label, encoding, scene)
            expected = 6 if encoding == "compact" else (5 if version == 6 else version)
            allowed = version in (3, 4, 5, 6) if encoding == "compact" else version in range(0, 7)
            if out is None:
                if want != b"REFUSED" and allowed:
                    self.fail("%s: no writer converted it to %s" % (label, encoding))
                else:
                    self.count("scene conversions refused as expected")
                continue
            if want == b"REFUSED" or not allowed:
                self.fail("%s: written to %s although it should be refused" % (label, encoding))
            if scene_version(out) != expected:
                self.fail("%s → %s: scene version %s, want %s" % (label, encoding, scene_version(out), expected))
            written = tree(out)
            for path, data in source.items():
                if not is_object_path(path, data) and path != "scene.json" and written.get(path) != data:
                    self.fail("%s → %s: %s was not carried over unchanged" % (label, encoding, path))
            if set(written) != set(source):
                self.fail("%s → %s: the package gained or lost files" % (label, encoding))
            seen = self.scene_lines(out, "%s → %s" % (label, encoding))
            if seen != {want}:
                self.fail("%s → %s: read line %s, want %s" % (label, encoding, sorted(seen), want))
            else:
                self.count("scenes read back by every reader")
            outs[encoding] = out
        if "compact" in outs:
            back = self.convert_scene(label, "original", outs["compact"])
            again = back and self.convert_scene(label, "compact", back)
            last = again and self.convert_scene(label, "original", again)
            if not (back and again and last and tree(again) == tree(outs["compact"]) and tree(last) == tree(back)):
                self.fail("%s: compact → original → compact → original does not end where it started" % label)
            else:
                self.count("scene round trips")
            for d in (back, again, last):
                if d:
                    shutil.rmtree(d)
        for d in outs.values():
            shutil.rmtree(d)

    def damage(self, samples, total, seed):
        rng = random.Random(seed)
        if not samples:
            return
        for k in range(total):
            kind, data = samples[k % len(samples)]
            data = bytearray(data)
            if rng.random() < 0.5 or len(data) < 2:
                i = rng.randrange(len(data))
                data[i] ^= rng.randrange(1, 256)
                how = "flip byte %d" % i
            else:
                n = rng.randrange(len(data))
                del data[n:]
                how = "truncate to %d" % n
            by_line, errs = {}, {}
            for name, (code, out, err, crashed) in self.read_all(kind, bytes(data)):
                if crashed:
                    self.fail("%s crashed reading damaged file (%s): %s" % (name, how, err[-200:]))
                by_line.setdefault(out.strip() if code == 0 else b"REFUSED", []).append(name)
                errs[name] = err
            if self.read_lazily(by_line, errs, kind, samples[k % len(samples)][1]):
                self.count("damaged property lists only a lazy decoder reads (SPEC §9)")
            elif len(by_line) != 1:
                self.fail("readers disagree on damaged file (%s): %s" % (how, "; ".join(
                    "%s: %s" % (",".join(names), line[:60].decode(errors="replace")) for line, names in sorted(by_line.items()))))
            else:
                self.count("damaged files read consistently")

    def read_lazily(self, by_line, errs, kind, clean):
        """Readers that check the whole property list refuse a repeated key or a non-ASCII byte in an ASCII string,
        while a lazy decoder such as Apple's reads the file as if it were undamaged."""
        if len(by_line) != 2 or b"REFUSED" not in by_line:
            return False
        if not all(LAZY.search(errs[name]) for name in by_line[b"REFUSED"]):
            return False
        line, = (line for line in by_line if line != b"REFUSED")
        return self.lines(kind, clean, "an undamaged sample") == {line}


def tree(root):
    root = Path(root)
    return {str(f.relative_to(root)): f.read_bytes() for f in sorted(root.rglob("*")) if f.is_file()}


def scene_version(scene):
    try:
        v = json.loads((Path(scene) / "scene.json").read_bytes()).get("v")
    except (OSError, ValueError, AttributeError):
        return None
    return v if isinstance(v, int) else None


def is_object_path(path, data):
    return object_kind(Path(path), data) is not None


def lz4_only(a, b):
    try:
        ka, ra = vmax_records.read(a)
        kb, rb = vmax_records.read(b)
    except ValueError:
        return False
    if ka != kb or len(ra) != len(rb):
        return False
    for x, y in zip(ra, rb):
        if x.record_type != y.record_type or payload(x) != payload(y):
            return False
        if (x.codec, x.stored) != (y.codec, y.stored) and (2 in (x.codec, y.codec) or 1 not in (x.codec, y.codec)):
            return False
    return True


def documented_difference(encoding, want, got):
    """Why Swift's bytes may differ with the same payload (docs/writing.md), or None."""
    if encoding == "compact":
        try:
            ka, ra = vmax_records.read(want)
            kb, rb = vmax_records.read(got)
        except ValueError:
            return None
        if ka != kb or len(ra) != len(rb):
            return None
        reasons = set()
        for x, y in zip(ra, rb):
            if x.record_type != y.record_type or payload(x) != payload(y):
                return None
            if (x.codec, bytes(x.stored)) == (y.codec, bytes(y.stored)):
                continue
            if 1 in (x.codec, y.codec):
                reasons.add("LZ4 bytes")
            elif bytes(x.stored[:4]) == b"bvxn" or bytes(y.stored[:4]) == b"bvxn":
                reasons.add("an LZVN block")
            elif x.record_type == vmax_records.META and len(x.stored) > 64 << 10:
                reasons.add("a META LZFSE stream past 64 KiB")
            else:
                return None
        return " and ".join(sorted(reasons)) or None
    if not (want.startswith(b"bvx") and got.startswith(b"bvx")):
        return None
    try:
        if vmax.lzfse_decode(want)[0] != vmax.lzfse_decode(got)[0]:
            return None
    except vmax.FormatError:
        return None
    if len(want) > 1 << 20:
        return "an LZFSE stream past 1 MiB"
    if b"bvxn" in want[:16] or b"bvxn" in got[:16]:
        return "an LZVN block"
    return None


def payload(r):
    if r.codec == 0:
        return bytes(r.stored)
    if r.codec == 1:
        return bytes(vmax.lz4_decode(r.stored, r.decoded_size))
    return bytes(vmax.lzfse_decode(r.stored)[0])


EXCLUDED = {
    ".vmaxhb": "undo session archives, never compact (SPEC §1)",
    ".vmaxhvsc": "older snapshot batches, never compact (SPEC §1)",
    ".zip": "zipped packages: the readers read them, the writers convert directories",
}


def object_kind(f, data):
    if f.suffix == ".vmaxhvsb":
        return "history"
    if f.suffix == ".vmaxb":
        return "contents"
    if f.suffix == ".scndata":
        if data.startswith(vmax.MAGIC):
            return "contents"
        if data.startswith(b"bvx"):
            try:
                plain = vmax.lzfse_decode(data)[0]
            except (vmax.FormatError, ValueError):
                return None
            return None if b"NSKeyedArchiver" in plain else "contents"
    return None


def inputs(extra, inventory):
    serial = 0
    vectors = ROOT / "interop" / "vectors"
    for line in (vectors / "manifest.txt").read_text().splitlines():
        if line and not line.startswith("#"):
            path, kind, _ = line.split()
            if kind in ("contents", "history"):
                yield kind, "vectors/" + path, (vectors / path).read_bytes()
    seen = set()
    for root in extra:
        root = Path(root)
        files = [root] if root.is_file() else sorted(root.rglob("*"))
        for f in files:
            if not f.is_file():
                continue
            data = f.read_bytes() if f.suffix in (".vmaxb", ".vmaxhvsb", ".scndata") else b""
            kind = object_kind(f, data)
            if kind is None:
                if f.suffix == ".scndata":
                    reason = "imported mesh archives (keyed archives), carried unchanged"
                else:
                    reason = EXCLUDED.get(f.suffix, "not object files (%s)" % (f.suffix or "no extension"))
                inventory[reason] = inventory.get(reason, 0) + 1
                continue
            name = "%s %s" % (f.suffix, "files")
            inventory["used: " + name] = inventory.get("used: " + name, 0) + 1
            digest = hashlib.sha256(data).digest()
            if digest in seen:
                inventory["used, but byte-identical to an earlier file"] = inventory.get("used, but byte-identical to an earlier file", 0) + 1
            seen.add(digest)
            serial += 1
            yield kind, "extra/%d" % serial, data


def scenes(extra):
    for root in extra:
        root = Path(root)
        if root.is_dir():
            for f in sorted(root.rglob("scene.json")):
                yield f.parent


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--writer", action="append", required=True)
    parser.add_argument("--reader", action="append", required=True)
    parser.add_argument("--scene-reader", action="append", default=[])
    parser.add_argument("--swift")
    parser.add_argument("--extra", action="append", default=[])
    parser.add_argument("--damage", type=int, default=0)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    inventory = {}
    with tempfile.TemporaryDirectory() as work:
        m = Matrix(args, Path(work))
        samples = []
        for kind, label, data in inputs(args.extra, inventory):
            firsts = m.check_input(kind, label, data)
            for f in (firsts or {}).values():
                if len(f) <= 1 << 20:
                    samples.append((kind, f))
        m.damage(samples, args.damage, args.seed)
        if m.scene_writers and m.scene_readers:
            for i, scene in enumerate(scenes(args.extra), 1):
                m.check_scene("scene/%d" % i, scene)
                m.count("scenes checked")
    for key in sorted(inventory):
        print("extra files, %s: %d" % (key, inventory[key]))
    for key in sorted(m.counts):
        print("%s: %d" % (key, m.counts[key]))
    for message in m.failures[:50]:
        print("FAIL", message)
    print("%d failures" % len(m.failures))
    return 1 if m.failures else 0


if __name__ == "__main__":
    sys.exit(main())
