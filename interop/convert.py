"""Check a converter against the conversion vectors in interop/vectors/converted/ (docs/writing.md).

usage: python3 -I interop/convert.py COMMAND [ARGS...]
       python3 -I interop/convert.py --swift VMAX_OBJECT COMMAND [ARGS...]
       python3 -I interop/convert.py --write

For every decodable contents and history vector and each encoding, the harness runs COMMAND ARGS... convert KIND ENCODING
IN OUT. OUT must equal the expected output byte for byte, and read to the same voxels as IN; for a conversion the manifest
marks error, the command must exit 1 and leave no OUT. From each original-encoding output, every A to B to A round trip
must end byte-identical. A generated history of 1.6 MB must convert to each encoding as the Python reference writes it,
which covers streamed LZFSE past 768 KiB. COMMAND ARGS... convert-scene must convert a scene of every object file kind to
compact and back, change only the digits of v, and refuse what it cannot convert without leaving OUT_DIR, including a
FIFO, a link to /dev/zero or a dangling link in place of scene.json, an object file or a copied file, and a directory in
place of scene.json or an object file, and a folder it cannot read. convert must exit 1 and leave no OUT when the file
system refuses to grow OUT.

With --swift, Swift's vmax-object also converts every vector: its output must equal the expected one except in the
stored bytes of LZ4 records and of original-file LZFSE streams over 1 MiB (docs/writing.md), and it must read every
expected output to the same read line as the vector. Swift writes
the conversions marked error, whose snapshots its own reader refuses (issue #32), and it must convert the generated
history to the same bytes. --write regenerates the expected outputs with the Python reference writer.
"""
from concurrent.futures import ThreadPoolExecutor
from dataclasses import replace
from itertools import count
import json
import os
from pathlib import Path
import plistlib
import random
import shutil
import signal
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
vectors = root / "interop/vectors"
converted = vectors / "converted"
sys.path.insert(0, str(root / "portable/python"))
import vmax  # noqa: E402
import vmax_records as vr  # noqa: E402

ENCODINGS = ("compact", "original", "plist")


def sources():
    for line in (vectors / "manifest.txt").read_text().splitlines():
        if line and not line.startswith("#"):
            path, kind, expected = line.split()
            if kind in ("contents", "history") and expected != "error":
                yield path, kind


def write():
    """Write each expected output once: an output equal to a vector or an earlier output names that file instead."""
    shutil.rmtree(converted, ignore_errors=True)
    converted.mkdir()
    jobs = list(sources())
    known = {(vectors / path).read_bytes(): path for path, _ in jobs}
    lines = []
    for path, kind in jobs:
        data = (vectors / path).read_bytes()
        for encoding in ENCODINGS:
            try:
                out = vmax.convert(data, kind, encoding)
            except vmax.FormatError:
                lines.append("%s %s %s error" % (path, kind, encoding))
                continue
            if out not in known:
                known[out] = "converted/%s.to-%s%s" % (Path(path).stem, encoding, Path(path).suffix)
                (vectors / known[out]).write_bytes(out)
            lines.append("%s %s %s %s" % (path, kind, encoding, known[out]))
    (converted / "manifest.txt").write_text("\n".join(lines) + "\n")


def read_line(kind, data):
    try:
        read = vmax.read_contents(data) if kind == "contents" else vmax.read_history(data)
    except vmax.FormatError:
        return None
    return vmax._read_line(read.snapshots)


class Converter:
    def __init__(self, command, temp):
        self.command, self.temp, self.ids = command, temp, count()

    def run(self, *args, out=None):
        """Run COMMAND ARGS... OUT, OUT a fresh path unless given; return the exit status, OUT's bytes or None, the end
        of standard error, and OUT."""
        out = out or self.temp / ("out%d" % next(self.ids))
        result = subprocess.run(self.command + [str(a) for a in args] + [str(out)], capture_output=True, timeout=120)
        data = out.read_bytes() if out.is_file() else None
        return result.returncode, data, result.stderr.decode(errors="replace")[-300:], out

    def convert(self, kind, encoding, data):
        source = self.temp / ("in%d" % next(self.ids))
        source.write_bytes(data)
        return self.run("convert", kind, encoding, source)[1]


def records(data):
    """A compact file's kind and records, with raw and LZ4 records as their payloads: Swift's LZ4 encoder writes other
    bytes, and so keeps LZ4 for other records."""
    kind, found = vr.read(data)
    return kind, [(r.record_type, r.codec == vr.LZFSE, bytes(vmax.lz4_decode(r.stored, r.decoded_size))
                   if r.codec == vr.LZ4 else bytes(r.stored)) for r in found]


