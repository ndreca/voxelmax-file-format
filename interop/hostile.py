"""Check that a reader refuses hostile inputs quickly and in little memory.

usage: python3 -I interop/hostile.py COMMAND [ARGS...]

Like interop/vectors.py, the harness runs COMMAND ARGS... KIND PATH. It writes each input to a temporary directory:
compression bombs, duplicate and unknown records, shared strings, runs and contents, deeply nested values, a 144 MiB
property list data value, a scene
whose data files declare more than 1 GiB between them, scene files that are a FIFO or a link to /dev/zero, and a
scene that names Contents.vmaxb where the file is contents.vmaxb. Every run must finish within 20 seconds and 256 MiB,
and give the expected result: an error (non-zero exit, nothing on standard output) or, for a scene, a summary, which
for the misnamed file must say `object 0 contents missing` on every file system, as names match byte for byte.

Some scene and history cases pass `--max-decoded-mib N` before KIND, so COMMAND must accept it: the scene budget, and
what a history file read on its own may inflate to, are reader options because the app can write scenes and active
histories past 1 GiB. A scene whose active history file is a 1 GiB bomb must still read: a history file never makes a
scene fail.
"""
import json
import os
import plistlib
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from make_limit_vectors import absent_history, contents_root, crc32c, declared_runs, entry, record, shared_arrays, \
    varint  # noqa: E402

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


