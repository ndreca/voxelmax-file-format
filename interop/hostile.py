"""Check that a reader refuses hostile inputs quickly and in little memory.

usage: python3 -I interop/hostile.py COMMAND [ARGS...]

Like interop/vectors.py, the harness runs COMMAND ARGS... KIND PATH. It writes each input to a temporary directory:
compression bombs, duplicate and unknown records, shared strings and deeply nested values. Every run must finish within
20 seconds and 256 MiB, and give the expected result: an error (non-zero exit, nothing on standard output) or, for a
scene, a summary.
"""
import plistlib
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from make_limit_vectors import absent_history, contents_root, crc32c, entry, shared_arrays, varint  # noqa: E402

SECONDS, MEBIBYTES = 20, 256


def lz4_zeros(size):
    """An LZ4 block that inflates to `size` zero bytes: one literal, then one long match at distance 1."""
    extra = size - 1 - 4 - 15
    return bytes([0x1F, 0, 1, 0]) + b"\xFF" * (extra // 255) + bytes([extra % 255]) + b"\x00"


def lz4_records(kind, code, count, size, final):
    """Compact framing: `count` LZ4 records of type `code` that each inflate to `size` bytes, then `final` raw."""
    out = bytearray(b"VXC\x1a")
    payload = lz4_zeros(size)
    for _ in range(count):
        header = bytes([kind | 0x20 | 1 << 3 | code]) + varint(len(payload)) + varint(size)
        out += header + payload + struct.pack("<I", crc32c(header, crc32c(payload)))
    code, body = final
    header = bytes([kind | code])
    return bytes(out + header + body + struct.pack("<I", crc32c(header, crc32c(body))))


def sdat_bomb(runs, size):
    """`runs` LZ4 SDAT records that each inflate to `size` bytes, and an index that uses none of them."""
    return lz4_records(0xC0, 3, runs, size, (2, struct.pack("<I", 0)))


def vxc_unknown(count, size):
    """VXC framing with `count` optional unknown LZ4 records that each inflate to `size` bytes, and nothing else."""
    payload = lz4_zeros(size)
    record = struct.pack("<4sIQQII", b"JUNK", 2 | 1 << 8, len(payload), size, crc32c(payload), 0)
    records = (record + payload + bytes(-len(payload) % 8)) * count
    header = b"VXC\x1a" + struct.pack("<HH4sIQI", 1, 0, b"OSNP", 0, 0, count)
    return header + struct.pack("<I", crc32c(header)) + records


def shared_string(root, size, count):
    """`root` with key x holding `count` references to one string of `size` bytes."""
    return plistlib.dumps(dict(root, x=["a" * size] * count), fmt=plistlib.FMT_BINARY)


def zip_bomb(path):
    """A scene with no objects and four unused 256 MiB entries of zeros."""
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        archive.writestr("scene.json", '{"v": 6, "objects": []}')
        block = bytes(1 << 20)
        for k in range(4):
            with archive.open("unused%d.bin" % k, "w") as entry:
                for _ in range(256):
                    entry.write(block)


def cases(directory):
    yield "history", "sdat-1gib.vmaxhvsb", sdat_bomb(1, 1 << 30), "error"
    yield "history", "sdat-300-unused.vmaxhvsb", sdat_bomb(300, 1 << 20), "error"
    yield "contents", "plist-shared-60.vmaxb", contents_root(shared_arrays(60)), "error"
    yield "contents", "string-shared-125gb.vmaxb", shared_string({"snapshots": [], "v": 4}, 500000, 250000), "error"
    original = {"snapshots": [entry({"c": 0, "s": 1, "t": 0})], "v": 4}
    yield "contents", "string-shared-100gb-snapshots.vmaxb", shared_string(original, 1000000, 100000), "error"
    masks = lz4_records(0xC0, 5, 4, 256 << 20, (2, struct.pack("<I", 0)))
    yield "history", "mask-4x256mib.vmaxhvsb", masks, "error"
    yield "history", "vxc-unknown-3x512mib.vmaxhvsb", vxc_unknown(3, 512 << 20), "summary"
    deep = [bytes([0xA1]) + struct.pack(">H", k + 1) for k in range(20000)] + [b"\xA0"]
    body, offsets = bytearray(b"bplist00"), []
    for o in deep:
        offsets.append(len(body))
        body += o
    table = len(body)
    body += b"".join(struct.pack(">I", o) for o in offsets) + struct.pack(">6xBBQQQ", 4, 2, len(deep), 0, table)
    yield "contents", "plist-depth-20000.vmaxb", bytes(body), "error"
    extension = b"\xA1\x00\xA1\x61k"
    yield "history", "cbor-depth-100000.vmaxhvsb", absent_history(extension + b"\x81" * 100000 + b"\x80"), "error"
    yield "history", "cbor-indefinite-depth-100000.vmaxhvsb", absent_history(extension + b"\x9F" * 100000), "error"
    scene = directory / "json-depth-100000.vmax"
    scene.mkdir()
    (scene / "scene.json").write_text('{"v": 6, "objects": []}')
    (scene / "animations.vmaxa").write_text("[" * 100000 + "]" * 100000)
    yield "scene", scene.name, None, "summary"
    scene = directory / "scene-depth-100000.vmax"
    scene.mkdir()
    (scene / "scene.json").write_text('{"v": 6, "objects": [' + "[" * 100000 + "]" * 100000 + "]}")
    yield "scene", scene.name, None, "error"
    zip_bomb(directory / "Unused.vmax.zip")
    yield "scene", "Unused.vmax.zip", None, "summary"


def measure(command):
    """Run `command` in a child that reports its exit status, output length, time and peak memory."""
    probe = ("import resource, subprocess, sys, time\n"
             "t = time.time()\n"
             "try:\n"
             "    r = subprocess.run(sys.argv[2:], capture_output=True, timeout=float(sys.argv[1]))\n"
             "    code, out = r.returncode, r.stdout\n"
             "except subprocess.TimeoutExpired:\n"
             "    code, out = 'timeout', b''\n"
             "peak = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss\n"
             "print(code, len(out), time.time() - t, peak * (1 if sys.platform == 'darwin' else 1024))\n")
    result = subprocess.run([sys.executable, "-I", "-c", probe, str(SECONDS)] + command, capture_output=True, text=True)
    code, length, seconds, peak = result.stdout.split()
    return code, int(length), float(seconds), int(peak) / (1 << 20)


def main(command):
    failures = total = 0
    with tempfile.TemporaryDirectory() as temp:
        directory = Path(temp)
        for kind, name, data, expected in cases(directory):
            total += 1
            if data is not None:
                (directory / name).write_bytes(data)
            code, length, seconds, peak = measure(command + [kind, str(directory / name)])
            if expected == "error":
                ok = code.isdigit() and code != "0" and length == 0
            else:
                ok = code == "0" and length > 0
            ok = ok and seconds <= SECONDS and peak <= MEBIBYTES
            if not ok:
                failures += 1
            print("%s %s: exit %s, %d bytes out, %.1f s, %.0f MiB"
                  % ("ok  " if ok else "FAIL", name, code, length, seconds, peak))
    print("%d of %d hostile inputs pass: %s" % (total - failures, total, " ".join(command)))
    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))
