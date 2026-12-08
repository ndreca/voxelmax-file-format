"""Write the reader-limit vectors in interop/vectors/limits/ (see interop/vectors/README.md, Reader limits).

usage: python3 -I interop/make_limit_vectors.py
It also writes limits/manifest.txt. Summaries of decodable vectors come from a reader that passes; check them
against the other readers:
    python3 -I portable/python/vmax.py history interop/vectors/limits/literal-raw.vxc.vmaxhvsb > \
        interop/vectors/limits/literal-raw.txt
"""
import datetime
import io
import json
from pathlib import Path
import plistlib
import shutil
import struct
import zipfile

limits = Path(__file__).resolve().parent / "vectors" / "limits"


def crc32c(data, crc=0):
    crc ^= 0xFFFFFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


def bplist(objects):
    """A binary plist from encoded objects; object 0 is the top. References are one byte."""
    body, offsets = bytearray(b"bplist00"), []
    for o in objects:
        offsets.append(len(body))
        body += o
    table = len(body)
    for o in offsets:
        body += struct.pack(">H", o)
    return bytes(body + struct.pack(">6xBBQQQ", 2, 1, len(objects), 0, table))


def contents_root(extra):
    """{"snapshots": [], "v": 4, "x": <objects from index 6>}; `extra` builds those objects given the first index."""
    head = [bytes([0xD3, 1, 2, 3, 4, 5, 6]), b"\x59snapshots", b"\x51v", b"\x51x", b"\xA0", b"\x10\x04"]
    return bplist(head + extra(6))


def nested_arrays(depth):
    return lambda first: [bytes([0xA1, first + k + 1]) for k in range(depth - 1)] + [b"\xA0"]


def shared_arrays(levels):
    return lambda first: [bytes([0xA2, first + k + 1, first + k + 1]) for k in range(levels)] + [b"\x10\x01"]


def varint(n):
    out = bytearray()
    while n >= 128:
        out.append(n & 127 | 128)
        n >>= 7
    return bytes(out + bytes([n]))


def record(kind, code, payload, raw=None, final=False):
    """One compact record, LZ4 when `raw` (the inflated size) is given."""
    header = bytes([kind | (0 if final else 0x20) | (0 if raw is None else 1 << 3) | code])
    header += (b"" if final else varint(len(payload))) + (b"" if raw is None else varint(raw))
    return header + payload + struct.pack("<I", crc32c(header, crc32c(payload)))


def declared_runs(sizes):
    """Contents declaring an LZ4 SDAT run of each size, each a 1-byte payload that nothing uses, so nothing inflates."""
    meta = record(0x80, 1, plistlib.dumps({"v": 4}, fmt=plistlib.FMT_BINARY))
    runs = b"".join(record(0x80, 3, b"\x00", size) for size in sizes)
    return b"VXC\x1a" + meta + runs + record(0x80, 2, struct.pack("<I", 0), final=True)


def compact_history(records):
    """Compact OSNP framing with every record stored raw; records are (code, payload)."""
    out = bytearray(b"VXC\x1a")
    for i, (code, payload) in enumerate(records):
        more = i + 1 < len(records)
        header = bytes([0xC0 | code | (0x20 if more else 0)]) + (varint(len(payload)) if more else b"")
        out += header + payload + struct.pack("<I", crc32c(header, crc32c(payload)))
    return bytes(out)


def descriptor(mode=0, first=0, n=0, occupied=0, offset=0, length=0, crc=0, session=1, chunk=0, kind=0):
    return struct.pack("<iHBBHHHIII", session, chunk, kind, mode, first, n, occupied, offset, length, crc)


def stats(count=0, low=0, high=0):
    """Snapshot statistics with no optional fields; every vector is the Morton split of its index."""
    return b"\x00\x00" + b"".join(varint((v << 1) ^ (v >> 63)) for v in (count, 0, 0, low, high, 0, 0))


def absent_history(extensions=b"", masks=None):
    index = struct.pack("<I", 1) + descriptor() + stats() + extensions
    return compact_history([(2, index)] + ([(4, masks)] if masks is not None else []))


def nested_extension(depth):
    """An extension map whose one value is {"k": [[...]]}, the deepest array at `depth`."""
    return b"\xA1\x00\xA1\x61k" + b"\x81" * (depth - 2) + b"\x80"


