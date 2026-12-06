"""Read and write compact Voxel Max records (SPEC §4). Python 3.9+, stdlib only."""
from dataclasses import dataclass
from typing import Optional
import struct

MAGIC = b"VXC\x1a"
CONTENTS, HISTORY = 2, 3
NONE, META, SIDX, SDAT, SMSK, MASK = range(6)
RAW, LZ4, LZFSE = range(3)
LIMIT = 1 << 30


def _table():
    values = []
    for n in range(256):
        for _ in range(8):
            n = (n >> 1) ^ (0x82F63B78 if n & 1 else 0)
        values.append(n)
    return values


_TABLE = _table()


def _checksum(payload, header):
    n = 0xFFFFFFFF
    for block in (payload, header):
        for b in block:
            n = (n >> 8) ^ _TABLE[(n ^ b) & 255]
    return n ^ 0xFFFFFFFF


@dataclass(frozen=True)
class Record:
    record_type: int
    codec: int
    stored: bytes
    decoded_size: Optional[int] = None


def _length(data, at):
    n = 0
    for shift in range(0, 35, 7):
        if at >= len(data):
            break
        b = data[at]
        at += 1
        n |= (b & 127) << shift
        if n > LIMIT:
            break
        if not b & 128:
            return n, at
    raise ValueError("invalid record length")


def _varint(n):
    if not isinstance(n, int) or not 0 <= n <= LIMIT:
        raise ValueError("invalid record length")
    result = bytearray()
    while n >= 128:
        result.append(128 | (n & 127))
        n >>= 7
    result.append(n)
    return result


def _check_set(kind, records):
    types = [r.record_type for r in records]
    if (kind not in (CONTENTS, HISTORY) or not records
            or types.count(META) != int(kind == CONTENTS)
            or types.count(SIDX) > 1 or types.count(SMSK) + types.count(MASK) > 1
            or (any(t in (SDAT, SMSK, MASK) for t in types) and SIDX not in types)):
        raise ValueError("invalid record set")
    if NONE in types and (kind != HISTORY or types != [NONE] or records[0].codec or records[0].stored):
        raise ValueError("invalid empty history")


def read(data):
    """Return (kind, records) after checking all outer checksums and lengths."""
    if not data.startswith(MAGIC):
        raise ValueError("expected compact object file; decode the original encoding with vmax_object.ObjectCodec")
    if len(data) < 9:
        raise ValueError("truncated compact object file")
    kind, at, records = data[4] >> 6, 4, []
    while at < len(data):
        start = at
        tag = data[at]
        at += 1
        typ, codec, more = tag & 7, (tag >> 3) & 3, bool(tag & 32)
        if tag >> 6 != kind or typ > MASK or codec > LZFSE:
            raise ValueError("unsupported record tag")
        stored, decoded = None, None
        if more:
            stored, at = _length(data, at)
        if codec and (more or typ != META):
            decoded, at = _length(data, at)
        elif codec == LZ4:
            raise ValueError("final compressed META requires LZFSE")
        room = len(data) - at - 4
        n = room if stored is None else stored
        if not 0 <= n <= min(room, LIMIT):
            raise ValueError("invalid stored length")
        payload = data[at:at+n]
        crc = struct.unpack_from("<I", data, at+n)[0]
        if crc != _checksum(payload, data[start:at]):
            raise ValueError("record checksum mismatch")
        records.append(Record(typ, codec, payload, n if codec == RAW else decoded))
        at += n + 4
        if not more:
            _check_set(kind, records)
            return kind, records
    raise ValueError("missing final record")


def write(kind, records):
    """Encode stored records and refresh their checksums. Input payloads stay opaque."""
    records = list(records)
    _check_set(kind, records)
    out = bytearray(MAGIC)
    for i, r in enumerate(records):
        more = i + 1 < len(records)
        if r.record_type not in range(6) or r.codec not in range(3) or len(r.stored) > LIMIT:
            raise ValueError("invalid record")
        h = bytearray([(kind << 6) | (more << 5) | (r.codec << 3) | r.record_type])
        if more:
            h += _varint(len(r.stored))
        if r.codec and (more or r.record_type != META):
            h += _varint(r.decoded_size)
        elif r.codec == LZ4:
            raise ValueError("final compressed META requires LZFSE")
        elif not r.codec and r.decoded_size not in (None, len(r.stored)):
            raise ValueError("raw payload length mismatch")
        out += h
        out += r.stored
        out += struct.pack("<I", _checksum(r.stored, h))
    return bytes(out)