def lz4_only(a, b):
    try:
        return records(a) == records(b)
    except ValueError:
        return False


def same_output(swift, want, encoding):
    """Whether Swift's output is the expected one, allowing other stored bytes in LZ4 records, and in an original
    file's LZFSE stream past Swift's first 1 MiB output piece when it decodes to the same property list."""
    if swift == want or encoding == "compact" and lz4_only(swift, want):
        return True
    return encoding == "original" and len(swift) > 1 << 20 and vmax._inflate_v1(swift) == vmax._inflate_v1(want)


def check_files(conv, swift, temp):
    failures = []
    jobs = [line.split() for line in (converted / "manifest.txt").read_text().splitlines() if line]

    def one(job):
        path, kind, encoding, expected = job
        status, got, err, out = conv.run("convert", kind, encoding, vectors / path)
        if expected == "error":
            return [] if status == 1 and got is None and not out.exists() else ["%s to %s: exit %d, want a refusal" % (path, encoding, status)]
        want = (vectors / expected).read_bytes()
        problems = []
        if status != 0 or got != want:
            problems.append("%s to %s: exit %d, %s %s" % (path, encoding, status, "output differs" if status == 0 else "", err))
        source_line = read_line(kind, (vectors / path).read_bytes())
        if read_line(kind, want) != source_line:
            problems.append("%s to %s: expected output reads to other voxels" % (path, encoding))
        if swift:
            ref = temp / ("swift-%s-%s" % (Path(path).name, encoding))
            subprocess.run([swift, kind, encoding, vectors / path, ref], check=True, capture_output=True)
            if not same_output(ref.read_bytes(), want, encoding):
                problems.append("%s to %s: Swift writes other bytes" % (path, encoding))
            lines = [subprocess.run([swift, kind, "read", f], capture_output=True, text=True).stdout
                     for f in (vectors / path, vectors / expected)]
            if not lines[0] or lines[0] != lines[1]:
                problems.append("%s to %s: Swift reads %r, want %r" % (path, encoding, lines[1], lines[0]))
        return problems

    with ThreadPoolExecutor(4) as pool:
        for problems in pool.map(one, jobs):
            failures += problems
    return len(jobs), failures


def check_round_trips(conv):
    failures, bases = [], []
    for line in (converted / "manifest.txt").read_text().splitlines():
        path, kind, encoding, expected = line.split()
        if encoding == "original" and expected != "error":
            bases.append((path, kind, (vectors / expected).read_bytes()))

    def one(item):
        path, kind, base = item
        x = {"original": base}
        for encoding in ("compact", "plist"):
            x[encoding] = conv.convert(kind, encoding, base)
        problems = []
        for a in ENCODINGS:
            for b in ENCODINGS:
                if a != b and (x[a] is None or conv.convert(kind, b, x[a]) != x[b]):
                    problems.append("%s: %s to %s to %s does not end byte-identical" % (path, a, b, a))
        return problems

    with ThreadPoolExecutor(4) as pool:
        for problems in pool.map(one, bases):
            failures += problems
    return 6 * len(bases), failures


def large_history():
    """Twenty-four chunks of runs and of pieces of earlier chunks: an original-encoding property list of 1.6 MB."""
    rng = random.Random(13)
    snapshot, = vmax.read_history((vectors / "one-voxel.vmaxhvsb").read_bytes()).snapshots
    chunks = []
    for chunk in range(24):
        voxels = bytearray()
        while len(voxels) < 65536:
            if chunks and rng.random() < 0.3:
                start = rng.randrange(65536)
                voxels += rng.choice(chunks)[start:start + rng.randrange(2, 3000)]
            else:
                voxels += bytes([rng.randrange(4), rng.randrange(1, 9)]) * rng.randrange(1, 300)
        chunks.append(bytes(voxels[:65536]))
    full = ((0, 0, 0, 0), (31, 31, 31, 32767))
    stats = replace(snapshot.stats, count=32768, selected_count=0, min=full[0], max=full[1], extent_min=full[0],
                    extent_max=full[1])
    return vmax.write_history([replace(snapshot, chunk=chunk, first=0, voxels=v, stats=stats) for chunk, v in enumerate(chunks)])