def literal_raw_vxc():
    """VXC framing with raw SIDX and SDAT records: one snapshot of three literal (mode 4) voxels."""
    voxels = bytes([0, 1, 0, 2, 1, 3])
    index = struct.pack("<I", 1) + descriptor(4, 10, 3, 3, 0, len(voxels), crc32c(voxels)) + stats(3, 10, 12)
    records = b""
    for name, payload in ((b"SIDX", index), (b"SDAT", voxels)):
        records += struct.pack("<4sIQQII", name, 1, len(payload), len(payload), crc32c(payload), 0)
        records += payload + bytes(-len(payload) % 8)
    header = b"VXC\x1a" + struct.pack("<HH4sIQI", 1, 0, b"OSNP", 0, 0, 2)
    return header + struct.pack("<I", crc32c(header)) + records


def entry(ident):
    zero = [0, 0, 0, 0]
    return {"s": {"id": ident, "st": {"count": 0, "scount": 0, "min": zero, "max": zero, "smin": zero, "smax": zero,
                                      "extent": {"o": 0}}}}


def history_plist(ident):
    return plistlib.dumps([entry(ident)], fmt=plistlib.FMT_BINARY)


def reencoded_contents():
    """Original-encoding contents with a snapshot, so readers report the root as Swift's encoder writes it again:
    the -0.0 after 0.0 becomes 0.0, while composed and decomposed strings stay apart."""
    root = {"a": 1.5, "b": 2.5, "c": "\u00e9", "d": "e\u0301", "snapshots": [entry({"c": 0, "s": 1, "t": 0})], "v": 4}
    data = plistlib.dumps(root, fmt=plistlib.FMT_BINARY)
    for placeholder, value in ((1.5, 0.0), (2.5, -0.0)):
        data = data.replace(b"\x23" + struct.pack(">d", placeholder), b"\x23" + struct.pack(">d", value))
    return data


def uid_contents():
    """Original-encoding contents with no snapshots whose metadata holds a UID, which the dump has no form for."""
    return plistlib.dumps({"snapshots": [], "v": 4, "x": plistlib.UID(1)}, fmt=plistlib.FMT_BINARY)


def null_session_history():
    """An original-encoding history entry whose id.s is null: extras keep the change as CBOR null."""
    data = bytearray(history_plist({"c": 0, "s": True, "t": 0}))
    size, count, table = data[-26], struct.unpack(">Q", data[-24:-16])[0], struct.unpack(">Q", data[-8:])[0]
    for k in range(count):
        at = int.from_bytes(data[table + k * size:table + (k + 1) * size], "big")
        if data[at] == 0x09:
            data[at] = 0x00
    return bytes(data)


def lzfse_freqs(freqs):
    """The packed bvx2 frequency table for 360 counts given as {index: count}; each count is 0 or 24 to 1047."""
    out, bits, count = bytearray(), 0, 0
    for k in range(360):
        f = freqs.get(k, 0)
        assert f == 0 or 24 <= f <= 1047
        bits |= ((f - 24) << 4 | 15 if f else 0) << count
        count += 14 if f else 2
        while count >= 8:
            out.append(bits & 255)
            bits >>= 8
            count -= 8
    assert count == 0
    return bytes(out)


