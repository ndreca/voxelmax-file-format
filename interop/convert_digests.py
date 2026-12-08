"""Check a converter against the Python reference writer on every interop vector (docs/writing.md).

usage: python3 -I interop/convert_digests.py [--swift VMAX_OBJECT] COMMAND [ARGS...]
       python3 -I interop/convert_digests.py --write PYTHON_WRITER

interop/vectors/convert-digests.txt lists, for every decodable contents and history vector and each encoding, the
SHA-256 of the Python reference writer's output, or `error` where the writer refuses. COMMAND ARGS... convert KIND
ENCODING IN OUT must write exactly those bytes, read back by the Python reader to the same snapshots as the vector, and
exit 1 leaving no OUT where the list says error. A conversion that cannot write OUT (a file size limit of 0) must exit
1 and leave nothing behind. COMMAND ARGS... convert-scene original must follow a symbolic link to a regular file in
Samples/Beacon.vmax, writing the target's bytes as a regular file, and must refuse a FIFO or a link to /dev/zero in
place of scene.json, contents.vmaxb or palette.png within 10 seconds, with exit 1 and nothing left behind.

With --swift, Swift's vmax-object converts every vector the list does not mark error, and its output must match except
in the stored bytes of LZ4 records. --write regenerates the list with PYTHON_WRITER, a vmax.py that has convert.
"""
from hashlib import sha256
import importlib.util
import os
from pathlib import Path
import resource
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
vectors = root / "interop/vectors"
digests = vectors / "convert-digests.txt"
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


def write(writer):
    spec = importlib.util.spec_from_file_location("writer", writer)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    lines = []
    for path, kind in sources():
        data = (vectors / path).read_bytes()
        for encoding in ENCODINGS:
            try:
                digest = sha256(module.convert(data, kind, encoding)).hexdigest()
            except module.FormatError:
                digest = "error"
            lines.append("%s %s %s\n" % (path, encoding, digest))
    digests.write_text("".join(lines))
    return 0


def read_line(kind, data):
    objects = vmax.read_contents(data) if kind == "contents" else vmax.read_history(data)
    return vmax._read_line(objects.snapshots)


def payload(record):
    if record.codec == 0:
        return bytes(record.stored)
    if record.codec == 1:
        return bytes(vmax.lz4_decode(record.stored, record.decoded_size))
    return bytes(vmax.lzfse_decode(record.stored)[0])


def same_but_lz4(a, b):
    """True when two compact files hold the same records and differ only in how LZ4 records are compressed."""
    try:
        (ka, ra), (kb, rb) = vr.read(a), vr.read(b)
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


def run(command, swift=None):
    kinds = dict(sources())
    expected = [line.split() for line in digests.read_text().splitlines()]
    failures = 0
    with tempfile.TemporaryDirectory() as temp:
        out = Path(temp) / "out"
        for path, encoding, digest in expected:
            kind, source = kinds[path], vectors / path
            out.unlink(missing_ok=True)
            result = subprocess.run(command + ["convert", kind, encoding, str(source), str(out)], capture_output=True)
            if digest == "error":
                problem = None if result.returncode == 1 and not out.exists() else "should refuse"
            elif result.returncode != 0:
                problem = "refused: " + result.stderr.decode(errors="replace").strip()
            elif sha256(out.read_bytes()).hexdigest() != digest:
                problem = "differs from the Python reference"
            elif read_line(kind, out.read_bytes()) != read_line(kind, source.read_bytes()):
                problem = "reads back to other snapshots"
            else:
                problem = None
            if problem is None and swift and digest != "error":
                theirs = Path(temp) / "swift"
                theirs.unlink(missing_ok=True)
                subprocess.run([swift, kind, encoding, str(source), str(theirs)], check=True, capture_output=True)
                a, b = out.read_bytes(), theirs.read_bytes()
                if a != b and not (encoding == "compact" and same_but_lz4(a, b)):
                    problem = "differs from Swift"
            if problem:
                failures += 1
                print("FAIL %s %s: %s" % (path, encoding, problem))
    print("%d of %d conversions match%s: %s" % (len(expected) - failures, len(expected),
                                                 " (and Swift)" if swift else "", " ".join(command)))
    if not unwritable(command):
        failures += 1
        print("FAIL a conversion that cannot write its output must exit 1 and leave nothing")
    for case in special_scenes(command):
        failures += 1
        print("FAIL convert-scene with %s" % case)
    return 1 if failures else 0


def tree(directory):
    return {str(p.relative_to(directory)): (p.is_symlink(), p.read_bytes() if p.is_file() else None)
            for p in directory.rglob("*")} if directory.exists() else None


def special_scenes(command):
    source = root / "Samples/Beacon.vmax"
    failures = []
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        outside, plain, out = temp / "outside", temp / "plain.vmax", temp / "out.vmax"
        shutil.copytree(source, outside)
        subprocess.run(command + ["convert-scene", "original", str(source), str(plain)], check=True, capture_output=True)
        for name in ("scene.json", "contents.vmaxb", "palette.png"):
            for case in ("a link to a regular file", "a FIFO", "a link to /dev/zero"):
                scene = temp / "in.vmax"
                shutil.copytree(source, scene)
                (scene / name).unlink()
                if case == "a FIFO":
                    os.mkfifo(scene / name)
                else:
                    (scene / name).symlink_to(outside / name if "regular" in case else "/dev/zero")
                try:
                    result = subprocess.run(command + ["convert-scene", "original", str(scene), str(out)],
                                            capture_output=True, timeout=10).returncode
                except subprocess.TimeoutExpired:
                    result = None
                shutil.rmtree(scene)
                if "regular" in case:
                    good = result == 0 and tree(out) == tree(plain)
                    shutil.rmtree(out, ignore_errors=True)
                else:
                    good = result == 1 and not out.exists()
                if not good or sorted(p.name for p in temp.iterdir()) != ["outside", "plain.vmax"]:
                    failures.append("%s as %s" % (name, case))
                    for p in temp.iterdir():
                        if p.name not in ("outside", "plain.vmax"):
                            shutil.rmtree(p, ignore_errors=True)
    return failures


def unwritable(command):
    path, kind = next(sources())
    hard = resource.getrlimit(resource.RLIMIT_FSIZE)[1]
    with tempfile.TemporaryDirectory() as temp:
        result = subprocess.run(command + ["convert", kind, "compact", str(vectors / path), str(Path(temp) / "out")],
                                capture_output=True,
                                preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_FSIZE, (0, hard)))
        return result.returncode == 1 and not any(Path(temp).iterdir())


def main(argv):
    if argv[:1] == ["--write"] and len(argv) == 2:
        return write(argv[1])
    swift = None
    if argv[:1] == ["--swift"] and len(argv) > 2:
        swift, argv = argv[1], argv[2:]
    if not argv:
        sys.stderr.write(__doc__)
        return 2
    return run(argv, swift)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