def check_large(conv, swift, temp):
    failures = []
    source = temp / "large.vmaxhvsb"
    source.write_bytes(vmax.convert(large_history(), "history", "original"))
    data = source.read_bytes()
    for encoding in ENCODINGS:
        want = vmax.convert(data, "history", encoding)
        status, got, err, _ = conv.run("convert", "history", encoding, source)
        if status or got != want:
            failures.append("large history to %s: exit %d, %s %s" % (encoding, status, "output differs" if status == 0 else "", err))
        if swift:
            ref = temp / ("swift-large-%s" % encoding)
            subprocess.run([swift, "history", encoding, source, ref], check=True, capture_output=True)
            if not same_output(ref.read_bytes(), want, encoding):
                failures.append("large history to %s: Swift writes other bytes" % encoding)
    return 3, failures


def mixed_scene(path, v):
    """A version `v` scene with every kind of object file, a mesh, an empty file and files to copy."""
    path.mkdir()
    for name, vector in (("contents1.vmaxb", "contents-modes.original.vmaxb"),
                         ("contents1.selection.vmaxb", "contents-selection.plist.vmaxb"),
                         ("history1.vmaxhvsb", "history-few.original.vmaxhvsb"),
                         ("contents2.scndata", "contents-extras.original.vmaxb"),
                         ("contents3.vmaxb", "contents-many.compact.vmaxb"),
                         ("history3.vmaxhvsb", "history-many.vxc.vmaxhvsb")):
        (path / name).write_bytes((vectors / vector).read_bytes())
    mesh = plistlib.dumps({"$archiver": "NSKeyedArchiver", "$objects": ["$null"]}, fmt=plistlib.FMT_BINARY)
    (path / "contents4.scndata").write_bytes(vmax.lzfse_encode(mesh))
    (path / "contents5.vmaxb").write_bytes(b"")
    (path / "history1.vmaxhb").write_bytes(b"left as it is")
    (path / "QuickLook").mkdir()
    (path / "QuickLook/contents.vmaxb").write_bytes(b"not an object file")
    objects = [{"id": "A", "data": "contents1.vmaxb", "hist": "history1.vmaxhb"}, {"id": "B", "data": "contents2.scndata"},
               {"id": "C", "data": "contents3.vmaxb", "hist": "history3.vmaxhb"}, {"id": "D", "data": "contents4.scndata"}]
    (path / "scene.json").write_text('{"note": "\\"v\\": 9", "cam": {"v": 1}, "v" : %d, "objects": %s}'
                                     % (v, json.dumps(objects)))


def check_scenes(conv, temp):
    failures = []
    source = temp / "Mixed.vmax"
    mixed_scene(source, 4)
    status, _, err, compact = conv.run("convert-scene", "compact", source)
    status2, _, err2, back = conv.run("convert-scene", "original", compact)
    if status or status2:
        return 1, ["convert-scene: exit %d %s / exit %d %s" % (status, err, status2, err2)]
    for before, after, encoding, v in ((source, compact, "compact", 6), (compact, back, "original", 5)):
        names = sorted(str(p.relative_to(before)) for p in before.rglob("*"))
        if names != sorted(str(p.relative_to(after)) for p in after.rglob("*")):
            failures.append("convert-scene %s: other files" % encoding)
            continue
        for name in names:
            old, new = before / name, after / name
            if old.is_dir():
                continue
            data = old.read_bytes()
            kind = "history" if name.endswith(".vmaxhvsb") else "contents"
            if name == "scene.json":
                want = data.replace(b'"v" : %d' % json.loads(data)["v"], b'"v" : %d' % v)
            elif name in ("contents4.scndata", "contents5.vmaxb") or "/" in name or name.endswith(".vmaxhb") \
                    or (encoding == "original" and not data.startswith(vmax.MAGIC)):
                want = data
            else:
                want = vmax.convert(data, kind, encoding)
            if new.read_bytes() != want:
                failures.append("convert-scene %s: %s differs" % (encoding, name))
    old, broken, seven = temp / "Old.vmax", temp / "Broken.vmax", temp / "Seven.vmax"
    mixed_scene(old, 2)
    mixed_scene(broken, 4)
    (broken / "history3.vmaxhvsb").write_bytes(b"VXC\x1a\xc0")
    mixed_scene(seven, 7)
    for scene, existing, why in ((old, None, "a version 2 scene to compact"), (broken, None, "an unreadable history"),
                                 (seven, None, "a version 7 scene"), (source, compact, "into an existing OUT_DIR")):
        status, _, _, out = conv.run("convert-scene", "compact", scene, out=existing)
        if status != 1 or (not existing and out.exists()):
            failures.append("convert-scene converts %s: exit %d" % (why, status))
    status, _, _, _ = conv.run("convert-scene", "original", seven)
    if status != 1:
        failures.append("convert-scene converts a version 7 scene to original")
    made = {"Mixed.vmax", "Old.vmax", "Broken.vmax", "Seven.vmax", "large.vmaxhvsb"}
    leftovers = [p.name for p in temp.iterdir() if p.name not in made and not p.name.startswith(("in", "out", "swift-"))]
    if leftovers:
        failures.append("convert-scene leaves %s" % leftovers)
    return 7, failures