def lzfse_zero_block(matches):
    """A bvx2 block in which each match takes one literal zero and copies the byte before it 312 to 2359 times, the
    lengths in `matches`. Every table has a single symbol, so the only coded bits are the 11 extra bits of each length."""
    freqs = lzfse_freqs({1: 64, 20 + 19: 64, 40 + 1: 256, 104: 1024})
    stream = 0
    for m in matches:
        assert 312 <= m <= 2359
        stream = stream << 11 | (m - 312)
    pad = -11 * len(matches) % 8 + 64
    lmd = (stream << pad).to_bytes((11 * len(matches) + pad) // 8, "big")[::-1]
    literal = bytes(8)
    n = len(matches)
    v0 = n | len(literal) << 20 | n << 40 | 7 << 60
    v1 = len(lmd) << 40 | 7 << 60
    return (b"bvx2" + struct.pack("<IQQQ", n + sum(matches), v0, v1, 32 + len(freqs)) + freqs + literal + lmd)


def inflate_over_limit(size):
    """Original-encoding contents {"snapshots": [], "v": 4, "x": <`size` zero bytes>} as an LZFSE stream: raw blocks
    for the plist around the data, and bvx2 blocks of 10000 matches for the zeros."""
    head = (b"bplist00\xD3\x01\x02\x03\x04\x05\x06\x59snapshots\x51v\x51x\xA0\x10\x04\x4F\x12"
            + struct.pack(">I", size))
    tail = struct.pack(">7I6xBBQQQ", 8, 15, 25, 27, 29, 30, 32, 4, 1, 7, 0, len(head) + size)
    matches = [2359] * (size // 2360)
    if size % 2360:
        matches.append(size % 2360 - 1)
    blocks = b"".join(lzfse_zero_block(matches[k:k + 10000]) for k in range(0, len(matches), 10000))
    return (b"bvx-" + struct.pack("<I", len(head)) + head + blocks + b"bvx-" + struct.pack("<I", len(tail)) + tail
            + b"bvx$")


def zip_scene(name, stored, data):
    """A ZIP scene whose one object names "Café.vmaxb"; the entry name is the bytes `stored`, with flag bit 11 clear,
    so readers decode it as CP437."""
    placeholder = ("x" * len(stored)).encode()
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_STORED) as archive:
        manifest = json.dumps({"v": 3, "objects": [{"id": "A", "data": "Café.vmaxb"}]})
        archive.writestr(zipfile.ZipInfo("scene.json", (1980, 1, 1, 0, 0, 0)), manifest)
        archive.writestr(zipfile.ZipInfo(placeholder.decode(), (1980, 1, 1, 0, 0, 0)), data)
    (limits / name).write_bytes(out.getvalue().replace(placeholder, stored))


def zip_end_edit(source, name, at, change):
    """A copy of the ZIP vector `source` whose end record has the 16-bit count (at 10) or 32-bit size (at 12) of its
    central directory raised by `change`, so the directory no longer ends where the end record starts."""
    data = bytearray((limits / source).read_bytes())
    end = data.rfind(b"PK\x05\x06")
    form = "<H" if at == 10 else "<I"
    struct.pack_into(form, data, end + at, struct.unpack_from(form, data, end + at)[0] + change)
    (limits / name).write_bytes(bytes(data))


def date_history(field):
    """A history entry with a plist date in `field`: Swift reads integers through NSNumber, and a date is not one."""
    item = entry({"c": 0, "s": 1, "t": 0})
    when = datetime.datetime(2001, 1, 1, 0, 0, 3)
    if field == "t":
        item["s"]["id"]["t"] = when
    else:
        item["s"]["st"][field] = when
    return plistlib.dumps([item], fmt=plistlib.FMT_BINARY)


def nested_json(depth):
    """{"x": [[...]]} with the deepest array at `depth`."""
    return '{"x": ' + "[" * depth + "]" * depth + "}"


def scene(name, manifest, animation=None):
    path = limits / name
    if path.exists():
        shutil.rmtree(path)
    path.mkdir()
    (path / "scene.json").write_text(manifest)
    if animation is not None:
        (path / "animations.vmaxa").write_text(animation)


MANIFEST = """plist-shared.plist.vmaxb contents error
plist-depth-100.plist.vmaxb contents plist-depth-100.txt
plist-depth-101.plist.vmaxb contents error
cbor-depth-100.compact.vmaxhvsb history cbor-depth-100.txt
cbor-depth-101.compact.vmaxhvsb history error
smsk-map-key.compact-smsk.vmaxhvsb history error
chunk-4095.plist.vmaxhvsb history chunk-4095.txt
chunk-4096.plist.vmaxhvsb history error
chunk-missing.plist.vmaxhvsb history error
literal-raw.vxc.vmaxhvsb history literal-raw.txt
reencoded.plist.vmaxb contents reencoded.txt
uid-metadata.plist.vmaxb contents error
null-session.plist.vmaxhvsb history null-session.txt
int16-max.plist.vmaxhvsb history int16-max.txt
int16-high.plist.vmaxhvsb history int16-high.txt
date-type.plist.vmaxhvsb history date-type.txt
date-ecnt.plist.vmaxhvsb history error
lzvn-empty-match.vmaxhvsb history error
inflate-over-1gib.original.vmaxb contents error
real-session-1e19.plist.vmaxhvsb history real-session-1e19.txt
real-session-ninf.plist.vmaxhvsb history real-session-ninf.txt
real-session-nan.plist.vmaxhvsb history real-session-nan.txt
cp437-name.vmax.zip scene cp437-name.txt
utf8-unflagged-name.vmax.zip scene utf8-unflagged-name.txt
zip-count-high.vmax.zip scene error
zip-size-high.vmax.zip scene error
nonfinite.vmax scene error
nonfinite-animation.vmax scene nonfinite-animation.txt
json-depth-100.vmax scene json-depth-100.txt
json-depth-101.vmax scene json-depth-101.txt
scene-depth-101.vmax scene error
budget-1gib.vmax scene budget-1gib.txt
budget-1gib-plus-1.vmax scene error
"""


def main():
    limits.mkdir(exist_ok=True)
    (limits / "manifest.txt").write_text(MANIFEST)
    files = {
        "plist-shared.plist.vmaxb": contents_root(shared_arrays(30)),
        "plist-depth-100.plist.vmaxb": contents_root(nested_arrays(100)),
        "plist-depth-101.plist.vmaxb": contents_root(nested_arrays(101)),
        "cbor-depth-100.compact.vmaxhvsb": absent_history(nested_extension(100)),
        "cbor-depth-101.compact.vmaxhvsb": absent_history(nested_extension(101)),
        "smsk-map-key.compact-smsk.vmaxhvsb": absent_history(masks=b"\xA1\xA0\x00"),
        "chunk-4095.plist.vmaxhvsb": history_plist({"c": 4095, "s": 1, "t": 0}),
        "chunk-4096.plist.vmaxhvsb": history_plist({"c": 4096, "s": 1, "t": 0}),
        "chunk-missing.plist.vmaxhvsb": history_plist({"s": 1, "t": 0}),
        "literal-raw.vxc.vmaxhvsb": literal_raw_vxc(),
        "reencoded.plist.vmaxb": reencoded_contents(),
        "uid-metadata.plist.vmaxb": uid_contents(),
        "null-session.plist.vmaxhvsb": null_session_history(),
        "int16-max.plist.vmaxhvsb": plistlib.dumps([dict(entry({"c": 0, "s": 1, "t": 0}), x=(1 << 64) - 1)],
                                                   fmt=plistlib.FMT_BINARY),
        "int16-high.plist.vmaxhvsb": plistlib.dumps([dict(entry({"c": 0, "s": 1, "t": 0}), x=1 << 63)],
                                                    fmt=plistlib.FMT_BINARY),
        "date-type.plist.vmaxhvsb": date_history("t"),
        "date-ecnt.plist.vmaxhvsb": date_history("ecnt"),
        "lzvn-empty-match.vmaxhvsb": b"bvxn" + struct.pack("<II", 0, 8) + b"\x00\x05\x06" + bytes(5) + b"bvx$",
        "inflate-over-1gib.original.vmaxb": inflate_over_limit((1 << 30) + (1 << 20)),
        "real-session-1e19.plist.vmaxhvsb": history_plist({"c": 0, "s": 1e19, "t": 0}),
        "real-session-ninf.plist.vmaxhvsb": history_plist({"c": 0, "s": float("-inf"), "t": 0}),
        "real-session-nan.plist.vmaxhvsb": history_plist({"c": 0, "s": float("nan"), "t": 0}),
    }
    for name, data in files.items():
        (limits / name).write_bytes(data)
    scene("json-depth-100.vmax", '{"v": 6, "objects": []}', nested_json(100))
    scene("json-depth-101.vmax", '{"v": 6, "objects": []}', nested_json(101))
    contents = (limits.parent / "contents-selection.compact.vmaxb").read_bytes()
    zip_scene("cp437-name.vmax.zip", "Café.vmaxb".encode("cp437"), contents)
    zip_scene("utf8-unflagged-name.vmax.zip", "Café.vmaxb".encode("utf-8"), contents)
    zip_end_edit("cp437-name.vmax.zip", "zip-count-high.vmax.zip", 10, 1)
    zip_end_edit("cp437-name.vmax.zip", "zip-size-high.vmax.zip", 12, 1)
    scene("nonfinite.vmax", '{"v": 6, "objects": [{"id": "A", "t_p": [1e400, 0, 0]}]}')
    scene("nonfinite-animation.vmax", '{"v": 6, "objects": []}', '{"x": 1e400}')
    scene("scene-depth-101.vmax", '{"v": 6, "objects": [], "x": ' + "[" * 101 + "]" * 101 + "}")
    two = '{"v": 3, "objects": [{"id": "A", "data": "c0.vmaxb"}, {"id": "B", "data": "c1.vmaxb"}]}'
    for name, extra in (("budget-1gib.vmax", []), ("budget-1gib-plus-1.vmax", [1])):
        scene(name, two)
        (limits / name / "c0.vmaxb").write_bytes(declared_runs([1 << 20] * 512))
        (limits / name / "c1.vmaxb").write_bytes(declared_runs([1 << 20] * 512 + extra))


if __name__ == "__main__":
    main()