def lz4_extra(n):
    return b"" if n < 15 else b"\xFF" * ((n - 15) // 255) + bytes([(n - 15) % 255])


def lz4_copies(sequences):
    """An LZ4 block of (literal, distance, length) sequences, each copying `length` bytes from `distance` back."""
    out = bytearray()
    for literal, distance, length in sequences:
        out.append(min(len(literal), 15) << 4 | min(length - 4, 15))
        out += lz4_extra(len(literal)) + literal + struct.pack("<H", distance) + lz4_extra(length - 4)
    return bytes(out + b"\x00")


def shared_runs(kind, descriptors, blobs, voxels=32768):
    """Contents (kind 0x80) or history (0xC0) whose SDAT holds `blobs` runs of `voxels` zero pairs, in records of at
    most 1 MiB, and whose SIDX has `descriptors` snapshots, snapshot k using run k % blobs. With one run the SIDX is
    LZ4, so it stays small."""
    size = 2 * voxels
    check = crc32c(bytes(size))
    entry = lambda k: struct.pack("<iHBBHHHIII", 0, k % 4096, 0, 4, 0, voxels, voxels, (k % blobs) * size, size, check)
    count = struct.pack("<I", descriptors)
    sidx = count + b"".join(entry(k) for k in range(descriptors)) + bytes(9 * descriptors)
    if blobs == 1:
        copies = [(count + entry(0), 26, 26 * (descriptors - 1)), (b"\x00", 1, 9 * descriptors - 1)]
        index = record(kind, 2, lz4_copies(copies), len(sidx), final=True)
    else:
        index = record(kind, 2, sidx, final=True)
    meta = record(kind, 1, plistlib.dumps({"v": 4}, fmt=plistlib.FMT_BINARY)) if kind == 0x80 else b""
    total = blobs * size
    runs = [min(1 << 20, total - at) for at in range(0, total, 1 << 20)]
    return b"VXC\x1a" + meta + b"".join(record(kind, 3, lz4_copies([(b"\x00", 1, n - 1)]), n) for n in runs) + index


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


def plist_data(size):
    """Original-encoding contents whose plist holds `size` zero bytes as one data value, in an LZFSE stream of one
    LZVN block, so a reader that copies the value needs twice its size."""
    plist = plistlib.dumps({"pad": bytes(size), "snapshots": [], "v": 4}, fmt=plistlib.FMT_BINARY)
    start = plist.index(b"\x4f\x12" + struct.pack(">I", size)) + 6
    out = bytearray()

    def literal(data):
        for i in range(0, len(data), 271):
            part = data[i:i + 271]
            out.extend(bytes([0xE0, len(part) - 16]) if len(part) >= 16 else bytes([0xE0 | len(part)]))
            out.extend(part)

    literal(plist[:start])
    out.extend(b"\x40\x01\x00")
    left = size - 4
    while left:
        n = min(left, 271)
        out.extend(bytes([0xF0, n - 16]) if n >= 16 else bytes([0xF0 | n]))
        left -= n
    literal(plist[start + size:])
    out.extend(b"\x06" + bytes(7))
    return b"bvxn" + struct.pack("<II", len(plist), len(out)) + bytes(out) + b"bvx$"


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
    yield "contents", "plist-data-144mib.vmaxb", plist_data(144 << 20), "summary"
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
    yield "history", "sdat-shared-16000.vmaxhvsb", shared_runs(0xC0, 16000, 1), "summary"
    yield "history", "history-2mib.vmaxhvsb", shared_runs(0xC0, 64, 32), "summary"
    yield "history", "history-2mib.vmaxhvsb", shared_runs(0xC0, 64, 32), "error", ["--max-decoded-mib", "1"]
    scene = directory / "Fanout-1000.vmax"
    scene.mkdir()
    (scene / "c.vmaxb").write_bytes(shared_runs(0x80, 16, 16))
    objects = [{"id": "o%d" % k, "data": "c.vmaxb"} for k in range(1000)]
    (scene / "scene.json").write_text(json.dumps({"v": 3, "objects": objects}))
    yield "scene", scene.name, None, "summary"
    scene = directory / "Budget-16x96mib.vmax"
    scene.mkdir()
    for k in range(16):
        (scene / ("c%d.vmaxb" % k)).write_bytes(declared_runs([1 << 20] * 96))
    objects = [{"id": "o%d" % k, "data": "c%d.vmaxb" % k} for k in range(16)]
    (scene / "scene.json").write_text(json.dumps({"v": 3, "objects": objects}))
    yield "scene", scene.name, None, "error"
    yield "scene", scene.name, None, "summary", ["--max-decoded-mib", "2048"]
    scene = directory / "Budget-4x8mib.vmax"
    scene.mkdir()
    for k in range(4):
        (scene / ("c%d.vmaxb" % k)).write_bytes(declared_runs([1 << 20] * 8))
    objects = [{"id": "o%d" % k, "data": "c%d.vmaxb" % k} for k in range(4)]
    (scene / "scene.json").write_text(json.dumps({"v": 3, "objects": objects}))
    yield "scene", scene.name, None, "summary"
    yield "scene", scene.name, None, "error", ["--max-decoded-mib", "16"]
    scene = directory / "History-1gib.vmax"
    scene.mkdir()
    (scene / "c.vmaxb").write_bytes(declared_runs([1 << 20]))
    (scene / "history0.vmaxhvsb").write_bytes(sdat_bomb(1, 1 << 30))
    (scene / "scene.json").write_text('{"v": 6, "objects": [{"id": "A", "data": "c.vmaxb", "hist": "history0.vmaxhvsb"}]}')
    yield "scene", scene.name, None, "summary"
    if hasattr(os, "mkfifo"):
        for name, make in (("Fifo.vmax", os.mkfifo), ("Zero.vmax", lambda path: os.symlink("/dev/zero", path))):
            scene = directory / name
            scene.mkdir()
            make(scene / "c.vmaxb")
            (scene / "scene.json").write_text('{"v": 3, "objects": [{"id": "A", "data": "c.vmaxb"}]}')
            yield "scene", name, None, "summary"
    scene = directory / "Misnamed.vmax"
    scene.mkdir()
    vector = Path(__file__).resolve().parent / "vectors/contents-extras.compact.vmaxb"
    (scene / "contents.vmaxb").write_bytes(vector.read_bytes())
    (scene / "scene.json").write_text('{"v": 6, "objects": [{"id": "A", "data": "Contents.vmaxb"}]}')
    yield "scene", scene.name, None, "object 0 contents missing\n"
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
        for kind, name, data, expected, *options in cases(directory):
            total += 1
            options = options[0] if options else []
            if data is not None:
                (directory / name).write_bytes(data)
            code, length, seconds, peak = measure(command + options + [kind, str(directory / name)])
            if expected == "error":
                ok = code.isdigit() and code != "0" and length == 0
            else:
                ok = code == "0" and length > 0
            if expected not in ("error", "summary"):
                run = subprocess.run(command + options + [kind, str(directory / name)], capture_output=True,
                                     timeout=SECONDS)
                ok = ok and expected.encode() in run.stdout
            ok = ok and seconds <= SECONDS and peak <= MEBIBYTES
            if not ok:
                failures += 1
            print("%s %s%s: exit %s, %d bytes out, %.1f s, %.0f MiB"
                  % ("ok  " if ok else "FAIL", name, "".join(" " + o for o in options), code, length, seconds, peak))
    print("%d of %d hostile inputs pass: %s" % (total - failures, total, " ".join(command)))
    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))