def check_special_files(conv, temp):
    """convert-scene on scenes where scene.json, an object file or a copied file is a FIFO, a link to /dev/zero or a
    dangling link, or scene.json or an object file is a directory, or a folder cannot be read (unless run as root),
    and convert when the file system refuses to grow OUT: each must exit 1 within 20 seconds and leave nothing behind."""
    if not hasattr(os, "mkfifo") or not os.path.exists("/dev/zero"):
        return 0, []
    import resource
    failures, base = [], temp / "special"
    base.mkdir()
    cases = 0
    for name in ("scene.json", "contents1.vmaxb", "history1.vmaxhb"):
        for special in ("FIFO", "link to /dev/zero", "dangling link", "directory")[:4 if name != "history1.vmaxhb" else 3]:
            scene = base / ("Special%d.vmax" % cases)
            mixed_scene(scene, 4)
            (scene / name).unlink()
            if special == "FIFO":
                os.mkfifo(scene / name)
            elif special == "directory":
                (scene / name).mkdir()
            else:
                (scene / name).symlink_to("/dev/zero" if special == "link to /dev/zero" else scene / "missing")
            out = base / ("out%d" % cases)
            cases += 1
            try:
                status = subprocess.run(conv.command + ["convert-scene", "compact", str(scene), str(out)],
                                        capture_output=True, timeout=20).returncode
            except subprocess.TimeoutExpired:
                failures.append("convert-scene hangs on %s as a %s" % (name, special))
                continue
            if status != 1 or os.path.lexists(out):
                failures.append("convert-scene on %s as a %s: exit %d" % (name, special, status))

    if os.geteuid() != 0:
        scene = base / ("Special%d.vmax" % cases)
        mixed_scene(scene, 4)
        (scene / "QuickLook").chmod(0)
        out = base / ("out%d" % cases)
        cases += 1
        try:
            status = subprocess.run(conv.command + ["convert-scene", "compact", str(scene), str(out)],
                                    capture_output=True, timeout=20).returncode
        except subprocess.TimeoutExpired:
            status = None
        (scene / "QuickLook").chmod(0o755)
        if status != 1 or os.path.lexists(out):
            failures.append("convert-scene with an unreadable folder: exit %s" % status)

    def limit():
        resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)

    target = base / "full"
    target.mkdir()
    status = subprocess.run(conv.command + ["convert", "history", "original", str(vectors / "one-voxel.vmaxhvsb"),
                                            str(target / "out")], capture_output=True, timeout=20, preexec_fn=limit).returncode
    if status != 1 or any(target.iterdir()):
        failures.append("convert with no room to write: exit %d, leaves %s" % (status, [p.name for p in target.iterdir()]))
    leftovers = [p.name for p in base.iterdir() if not p.name.startswith("Special") and p.name != "full"]
    if leftovers:
        failures.append("convert-scene leaves %s" % leftovers)
    return cases + 1, failures


def main(argv):
    if argv == ["--write"]:
        write()
        return 0
    swift = None
    if argv[:1] == ["--swift"]:
        swift, argv = argv[1], argv[2:]
    if not argv:
        sys.exit(__doc__)
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        conv = Converter(argv, temp)
        total = failures = 0
        for name, check in (("conversions", lambda: check_files(conv, swift, temp)),
                            ("round trips", lambda: check_round_trips(conv)),
                            ("large file checks", lambda: check_large(conv, swift, temp)),
                            ("scene checks", lambda: check_scenes(conv, temp)),
                            ("special file checks", lambda: check_special_files(conv, temp))):
            count, problems = check()
            for p in problems:
                print("FAIL", p)
            print("%d of %d %s pass" % (count - len(problems), count, name))
            failures += len(problems)
    print("converter %s: %s" % (" ".join(argv), "FAIL" if failures else "ok") + (", compared with Swift" if swift else ""))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
