"""Read Voxel Max .vmax scenes: object contents, saved selections, history, palettes and animation.

Python 3.9+, standard library only. SPEC.md and docs/ in this repository define the format.

    import vmax
    scene = vmax.read_scene("Beacon.vmax")          # a directory, a .vmax.zip or a zipped .vmax
    for obj in scene.objects:
        for x, y, z, layer, colour in obj.contents.voxels():
            ...

The LZFSE decoder is a port of the reference implementation (https://github.com/lzfse/lzfse):

Copyright (c) 2015-2016, Apple Inc. All rights reserved.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
following conditions are met:

1.  Redistributions of source code must retain the above copyright notice, this list of conditions and the following
    disclaimer.
2.  Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
    following disclaimer in the documentation and/or other materials provided with the distribution.
3.  Neither the name of the copyright holder(s) nor the names of any contributors may be used to endorse or promote
    products derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
"""
from array import array
from bisect import bisect_right
from collections.abc import Mapping
from dataclasses import dataclass, field
from functools import lru_cache
from hashlib import sha256
import io
from itertools import chain, compress
import json
import math
from operator import itemgetter
from pathlib import Path
import struct
import sys
from typing import Any, Dict, List, Optional, Tuple, Union
import zipfile
import zlib

__all__ = ["FormatError", "Float32", "Date", "UID", "Stats", "Snapshot", "ObjectContents", "History", "Palette",
           "Material", "SceneNode", "Scene", "read_contents", "read_history", "read_scene", "plist_loads",
           "lzfse_decode", "lz4_decode", "crc32c", "contents_summary", "history_summary", "scene_summary"]

MAGIC = b"VXC\x1a"
PLIST = b"bplist00"
DATA = (bytes, memoryview)
LIMIT = 1 << 30
MAX_DEPTH = 100
VOXELS_PER_CHUNK = 32768


class FormatError(ValueError):
    """The input is not a valid .vmax file, or uses a feature this reader declines."""


def _fail(message):
    raise FormatError(message)


class _OverLimit(FormatError):
    """Inflating would pass the limit the caller set."""


# MARK: CRC-32C (SPEC §4)

def _crc_table():
    table = []
    for n in range(256):
        for _ in range(8):
            n = (n >> 1) ^ (0x82F63B78 if n & 1 else 0)
        table.append(n)
    return table


_CRC = _crc_table()


_CRC_BLOCK = 64


@lru_cache(maxsize=None)
def _crc_columns():
    """For each byte position r of a 64-byte block and each byte j of the CRC: a bytes.translate table giving that
    byte of the CRC of a block holding only byte r. Then, for each byte j of a CRC, its CRC after 64 zero bytes."""
    table = _CRC
    by_distance = [list(table)]
    for _ in range(1, _CRC_BLOCK):
        by_distance.append([(c >> 8) ^ table[c & 255] for c in by_distance[-1]])
    columns = [[bytes((v >> (8 * j)) & 255 for v in by_distance[_CRC_BLOCK - 1 - r]) for j in range(4)]
               for r in range(_CRC_BLOCK)]

    def after_zeros(n):
        for _ in range(_CRC_BLOCK):
            n = (n >> 8) ^ table[n & 255]
        return n

    return columns, [[after_zeros(v << (8 * j)) for v in range(256)] for j in range(4)]


def crc32c(data, seed=0):
    """CRC-32C (Castagnoli). From 256 bytes on, each 64-byte block's own CRC comes from bytes.translate over every 64th
    byte and integer XOR, so Python runs one step per block instead of one per byte."""
    n = seed ^ 0xFFFFFFFF
    table = _CRC
    view = memoryview(data)
    blocks = len(view) // _CRC_BLOCK if len(view) >= 256 else 0
    if blocks:
        body = bytes(view[:blocks * _CRC_BLOCK])
        columns, after = _crc_columns()
        planes = []
        for j in range(4):
            acc = 0
            for r in range(_CRC_BLOCK):
                acc ^= int.from_bytes(body[r::_CRC_BLOCK].translate(columns[r][j]), "little")
            planes.append(acc.to_bytes(blocks, "little"))
        a0, a1, a2, a3 = after
        for b0, b1, b2, b3 in zip(*planes):
            n = a0[n & 255] ^ a1[(n >> 8) & 255] ^ a2[(n >> 16) & 255] ^ a3[n >> 24] ^ (b0 | b1 << 8 | b2 << 16 | b3 << 24)
    for b in view[blocks * _CRC_BLOCK:]:
        n = (n >> 8) ^ table[(n ^ b) & 255]
    return n ^ 0xFFFFFFFF


# MARK: LZ4 raw blocks

def lz4_decode(src, size):
    """Decode one raw LZ4 block that must expand to exactly `size` bytes."""
    out = bytearray()
    i, n = 0, len(src)
    while True:
        if i >= n:
            _fail("truncated LZ4 block")
        token = src[i]
        i += 1
        literal = token >> 4
        if literal == 15:
            while True:
                if i >= n:
                    _fail("truncated LZ4 length")
                b = src[i]
                i += 1
                literal += b
                if b != 255:
                    break
        if i + literal > n or len(out) + literal > size:
            _fail("LZ4 literals out of range")
        out += src[i:i + literal]
        i += literal
        if i == n:
            break
        if i + 2 > n:
            _fail("truncated LZ4 offset")
        offset = src[i] | src[i + 1] << 8
        i += 2
        if offset == 0 or offset > len(out):
            _fail("invalid LZ4 match offset")
        match = token & 15
        if match == 15:
            while True:
                if i >= n:
                    _fail("truncated LZ4 length")
                b = src[i]
                i += 1
                match += b
                if b != 255:
                    break
        match += 4
        if len(out) + match > size:
            _fail("LZ4 output exceeds its declared size")
        _copy_match(out, offset, match)
    if len(out) != size:
        _fail("LZ4 block size differs from its declared size")
    return out


def _copy_match(out, distance, length):
    """Append `length` bytes copied from `distance` back. An overlapping match repeats its pattern, so it doubles the
    copied run in place, with no temporary as long as the match."""
    start = len(out) - distance
    end = len(out) + length
    while len(out) < end:
        out += out[start:start + min(len(out) - start, end - len(out))]


# MARK: LZFSE (port of the reference decoder)

_L_BITS = (0,) * 16 + (2, 3, 5, 8)
_L_BASE = tuple(range(16)) + (16, 20, 28, 60)
_M_BITS = (0,) * 16 + (3, 5, 8, 11)
_M_BASE = tuple(range(16)) + (16, 24, 56, 312)
_D_BITS = tuple(b for b in range(16) for _ in range(4))
_D_BASE = (0, 1, 2, 3, 4, 6, 8, 10, 12, 16, 20, 24, 28, 36, 44, 52, 60, 76, 92, 108, 124, 156, 188, 220, 252, 316, 380,
           444, 508, 636, 764, 892, 1020, 1276, 1532, 1788, 2044, 2556, 3068, 3580, 4092, 5116, 6140, 7164, 8188, 10236,
           12284, 14332, 16380, 20476, 24572, 28668, 32764, 40956, 49148, 57340, 65532, 81916, 98300, 114684, 131068,
           163836, 196604, 229372)
_FREQ_NBITS = (2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14) * 2
_FREQ_VALUE = (0, 2, 1, 4, 0, 3, 1, -1, 0, 2, 1, 5, 0, 3, 1, -1, 0, 2, 1, 6, 0, 3, 1, -1, 0, 2, 1, 7, 0, 3, 1, -1)
_MASKS = tuple((1 << n) - 1 for n in range(65))
_LITERALS_PER_BLOCK = 40000
_MATCHES_PER_BLOCK = 10000


class _Bits:
    """The start of an FSE input stream, which is read backwards from the end of a payload. The decode loops keep its
    position, accumulator and bit count in local variables."""
    __slots__ = ("data", "pos", "accum", "count")

    def __init__(self, data, end, n, start):
        width = 8 if n else 7
        if end - width < start:
            _fail("LZFSE bit stream out of range")
        self.data = data
        self.pos = end - width
        self.accum = int.from_bytes(data[self.pos:end], "little")
        self.count = n + 64 if n else 56
        if not 56 <= self.count < 64 or self.accum >> self.count:
            _fail("invalid LZFSE bit stream")


def _fse_table(nstates, freq, bits=None, base=None):
    table = [None] * nstates
    width = nstates.bit_length()
    at = 0
    for symbol, f in enumerate(freq):
        if not f:
            continue
        k = width - f.bit_length()
        j0 = ((2 * nstates) >> k) - f
        for j in range(f):
            shift, delta = (k, ((f + j) << k) - nstates) if j < j0 else (k - 1, (j - j0) << (k - 1))
            table[at] = (shift, symbol, delta) if bits is None else (shift + bits[symbol], bits[symbol], delta, base[symbol])
            at += 1
    return table


def _lzfse_block(src, i, out, limit):
    n = len(src)
    if src[i:i + 4] == b"bvx2":
        if i + 32 > n:
            _fail("truncated LZFSE block header")
        raw, v0, v1, v2 = struct.unpack_from("<IQQQ", src, i + 4)
        header = v2 & 0xFFFFFFFF
        if header < 32 or i + header > n:
            _fail("truncated LZFSE block header")
        n_literals, literal_payload, n_matches = v0 & 0xFFFFF, (v0 >> 20) & 0xFFFFF, (v0 >> 40) & 0xFFFFF
        literal_bits = ((v0 >> 60) & 7) - 7
        literal_states = [(v1 >> (10 * k)) & 0x3FF for k in range(4)]
        lmd_payload, lmd_bits = (v1 >> 40) & 0xFFFFF, ((v1 >> 60) & 7) - 7
        l_state, m_state, d_state = (v2 >> 32) & 0x3FF, (v2 >> 42) & 0x3FF, (v2 >> 52) & 0x3FF
        freq = [0] * 360
        p, end = i + 32, i + header
        if p != end:
            accum = count = 0
            for k in range(360):
                while p < end and count + 8 <= 32:
                    accum |= src[p] << count
                    count += 8
                    p += 1
                b = accum & 31
                nbits = _FREQ_NBITS[b]
                if nbits == 8:
                    freq[k] = 8 + ((accum >> 4) & 0xF)
                elif nbits == 14:
                    freq[k] = 24 + ((accum >> 4) & 0x3FF)
                else:
                    freq[k] = _FREQ_VALUE[b]
                if nbits > count:
                    _fail("invalid LZFSE frequency table")
                accum >>= nbits
                count -= nbits
            if count >= 8 or p != end:
                _fail("invalid LZFSE frequency table")
    else:
        header = 772
        if i + header > n:
            _fail("truncated LZFSE block header")
        raw, _, n_literals, n_matches, literal_payload, lmd_payload, literal_bits = struct.unpack_from("<7i", src, i + 4)
        literal_states = list(struct.unpack_from("<4H", src, i + 32))
        lmd_bits, l_state, m_state, d_state = struct.unpack_from("<i3H", src, i + 40)
        freq = list(struct.unpack_from("<360H", src, i + 50))
        if min(n_literals, n_matches, literal_payload, lmd_payload) < 0:
            _fail("invalid LZFSE block header")
    l_freq, m_freq, d_freq, literal_freq = freq[:20], freq[20:40], freq[40:104], freq[104:]
    if (n_literals > _LITERALS_PER_BLOCK or n_matches > _MATCHES_PER_BLOCK or max(literal_states) >= 1024
            or l_state >= 64 or m_state >= 64 or d_state >= 256 or sum(l_freq) > 64 or sum(m_freq) > 64
            or sum(d_freq) > 256 or sum(literal_freq) > 1024):
        _fail("invalid LZFSE block header")
    literal_start = i + header
    literal_end = literal_start + literal_payload
    lmd_end = literal_end + lmd_payload
    if lmd_end > n:
        _fail("truncated LZFSE block")
    table = _fse_table(1024, literal_freq)
    bits = _Bits(src, literal_end, literal_bits, 0)
    pos, accum, count = bits.pos, bits.accum, bits.count
    masks = _MASKS
    literals = bytearray()
    put = literals.append
    s0, s1, s2, s3 = literal_states
    try:
        for _ in range(0, n_literals, 4):
            k = (63 - count) & ~7
            if k:
                p = pos - (k >> 3)
                if p < 0:
                    _fail("LZFSE bit stream out of range")
                accum = (accum << k) | int.from_bytes(src[p:pos], "little")
                count += k
                pos = p
            shift, symbol, delta = table[s0]
            count -= shift
            s0 = delta + (accum >> count)
            accum &= masks[count]
            put(symbol)
            shift, symbol, delta = table[s1]
            count -= shift
            s1 = delta + (accum >> count)
            accum &= masks[count]
            put(symbol)
            shift, symbol, delta = table[s2]
            count -= shift
            s2 = delta + (accum >> count)
            accum &= masks[count]
            put(symbol)
            shift, symbol, delta = table[s3]
            count -= shift
            s3 = delta + (accum >> count)
            accum &= masks[count]
            put(symbol)
        l_table, m_table, d_table = (_fse_table(64, l_freq, _L_BITS, _L_BASE), _fse_table(64, m_freq, _M_BITS, _M_BASE),
                                     _fse_table(256, d_freq, _D_BITS, _D_BASE))
        bits = _Bits(src, lmd_end, lmd_bits, literal_end)
        pos, accum, count = bits.pos, bits.accum, bits.count
        distance = -1
        cursor = 0
        block_start = len(out)
        for _ in range(n_matches):
            k = (63 - count) & ~7
            if k:
                p = pos - (k >> 3)
                if p < 0:
                    _fail("LZFSE bit stream out of range")
                accum = (accum << k) | int.from_bytes(src[p:pos], "little")
                count += k
                pos = p
            total, extra, delta, base = l_table[l_state]
            count -= total
            value = accum >> count
            accum &= masks[count]
            l_state = delta + (value >> extra)
            length = base + (value & masks[extra])
            total, extra, delta, base = m_table[m_state]
            count -= total
            value = accum >> count
            accum &= masks[count]
            m_state = delta + (value >> extra)
            match = base + (value & masks[extra])
            total, extra, delta, base = d_table[d_state]
            count -= total
            value = accum >> count
            accum &= masks[count]
            d_state = delta + (value >> extra)
            distance = base + (value & masks[extra]) or distance
            if cursor + length > len(literals) or distance < 0 or distance > len(out) + length:
                _fail("invalid LZFSE match")
            out += literals[cursor:cursor + length]
            cursor += length
            if match:
                if len(out) + match > limit:
                    raise _OverLimit("LZFSE output exceeds its limit")
                _copy_match(out, distance, match)
            if len(out) > limit:
                raise _OverLimit("LZFSE output exceeds its limit")
    except FormatError:
        raise
    except ValueError:
        _fail("LZFSE bit stream underflow")
    except (TypeError, IndexError):
        _fail("invalid LZFSE state")
    if len(out) - block_start != raw:
        _fail("LZFSE block size differs from its header")
    return lmd_end


def _lzvn_kind(op):
    if op >= 0xF0:
        return "lrg_m" if op == 0xF0 else "sml_m"
    if op >= 0xE0:
        return "lrg_l" if op == 0xE0 else "sml_l"
    if 0xA0 <= op < 0xC0:
        return "med_d"
    if 0x70 <= op < 0x80 or 0xD0 <= op < 0xE0:
        return "udef"
    if op & 7 == 7:
        return "lrg_d"
    if op & 7 == 6:
        return "eos" if op == 6 else "nop" if op in (0x0E, 0x16) else "udef" if op < 0x40 else "pre_d"
    return "sml_d"


_LZVN = tuple(_lzvn_kind(op) for op in range(256))


def _lzvn_block(src, i, end, out, raw):
    target = len(out) + raw
    distance = 0
    while True:
        if i >= end:
            _fail("LZVN stream has no end marker")
        op = src[i]
        kind = _LZVN[op]
        literal = match = 0
        if kind == "eos":
            if i + 8 > end:
                _fail("truncated LZVN end marker")
            i += 8
            break
        if kind == "nop":
            i += 1
            continue
        if kind == "udef":
            _fail("undefined LZVN opcode")
        if kind in ("sml_d", "med_d", "lrg_d", "pre_d"):
            size = {"sml_d": 2, "med_d": 3, "lrg_d": 3, "pre_d": 1}[kind]
            literal = (op >> 3) & 3 if kind == "med_d" else op >> 6
            if i + size + literal > end:
                _fail("truncated LZVN stream")
            if kind == "sml_d":
                match, distance = ((op >> 3) & 7) + 3, (op & 7) << 8 | src[i + 1]
            elif kind == "med_d":
                word = src[i + 1] | src[i + 2] << 8
                match, distance = (((op & 7) << 2) | (word & 3)) + 3, word >> 2
            elif kind == "lrg_d":
                match, distance = ((op >> 3) & 7) + 3, src[i + 1] | src[i + 2] << 8
            else:
                match = ((op >> 3) & 7) + 3
            i += size
        elif kind in ("sml_l", "lrg_l"):
            size = 1 if kind == "sml_l" else 2
            if i + size > end:
                _fail("truncated LZVN stream")
            literal = op & 15 if kind == "sml_l" else src[i + 1] + 16
            if i + size + literal > end:
                _fail("truncated LZVN stream")
            i += size
        else:
            size = 1 if kind == "sml_m" else 2
            if i + size > end:
                _fail("truncated LZVN stream")
            match = op & 15 if kind == "sml_m" else src[i + 1] + 16
            i += size
        if len(out) + literal + match > target:
            _fail("LZVN output exceeds its block size")
        out += src[i:i + literal]
        i += literal
        if match:
            if distance == 0 or distance > len(out):
                _fail("invalid LZVN match distance")
            _copy_match(out, distance, match)
    if i != end or len(out) != target:
        _fail("LZVN block sizes differ from its header")


def lzfse_decode(src, limit=LIMIT):
    """Decode an LZFSE stream. Returns the output and the offset just past the end-of-stream block."""
    out = bytearray()
    i, n = 0, len(src)
    while True:
        if i + 4 > n:
            _fail("truncated LZFSE stream")
        magic = bytes(src[i:i + 4])
        if magic == b"bvx$":
            return out, i + 4
        if magic == b"bvx-":
            if i + 8 > n:
                _fail("truncated LZFSE block header")
            raw, = struct.unpack_from("<I", src, i + 4)
            i += 8
            if i + raw > n:
                _fail("LZFSE raw block out of range")
            if len(out) + raw > limit:
                raise _OverLimit("LZFSE output exceeds its limit")
            out += src[i:i + raw]
            i += raw
        elif magic == b"bvxn":
            if i + 12 > n:
                _fail("truncated LZFSE block header")
            raw, payload = struct.unpack_from("<II", src, i + 4)
            i += 12
            if i + payload > n:
                _fail("LZVN block out of range")
            if len(out) + raw > limit:
                raise _OverLimit("LZFSE output exceeds its limit")
            _lzvn_block(src, i, i + payload, out, raw)
            i += payload
        elif magic in (b"bvx1", b"bvx2"):
            i = _lzfse_block(src, i, out, limit)
        else:
            _fail("invalid LZFSE block")


def _decompress(stored, raw, codec):
    if raw > LIMIT:
        _fail("declared raw length exceeds 1 GiB")
    if codec == 0:
        if len(stored) != raw:
            _fail("stored length differs from raw length")
        return bytes(stored)
    if raw == 0:
        return b""
    if codec == 1:
        return lz4_decode(stored, raw)
    if codec == 2:
        data, _ = lzfse_decode(stored, raw)
        if len(data) != raw:
            _fail("LZFSE output differs from its declared size")
        return data
    _fail("unsupported codec")


# MARK: Binary property lists

class Float32(float):
    """A 4-byte real in a property list."""


class Date(float):
    """A property list date: seconds since 1 January 2001, 00:00 UTC."""


class UID(int):
    """A keyed-archiver object reference."""


def plist_loads(data):
    """Parse an Apple binary property list (bplist00). Keeps 4-byte and 8-byte reals apart. Data values are read-only
    memoryviews of `data`, not copies: bytes(value) makes an owned copy, and a value keeps `data` alive."""
    if not isinstance(data, (bytes, bytearray)):
        data = bytes(data)
    view = memoryview(data).toreadonly()
    if len(data) < 40 or not data.startswith(PLIST):
        _fail("not a binary property list")
    offset_size, ref_size, count, top, table = struct.unpack_from(">6xBBQQQ", data, len(data) - 32)
    end = len(data) - 32
    if not 1 <= offset_size <= 8 or not 1 <= ref_size <= 8 or count < 1 or top >= count or table < 9 \
            or table + count * offset_size > end:
        _fail("invalid property list trailer")
    offsets = [int.from_bytes(data[table + k * offset_size:table + (k + 1) * offset_size], "big") for k in range(count)]
    cache, sizes, heights, payloads = {}, {}, {}, {}
    active = set()
    byte_budget = 64 * len(data) + (64 << 20)

    def need(at, size):
        if at < 8 or size < 0 or at + size > table:
            _fail("property list object out of range")

    def length(at, low):
        if low != 15:
            return low, at + 1
        need(at + 1, 1)
        marker = data[at + 1]
        if marker >> 4 != 1 or marker & 15 > 3:
            _fail("invalid property list length")
        size = 1 << (marker & 15)
        need(at + 2, size)
        return int.from_bytes(data[at + 2:at + 2 + size], "big"), at + 2 + size

    def refs(at, n):
        need(at, n * ref_size)
        return [int.from_bytes(data[at + k * ref_size:at + (k + 1) * ref_size], "big") for k in range(n)]

    def value(ref, depth):
        if ref >= count:
            _fail("property list reference out of range")
        if ref in active:
            _fail("property list cycle")
        if depth + heights.get(ref, 0) > MAX_DEPTH:
            _fail("property list nested too deeply")
        if ref in cache:
            return cache[ref]
        at = offsets[ref]
        need(at, 1)
        marker = data[at]
        kind, low = marker >> 4, marker & 15
        if kind == 0:
            if marker == 0x08:
                result = False
            elif marker == 0x09:
                result = True
            elif marker == 0x00:
                result = None
            else:
                _fail("invalid property list marker")
        elif kind == 1:
            if low > 4:
                _fail("invalid property list integer")
            size = 1 << low
            need(at + 1, size)
            raw = data[at + 1:at + 1 + size]
            result = int.from_bytes(raw, "big", signed=size == 8) if size <= 8 else int.from_bytes(raw[8:], "big")
        elif kind == 2:
            if low not in (2, 3):
                _fail("invalid property list real")
            need(at + 1, 1 << low)
            result = Float32(struct.unpack_from(">f", data, at + 1)[0]) if low == 2 else struct.unpack_from(">d", data, at + 1)[0]
        elif marker == 0x33:
            need(at + 1, 8)
            result = Date(struct.unpack_from(">d", data, at + 1)[0])
        elif kind in (4, 5, 6):
            n, start = length(at, low)
            size = n * 2 if kind == 6 else n
            need(start, size)
            payloads[ref] = size
            if kind == 4:
                result = view[start:start + size]
            elif kind == 5:
                raw = data[start:start + size]
                if not raw.isascii():
                    _fail("property list ASCII string holds a byte above 0x7F")
                result = raw.decode("ascii")
            else:
                result = data[start:start + size].decode("utf-16-be", errors="replace")
        elif kind == 8:
            need(at + 1, low + 1)
            result = UID(int.from_bytes(data[at + 1:at + 2 + low], "big"))
        elif kind in (0xA, 0xD):
            n, start = length(at, low)
            active.add(ref)
            if kind == 0xA:
                children = refs(start, n)
                result = [value(r, depth + 1) for r in children]
            else:
                keys = refs(start, n)
                children = keys + refs(start + n * ref_size, n)
                result = {}
                for k, v in zip(keys, children[n:]):
                    key = value(k, depth + 1)
                    if not isinstance(key, str) or key in result:
                        _fail("property list dictionary key is not a string or repeats")
                    result[key] = value(v, depth + 1)
            active.discard(ref)
            sizes[ref] = 1 + sum(sizes.get(r, 1) for r in children)
            heights[ref] = 1 + max((heights.get(r, 0) for r in children), default=-1)
            payloads[ref] = sum(payloads.get(r, 0) for r in children)
            if sizes[ref] > len(data):
                _fail("property list expands to more values than it has bytes")
            if payloads[ref] > byte_budget:
                _fail("property list strings and data expand past 64 times its size plus 64 MiB")
        else:
            _fail("unsupported property list object")
        cache[ref] = result
        return result

    return value(top, 0)


def plist_dump(value, out=None):
    """The canonical dump of a property list value from interop/vectors/README.md. With `out` (anything with
    .update, such as a hashlib object), the dump is fed to it in pieces and nothing is returned."""
    buffer = bytearray()
    write = buffer.extend if out is None else out.update

    def put(v):
        if isinstance(v, UID):
            _fail("unsupported property list value")
        if isinstance(v, bool):
            write(b"T" if v else b"F")
        elif isinstance(v, int):
            write(b"i%d" % v)
        elif isinstance(v, Float32):
            write(b"f" + struct.pack(">f", v).hex().encode())
        elif isinstance(v, Date):
            write(b"t" + struct.pack(">d", v).hex().encode())
        elif isinstance(v, float):
            write(b"r" + struct.pack(">d", v).hex().encode())
        elif isinstance(v, str):
            b = v.encode("utf-8", "surrogatepass")
            write(b"s%d:" % len(b) + b)
        elif isinstance(v, DATA):
            write(b"d%d:" % len(v))
            write(v)
        elif isinstance(v, list):
            write(b"[")
            for item in v:
                put(item)
                write(b",")
            write(b"]")
        elif isinstance(v, dict):
            write(b"{")
            for key in sorted(v, key=lambda k: k.encode("utf-8", "surrogatepass")):
                put(key)
                write(b"=")
                put(v[key])
                write(b",")
            write(b"}")
        else:
            _fail("property list value has no canonical form")

    put(value)
    return bytes(buffer) if out is None else None


# MARK: CBOR (SPEC §8)

class Tagged:
    __slots__ = ("tag", "value")

    def __init__(self, tag, value):
        self.tag, self.value = tag, value


def _cbor_head(major, arg, out):
    m = major << 5
    if arg < 24:
        out.append(m | arg)
    elif arg <= 0xFF:
        out += bytes((m | 24, arg))
    elif arg <= 0xFFFF:
        out.append(m | 25)
        out += arg.to_bytes(2, "big")
    elif arg <= 0xFFFFFFFF:
        out.append(m | 26)
        out += arg.to_bytes(4, "big")
    elif arg <= 0xFFFFFFFFFFFFFFFF:
        out.append(m | 27)
        out += arg.to_bytes(8, "big")
    else:
        _fail("integer too large for CBOR")


def _cbor_float(d, out):
    if math.isnan(d):
        out += b"\xf9\x7e\x00"
        return
    try:
        half = struct.pack(">e", d)
        if struct.unpack(">e", half)[0] == d:
            out += b"\xf9" + half
            return
    except OverflowError:
        pass
    try:
        single = struct.pack(">f", d)
        if struct.unpack(">f", single)[0] == d:
            out += b"\xfa" + single
            return
    except OverflowError:
        pass
    out += b"\xfb" + struct.pack(">d", d)


def cbor_encode(value):
    """Encode like the reference encoder: shortest forms, map keys sorted by their encoded bytes."""
    out = bytearray()

    def put(v):
        if v is None:
            out.append(0xF6)
        elif isinstance(v, bool):
            out.append(0xF5 if v else 0xF4)
        elif isinstance(v, int):
            _cbor_head(0, v, out) if v >= 0 else _cbor_head(1, -1 - v, out)
        elif isinstance(v, float):
            _cbor_float(v, out)
        elif isinstance(v, DATA):
            _cbor_head(2, len(v), out)
            out.extend(v)
        elif isinstance(v, str):
            b = v.encode("utf-8")
            _cbor_head(3, len(b), out)
            out.extend(b)
        elif isinstance(v, list):
            _cbor_head(4, len(v), out)
            for item in v:
                put(item)
        elif isinstance(v, dict):
            pairs = sorted((cbor_encode(k), item) for k, item in v.items())
            _cbor_head(5, len(pairs), out)
            for key, item in pairs:
                out.extend(key)
                put(item)
        elif isinstance(v, Tagged) and v.tag == -1:
            _cbor_head(7, v.value, out)
        elif isinstance(v, Tagged):
            _cbor_head(6, v.tag, out)
            put(v.value)
        else:
            _fail("value has no CBOR form")

    put(value)
    return bytes(out)


class _CBORReader:
    def __init__(self, data, at=0):
        self.data, self.at = data, at

    def byte(self):
        if self.at >= len(self.data):
            _fail("truncated CBOR")
        self.at += 1
        return self.data[self.at - 1]

    def take(self, n):
        if n > len(self.data) - self.at:
            _fail("CBOR length exceeds data")
        self.at += n
        return self.data[self.at - n:self.at]

    def argument(self, info):
        if info < 24:
            return info
        if info in (24, 25, 26, 27):
            return int.from_bytes(self.take(1 << (info - 24)), "big")
        if info == 31:
            return None
        _fail("reserved CBOR additional information")

    def at_break(self):
        return self.at < len(self.data) and self.data[self.at] == 0xFF

    def item(self, depth=0):
        if depth > MAX_DEPTH:
            _fail("CBOR nesting too deep")
        head = self.byte()
        major, info = head >> 5, head & 31
        if major in (0, 1):
            n = self.argument(info)
            if n is None:
                _fail("indefinite CBOR integer")
            return n if major == 0 else -1 - n
        if major in (2, 3):
            n = self.argument(info)
            if n is not None:
                raw = bytes(self.take(n))
            else:
                parts = []
                while not self.at_break():
                    part = self.item(depth + 1)
                    if not isinstance(part, bytes if major == 2 else str):
                        _fail("bad indefinite CBOR string chunk")
                    parts.append(part if major == 2 else part.encode("utf-8"))
                self.byte()
                raw = b"".join(parts)
            if major == 2:
                return raw
            try:
                return raw.decode("utf-8")
            except UnicodeDecodeError:
                _fail("invalid UTF-8 in CBOR text")
        if major == 4:
            n = self.argument(info)
            items = []
            if n is not None:
                if n > len(self.data) - self.at:
                    _fail("CBOR length exceeds data")
                for _ in range(n):
                    items.append(self.item(depth + 1))
            else:
                while not self.at_break():
                    items.append(self.item(depth + 1))
                self.byte()
            return items
        if major == 5:
            n = self.argument(info)
            result, seen = {}, set()

            def pair():
                key = self.item(depth + 1)
                encoded = cbor_encode(key)
                if encoded in seen:
                    _fail("duplicate CBOR map key")
                seen.add(encoded)
                result[(encoded,) if isinstance(key, (list, dict)) else key] = self.item(depth + 1)

            if n is not None:
                if n > len(self.data) - self.at:
                    _fail("CBOR length exceeds data")
                for _ in range(n):
                    pair()
            else:
                while not self.at_break():
                    pair()
                self.byte()
            return result
        if major == 6:
            n = self.argument(info)
            if n is None:
                _fail("indefinite CBOR tag")
            return Tagged(n, self.item(depth + 1))
        if info == 20:
            return False
        if info == 21:
            return True
        if info in (22, 23):
            return None
        if info == 24:
            return Tagged(-1, self.take(1)[0])
        if info == 25:
            return struct.unpack(">e", self.take(2))[0]
        if info == 26:
            return struct.unpack(">f", self.take(4))[0]
        if info == 27:
            return struct.unpack(">d", self.take(8))[0]
        if info == 31:
            _fail("unexpected CBOR break")
        if info < 20:
            return Tagged(-1, info)
        _fail("reserved CBOR simple value")

    def items(self, info, body):
        n = self.argument(info)
        if n is not None:
            if n > len(self.data) - self.at:
                _fail("CBOR length exceeds data")
            for _ in range(n):
                body()
        else:
            while not self.at_break():
                body()
            self.byte()

    def skip(self, depth):
        if depth > MAX_DEPTH:
            _fail("CBOR nesting too deep")
        head = self.byte()
        major, info = head >> 5, head & 31
        if major == 4:
            self.items(info, lambda: self.skip(depth + 1))
        elif major == 5:
            seen = set()

            def pair():
                key = cbor_encode(self.item(depth + 1))
                if key in seen:
                    _fail("duplicate CBOR map key")
                seen.add(key)
                self.skip(depth + 1)

            self.items(info, pair)
        elif major == 6:
            if self.argument(info) is None:
                _fail("indefinite CBOR tag")
            self.skip(depth + 1)
        elif major == 2 and info != 31:
            self.take(self.argument(info))
        else:
            self.at -= 1
            self.item(depth)


def cbor_loads(data):
    reader = _CBORReader(bytes(data))
    value = reader.item()
    if reader.at != len(reader.data):
        _fail("trailing CBOR bytes")
    return value


def _cbor_int_key(value):
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value
    if isinstance(value, float) and value == math.floor(value) and abs(value) < 9.0e15:
        return int(value)
    return None


def _extensions(data, count):
    if not data:
        return {}
    reader = _CBORReader(data)
    head = reader.byte()
    if head >> 5 != 5:
        _fail("snapshot extensions are not a CBOR map")
    fields = {}

    def entry():
        key = _cbor_int_key(reader.item(1))
        if key is None or not 0 <= key < count or key in fields or reader.at >= len(data) or data[reader.at] >> 5 != 5:
            _fail("invalid snapshot extension index")
        start = reader.at
        reader.skip(1)
        fields[key] = bytes(data[start:reader.at])

    reader.items(head & 31, entry)
    if reader.at != len(data):
        _fail("trailing snapshot extension bytes")
    return fields


# MARK: Snapshots (SPEC §5-§9)

def _split(w):
    return (w & 4681, w & 9362, w & 18724, w)


@dataclass
class Stats:
    count: int
    selected_count: int
    min: Tuple[int, int, int, int]
    max: Tuple[int, int, int, int]
    selected_min: Tuple[int, int, int, int]
    selected_max: Tuple[int, int, int, int]
    extent_min: Tuple[int, int, int, int]
    extent_max: Tuple[int, int, int, int]
    extent_order: int
    extent_region: Optional[Tuple[Tuple[int, int, int], Tuple[int, int, int], bool]] = None
    position_sum: Optional[Tuple[int, int, int]] = None
    extent_count: Optional[int] = None
    selected_position_sum: Optional[Tuple[int, int, int]] = None

    def plist(self):
        """The snapshot entry's `st` dictionary as the reference converter generates it."""
        extent = {"o": self.extent_order}
        if self.extent_region:
            low, high, flat = self.extent_region
            extent["r"] = {"min": list(low), "max": list(high), **({"f": True} if flat else {})}
        result = {"count": self.count, "scount": self.selected_count, "min": list(self.min), "max": list(self.max),
                  "smin": list(self.selected_min), "smax": list(self.selected_max), "extent": extent}
        if self.extent_min != self.min:
            result["emin"] = list(self.extent_min)
        if self.extent_max != self.max:
            result["emax"] = list(self.extent_max)
        if self.position_sum is not None:
            result["psum"] = list(self.position_sum)
        if self.extent_count is not None:
            result["ecnt"] = self.extent_count
        if self.selected_position_sum is not None:
            result["spsum"] = list(self.selected_position_sum)
        return result


@dataclass
class Snapshot:
    """One chunk snapshot. `voxels` is None (absent), b"" (present, empty) or interleaved layer/colour pairs. In
    original and plist files `voxels`, `occupied` and `deselected` are views of the property list (see DATA), and
    data values in object metadata are views in every encoding."""
    session: int
    chunk: int
    type: int
    stats: Stats
    first: int = 0
    voxels: Optional[Union[bytes, memoryview]] = None
    occupied: Optional[Union[bytes, memoryview]] = None
    deselected: Optional[Union[bytes, memoryview]] = None
    extras: Optional[bytes] = None

    @property
    def has_masks(self):
        return self.occupied is not None or self.deselected is not None


class _Reader:
    def __init__(self, data, at=0):
        self.data, self.at = data, at

    def take(self, n, what="data"):
        if n < 0 or n > len(self.data) - self.at:
            _fail("truncated " + what)
        self.at += n
        return self.data[self.at - n:self.at]

    def u8(self):
        return self.take(1)[0]

    def u16(self):
        return struct.unpack("<H", self.take(2))[0]

    def u32(self):
        return struct.unpack("<I", self.take(4))[0]

    def signed(self):
        u = 0
        for shift in range(0, 64, 7):
            b = self.u8()
            if shift == 63 and b > 1:
                _fail("snapshot statistic overflow")
            u |= (b & 127) << shift
            if b < 128:
                value = (u >> 1) ^ -(u & 1)
                return value
        _fail("unterminated snapshot statistic")


def _read_stats(r):
    flags = r.u16()
    n = 4 + (flags & 1) + ((flags >> 1) & 1)
    if flags & 128 or flags >> (8 + n) or (flags & 64 and not flags & 4):
        _fail("snapshot statistics flags")
    count, selected, order = r.signed(), r.signed(), r.signed()

    def vector(ordinal):
        w = r.signed()
        if not flags & (1 << (8 + ordinal)):
            return _split(w)
        return (r.signed(), r.signed(), r.signed(), w)

    low, high, smin, smax = vector(0), vector(1), vector(2), vector(3)
    emin = vector(4) if flags & 1 else low
    emax = vector(n - 1) if flags & 2 else high
    stats = Stats(count, selected, low, high, smin, smax, emin, emax, order)
    if flags & 4:
        values = [r.signed() for _ in range(6)]
        stats.extent_region = (tuple(values[0::2]), tuple(values[1::2]), bool(flags & 64))
    if flags & 8:
        stats.position_sum = (r.signed(), r.signed(), r.signed())
    if flags & 16:
        stats.extent_count = r.signed()
    if flags & 32:
        stats.selected_position_sum = (r.signed(), r.signed(), r.signed())
    return stats


def _unpack_plane(data, at, end, count):
    if at >= end:
        _fail("packed plane")
    entries = data[at]
    if entries == 0:
        if end - at - 1 < count:
            _fail("packed plane")
        return data[at + 1:at + 1 + count], at + 1 + count
    if entries > 16 or end - at < 1 + entries:
        _fail("packed plane")
    table = data[at + 1:at + 1 + entries]
    bits = 0 if entries == 1 else 1 if entries == 2 else 2 if entries <= 4 else 4
    encoded = (count * bits + 7) // 8
    start = at + 1 + entries
    if end - start < encoded:
        _fail("packed plane")
    if bits == 0:
        return bytes(table[:1]) * count, start
    mask, step = (1 << bits) - 1, 8 // bits
    out = bytearray(count)
    for i in range(count):
        k = (data[start + i // step] >> ((i % step) * bits)) & mask
        if k >= entries:
            _fail("packed plane index")
        out[i] = table[k]
    return bytes(out), start + encoded


def _expand(packed, mode, count, occupied):
    if mode == 4:
        return bytes(packed)
    if mode == 5:
        out = bytearray()
        i = 0
        while i < len(packed):
            token = shift = 0
            while True:
                if i == len(packed) or shift > 14:
                    _fail("invalid voxel pair runs")
                b = packed[i]
                i += 1
                token |= (b & 127) << shift
                if b < 128:
                    break
                shift += 7
            run = 1 + (token >> 1)
            if run > count - len(out) // 2:
                _fail("invalid voxel pair runs")
            if token & 1:
                if len(packed) - i < 2:
                    _fail("invalid voxel pair runs")
                out += bytes(packed[i:i + 2]) * run
                i += 2
            else:
                out += bytes(2 * run)
        if len(out) != 2 * count:
            _fail("invalid voxel pair runs")
        return bytes(out)
    sparse = occupied != count
    bitmap = (count + 7) // 8 if sparse else 0
    if not bitmap + 2 <= len(packed) <= bitmap + 2 * occupied + 2:
        _fail("packed snapshot length")
    layers, at = _unpack_plane(packed, bitmap, len(packed), occupied)
    colours, at = _unpack_plane(packed, at, len(packed), occupied)
    if at != len(packed):
        _fail("packed planes do not fill their slice")
    out = bytearray(2 * count)
    if not sparse:
        out[0::2], out[1::2] = layers, colours
        return bytes(out)
    k = 0
    for byte in range(bitmap):
        bits = packed[byte]
        while bits:
            low = bits & -bits
            index = 8 * byte + low.bit_length() - 1
            if k >= occupied or index >= count:
                _fail("snapshot occupancy bitmap")
            out[2 * index], out[2 * index + 1] = layers[k], colours[k]
            k += 1
            bits ^= low
    if k != occupied:
        _fail("snapshot occupancy bitmap")
    return bytes(out)


def _read_mask(r, mode, previous):
    if mode == 0:
        return None
    if mode == 1:
        return b""
    if mode == 2:
        if not previous:
            _fail("invalid repeated mask")
        return previous
    n = r.u8()
    if n == 255:
        return bytes(r.take(256, "layer mask"))
    if n >= 128:
        _fail("layer mask length")
    mask = bytearray(256)
    last = -1
    for _ in range(n):
        index, value = r.u8(), r.u8()
        if index <= last or value == 0:
            _fail("sparse layer mask")
        mask[index] = value
        last = index
    return bytes(mask)


def _masks(records, count):
    found = [r for r in records if r[0] in ("MASK", "SMSK")]
    if len(found) > 1:
        _fail("duplicate layer mask record")
    if not found:
        return {}
    kind, run = found[0]
    if run.size > 1024 * (count + 1):
        _fail("layer mask record larger than its snapshots need")
    payload = run.bytes()
    masks = {}
    if kind == "SMSK":
        table = cbor_loads(payload)
        if not isinstance(table, dict):
            _fail("SMSK table")
        for key, pair in table.items():
            if isinstance(key, bool) or not isinstance(key, int) or not 0 <= key < count:
                _fail("SMSK snapshot index")
            if not isinstance(pair, list) or len(pair) != 2 or not all(v is None or isinstance(v, bytes) for v in pair) \
                    or pair == [None, None] or any(v is not None and len(v) not in (0, 256) for v in pair):
                _fail("snapshot layer masks")
            masks[key] = (pair[0], pair[1])
        return masks
    r = _Reader(payload)
    previous = (None, None)
    for i in range(count):
        flags = r.u8()
        if flags >= 16:
            _fail("layer mask flags")
        occupied = _read_mask(r, flags & 3, previous[0])
        deselected = _read_mask(r, flags >> 2, previous[1])
        previous = (occupied, deselected)
        if occupied is not None or deselected is not None:
            masks[i] = previous
    if r.at != len(payload):
        _fail("trailing layer mask bytes")
    return masks


class _Run:
    """An SDAT or mask payload, decompressed when it is first needed."""
    __slots__ = ("stored", "size", "codec", "data")

    def __init__(self, stored, size, codec):
        self.stored, self.size, self.codec, self.data = stored, size, codec, None

    def bytes(self):
        if self.data is None:
            self.data = _decompress(self.stored, self.size, self.codec)
        return self.data


def _snapshots(records):
    """Decode SIDX, SDAT and mask records (already decompressed) into snapshots."""
    indices = [p for t, p in records if t == "SIDX"]
    runs = [p for t, p in records if t == "SDAT"]
    if not indices and not runs and not any(t in ("MASK", "SMSK") for t, _ in records):
        return []
    if len(indices) != 1 or len(indices[0]) < 4:
        _fail("snapshot index")
    index = indices[0]
    count, = struct.unpack_from("<I", index)
    if count > (len(index) - 4) // 26:
        _fail("snapshot descriptor count")
    r = _Reader(index, 4 + 26 * count)
    stats = [_read_stats(r) for _ in range(count)]
    extras = _extensions(memoryview(index)[r.at:], count)
    masks = _masks(records, count)
    starts = []
    total = 0
    for run in runs:
        starts.append(total)
        total += run.size
    blobs = {}
    expanded = {}
    following = 0
    result = []
    d = _Reader(index, 4)
    for ordinal in range(count):
        session = struct.unpack("<i", d.take(4))[0]
        chunk, kind, mode, first, n, occupied, offset, length, crc = struct.unpack("<HBBHHHIII", d.take(22))
        empty = mode in (0, 3)
        if chunk >= 4096 or mode > 5 or occupied > n or first + n > VOXELS_PER_CHUNK or (
                (n != 0 or (mode != 3 and first != 0) or offset or length or crc) if empty else n == 0):
            _fail("snapshot descriptor")
        voxels = None if mode == 0 else b""
        if not empty:
            if (mode != 2) != (occupied == n) or length == 0 or (mode == 4 and length != 2 * n):
                _fail("snapshot occupancy count")
            if offset in blobs:
                if blobs[offset] != (n, occupied, length, crc, mode):
                    _fail("inconsistent snapshot reference")
            else:
                if offset != following:
                    _fail("overlapping or missing snapshot payload")
                k = bisect_right(starts, offset) - 1
                run = runs[k] if k >= 0 else None
                if run is None or offset + length > starts[k] + run.size:
                    _fail("snapshot slice outside one SDAT record")
                following += length
                blobs[offset] = (n, occupied, length, crc, mode)
                data, at = run.bytes(), offset - starts[k]
                value = _expand(memoryview(data)[at:at + length] if mode == 4 else data[at:at + length], mode, n, occupied)
                if at + length == run.size:
                    run.data = None
                if crc32c(value) != crc:
                    _fail("chunk %d CRC-32C mismatch" % chunk)
                expanded[offset] = value
            voxels = expanded[offset]
        occ, desel = masks.get(ordinal, (None, None))
        result.append(Snapshot(session, chunk, kind, stats[ordinal], first, voxels, occ, desel, extras.get(ordinal)))
    if following != total:
        _fail("unreferenced snapshot payload")
    return result


# MARK: Object file framing (SPEC §3, §4, §10)

_TYPES = ("NONE", "META", "SIDX", "SDAT", "SMSK", "MASK")


def _length_varint(r):
    n = 0
    for shift in range(0, 35, 7):
        b = r.u8()
        n |= (b & 127) << shift
        if b < 128:
            if n > LIMIT:
                _fail("oversized compact record")
            return n
    _fail("invalid compact length")


def _over(what, limit):
    _fail("%s past %d MiB; pass a larger max_decoded (--max-decoded-mib) to read it" % (what, limit >> 20))


class _Budget:
    """Bytes inflated from a scene's object data files, which share `limit` (1 GiB by default) between them."""

    def __init__(self, limit=LIMIT, file_limit=LIMIT):
        self.used, self.limit, self.file_limit = 0, limit, file_limit

    def take(self, n):
        self.used += n
        if self.used > self.limit:
            _over("scene data inflates", self.limit)

    def inflate(self, src, limit=LIMIT):
        """lzfse_decode within `limit` and what the scene has left. A stream that needs more than the scene has left
        spends the budget, so the scene is refused."""
        left = self.limit - self.used
        try:
            return lzfse_decode(src, min(limit, left))
        except _OverLimit:
            if left < limit:
                self.take(left + 1)
            raise


class _Gate:
    """Checks every record before it is inflated: at most one META, SIDX and mask record, SDAT runs of 1 byte to
    1 MiB, and at most 1 GiB inflated across the file, which also counts against the scene's budget."""

    def __init__(self, budget=None, history=False):
        self.seen, self.total, self.budget, self.history = set(), 0, budget or _Budget(), history

    def check(self, name, raw, inflated):
        group = "MASK" if name == "SMSK" else name
        if group == "SDAT":
            if not 0 < raw <= 1 << 20:
                _fail("snapshot run length")
        elif group in self.seen:
            _fail("duplicate %s record" % name)
        self.seen.add(group)
        if inflated:
            self.total += raw
            if self.total > self.budget.file_limit:
                if self.history:
                    _over("history inflates", self.budget.file_limit)
                _fail("records inflate past 1 GiB")
            self.budget.take(raw)


def _compact_records(data, expected, budget=None):
    kind = {0x80: "OBJC", 0xC0: "OSNP"}.get(data[4] & 0xC0)
    if kind != expected:
        _fail("expected container kind %s, found %s" % (expected, kind))
    known = {"SIDX", "SDAT", "MASK", "SMSK"} | ({"META"} if kind == "OBJC" else set())
    r = _Reader(data, 4)
    records = []
    count = 0
    gate = _Gate(budget, expected == "OSNP")
    while True:
        start = r.at
        tag = r.u8()
        code = tag & 7
        if tag & 0xC0 != data[4] & 0xC0 or code >= len(_TYPES):
            _fail("unsupported compact record tag %d" % tag)
        more = bool(tag & 0x20)
        codec = (tag >> 3) & 3
        if codec == 3:
            _fail("unsupported compact codec")
        stored = _length_varint(r) if more else None
        implicit = code == 1 and not more
        raw = _length_varint(r) if codec and not implicit else None
        size = stored if stored is not None else len(data) - r.at - 4
        header_end = r.at
        payload = r.take(size, "compact payload")
        checksum = r.u32()
        if crc32c(data[start:header_end], crc32c(payload)) != checksum:
            _fail("record %s CRC-32C mismatch" % _TYPES[code])
        name = _TYPES[code]
        if code == 0:
            if count or more or codec or size or kind != "OSNP":
                _fail("malformed empty file")
        else:
            if name not in known:
                _fail("unknown critical record %s" % name)
            if codec and raw is None and codec != 2:
                _fail("compact compression length")
            if raw is not None or codec == 0:
                gate.check(name, size if raw is None else raw, raw is not None)
            if name in ("SDAT", "MASK", "SMSK"):
                records.append((name, _Run(bytes(payload), size if raw is None else raw, codec)))
            elif raw is not None:
                records.append((name, _decompress(payload, raw, codec)))
            elif codec == 0:
                records.append((name, bytes(payload)))
            else:
                inflated, end = gate.budget.inflate(payload, gate.budget.file_limit - gate.total)
                if end != len(payload):
                    _fail("metadata stream length")
                gate.check(name, len(inflated), True)
                records.append((name, inflated))
            count += 1
        if not more:
            return records


def _vxc_records(data, expected, budget=None):
    if len(data) < 32:
        _fail("truncated container header")
    major, _, kind, _, _, count, checksum = struct.unpack_from("<HH4sIQII", data, 4)
    if major > 2:
        _fail("made with a newer Voxel Max (format major version %d)" % major)
    if crc32c(data[:28]) != checksum:
        _fail("container header CRC-32C mismatch")
    kind = kind.decode("latin-1")
    if kind != expected:
        _fail("expected container kind %s, found %s" % (expected, kind))
    known = {"SIDX", "SDAT", "MASK", "SMSK"} | ({"META"} if kind == "OBJC" else set())
    r = _Reader(data, 32)
    if count > (len(data) - 32) // 32:
        _fail("record count exceeds data")
    records = []
    gate = _Gate(budget, expected == "OSNP")
    for _ in range(count):
        name, flags, stored, raw, crc, _ = struct.unpack("<4sIQQII", r.take(32, "record header"))
        name = name.decode("latin-1")
        if stored > len(data) - r.at or raw >= 1 << 40:
            _fail("truncated record %s payload" % name)
        payload = r.take(stored)
        r.take(min((8 - stored % 8) % 8, len(data) - r.at))
        if name not in known and flags & 1:
            _fail("unknown critical record %s" % name)
        if crc32c(payload) != crc:
            _fail("record %s CRC-32C mismatch" % name)
        codec = (flags >> 8) & 0xFF
        if codec > 3:
            _fail("unsupported codec id %d" % codec)
        if not flags & 2 and raw != stored:
            _fail("record %s raw length differs from stored length" % name)
        if name not in known:
            continue
        gate.check(name, raw, bool(flags & 2))
        if name in ("SDAT", "MASK", "SMSK"):
            value = _Run(bytes(payload), raw, codec if flags & 2 else 0)
        elif flags & 2:
            value = _decompress(payload, raw, codec)
        else:
            value = bytes(payload)
        records.append((name, value))
    return records


def _object_records(data, expected, budget=None):
    if len(data) >= 5 and data[4] & 0xC0 in (0x80, 0xC0):
        return "compact", _compact_records(data, expected, budget)
    return "vxc", _vxc_records(data, expected, budget)


# MARK: Original encoding (SPEC §9)

def _nsnumber(v):
    """A value Swift reads as NSNumber: integers, reals and Booleans, but not dates (Date subclasses float here)."""
    return isinstance(v, (int, float)) and not isinstance(v, Date)


def _int_value(v, default):
    """NSNumber.intValue: integers wrap to 64 bits, Booleans are 0 or 1, and reals truncate toward zero and clamp to
    the 64-bit range (infinities included), with NaN as 0."""
    if isinstance(v, bool):
        return int(v)
    if isinstance(v, int):
        return ((v + (1 << 63)) % (1 << 64)) - (1 << 63)
    if _nsnumber(v):
        if v != v:
            return 0
        if math.isinf(v):
            return (1 << 63) - 1 if v > 0 else -(1 << 63)
        return max(-(1 << 63), min((1 << 63) - 1, int(v)))
    return default


def _exact_int(v):
    if isinstance(v, bool):
        return int(v)
    if isinstance(v, int) and -(1 << 63) <= v < 1 << 63:
        return v
    if _nsnumber(v) and math.isfinite(v) and v == int(v) and -(2 ** 63) <= v < 2 ** 63:
        return int(v)
    _fail("snapshot statistic integer")


def _exact_vector(v, n):
    if not isinstance(v, list) or len(v) != n or not all(_nsnumber(x) for x in v):
        _fail("snapshot statistic vector")
    return tuple(_exact_int(x) for x in v)


def _v1_stats(st):
    count, selected = _exact_int(st.get("count")), _exact_int(st.get("scount"))
    low, high = _exact_vector(st.get("min"), 4), _exact_vector(st.get("max"), 4)
    smin, smax = _exact_vector(st.get("smin"), 4), _exact_vector(st.get("smax"), 4)
    emin = _exact_vector(st["emin"], 4) if "emin" in st else low
    emax = _exact_vector(st["emax"], 4) if "emax" in st else high
    extent = st.get("extent")
    if not isinstance(extent, dict):
        _fail("snapshot extent")
    stats = Stats(count, selected, low, high, smin, smax, emin, emax, _exact_int(extent.get("o")))
    if "r" in extent:
        region = extent["r"]
        if not isinstance(region, dict) or ("f" in region and not isinstance(region["f"], bool)):
            _fail("snapshot region")
        stats.extent_region = (_exact_vector(region.get("min"), 3), _exact_vector(region.get("max"), 3),
                               region.get("f", False))
    if "psum" in st:
        stats.position_sum = _exact_vector(st["psum"], 3)
    if "ecnt" in st:
        stats.extent_count = _exact_int(st["ecnt"])
    if "spsum" in st:
        stats.selected_position_sum = _exact_vector(st["spsum"], 3)
    return stats


def _from_plist(v):
    """CBOR.from(plist:) in the reference converter: an integer goes through int64Value, so 2^64 - 1 becomes -1."""
    if isinstance(v, Date):
        return Tagged(1, float(v) + 978307200.0)
    if isinstance(v, int) and not isinstance(v, bool):
        return ((v + (1 << 63)) % (1 << 64)) - (1 << 63)
    if isinstance(v, (bool, float, str) + DATA) or v is None:
        return v
    if isinstance(v, list):
        return [_from_plist(x) for x in v]
    if isinstance(v, dict):
        return {k: _from_plist(x) for k, x in v.items()}
    _fail("property list value has no CBOR form")


def _same(a, b):
    return cbor_encode(a) == cbor_encode(b)


_SAME = object()


def _changes(base, value):
    """SnapshotFileFields.changes: _SAME when nothing changed, so a change to null stays a change."""
    if _same(base, value):
        return _SAME
    if not isinstance(base, dict) or not isinstance(value, dict):
        return value
    fields = {}
    for key, v in value.items():
        if key in base:
            change = _changes(base[key], v)
            if change is not _SAME:
                fields[key] = change
        else:
            fields[key] = v
    for key in base:
        if key not in value:
            fields[key] = None
    return fields


def _generated(s):
    storage = {"id": {"s": s.session, "c": s.chunk, "t": s.type}, "st": s.stats.plist()}
    if s.voxels is not None:
        storage["ds"] = s.voxels
    if s.occupied is not None:
        storage["lc"] = s.occupied
    if s.deselected is not None:
        storage["dlc"] = s.deselected
    return {"s": storage}


def _v1_snapshot(entry):
    if not isinstance(entry, dict) or not isinstance(entry.get("s"), dict):
        _fail("history snapshot")
    s = entry["s"]
    ident, st = s.get("id"), s.get("st")
    if not isinstance(ident, dict) or not isinstance(st, dict):
        _fail("snapshot entry")
    chunk, session, kind = _int_value(ident.get("c"), -1), _int_value(ident.get("s"), 0), _int_value(ident.get("t"), 0)
    if not 0 <= chunk < 4096:
        _fail("snapshot chunk")
    masks = []
    for key in ("lc", "dlc"):
        mask = s.get(key)
        if key in s and not isinstance(mask, DATA):
            _fail("snapshot %s is not data" % key)
        if mask is not None and len(mask) not in (0, 256):
            _fail("snapshot layer mask length")
        masks.append(mask)
    stats = _v1_stats(st)
    count, selected = _int_value(st.get("count"), 0), _int_value(st.get("scount"), 0)

    def w(key):
        a = st.get(key)
        if isinstance(a, list) and len(a) == 4 and all(_nsnumber(x) for x in a):
            return _int_value(a[3], 0)
        return None

    first, voxels = 0, None
    if count < 0 or selected < 0:
        _fail("invalid file snapshot")
    if count > 0:
        upper = VOXELS_PER_CHUNK - 1
        lo, hi = w("min"), w("max")
        if lo is None or hi is None or lo < 0 or hi < lo or hi > upper:
            _fail("invalid file snapshot")
        elo, ehi = w("emin"), w("emax")
        elo, ehi = lo if elo is None else elo, hi if ehi is None else ehi
        if ehi >= elo and (elo < 0 or ehi > upper):
            _fail("invalid file snapshot")
        slo, shi = 0, -1
        if selected > 0:
            slo, shi = w("smin"), w("smax")
            if slo is None or shi is None or slo < 0 or shi < slo or shi > upper:
                _fail("invalid file snapshot")
        selection = kind == 5
        expected = (shi - slo + 1 if selected > 0 else 0) if selection else hi - lo + 1
        ds = s.get("ds") if isinstance(s.get("ds"), DATA) else b""
        if len(ds) % 2 or len(ds) // 2 != expected:
            _fail("invalid file snapshot")
        if expected > 0:
            first, voxels = (slo if selection else lo), ds
    snapshot = Snapshot(session, chunk, kind, stats, first, voxels, masks[0], masks[1])
    change = _changes(_from_plist(_generated(snapshot)), _from_plist(entry))
    snapshot.extras = None if change is _SAME else cbor_encode(change)
    return snapshot


def _inflate_v1(data, budget=None):
    if data.startswith(PLIST):
        return bytes(data)
    budget = budget or _Budget()
    plist, _ = budget.inflate(data)
    if not plist.startswith(PLIST):
        _fail("expected binary plist")
    budget.take(len(plist))
    return plist


def _has_uid(v):
    if isinstance(v, UID) or v is None:
        return True
    if isinstance(v, list):
        return any(_has_uid(x) for x in v)
    if isinstance(v, dict):
        return any(_has_uid(x) for x in v.values())
    return False


# MARK: Public object API

@dataclass
class ObjectContents:
    """Decoded object contents or a saved selection (contents{N}.vmaxb, contents{N}.selection.vmaxb).
    `metadata_bytes` can be the decompressed property list as a bytearray that the data values in `metadata` and
    `snapshots` view. vmax never changes it; copy it with bytes() before changing it, or the views change too."""
    encoding: str
    metadata: Dict[str, Any]
    metadata_bytes: bytes
    snapshots: List[Snapshot]

    @property
    def version(self):
        return _int_value(self.metadata.get("v"), 0)

    def voxels(self):
        """Voxels as (x, y, z, layer byte, colour byte) in object voxel coordinates, made one at a time from the packed
        snapshot data. Colour byte c is palette index c - 1."""
        if self.version < 4:
            yield from _legacy_voxels(self.metadata)
            return
        xs, ys, zs, _ = _morton_tables()
        for s in _latest_voxels(self.snapshots):
            yield from _snapshot_voxels(s, xs, ys, zs)


def _snapshot_voxels(s, xs, ys, zs):
    """One snapshot's voxels as (x, y, z, layer byte, colour byte), from its packed bytes and the Morton tables."""
    data, first = s.voxels, s.first
    x0, y0, z0 = 32 * xs[s.chunk], 32 * ys[s.chunk], 32 * zs[s.chunk]
    for m, colour in enumerate(memoryview(data)[1::2], first):
        if colour:
            yield x0 + xs[m], y0 + ys[m], z0 + zs[m], data[2 * (m - first)], colour


def _latest_voxels(snapshots):
    """The last snapshot of each chunk, in order of each chunk's first snapshot, when it holds voxels."""
    latest = {}
    for s in snapshots:
        latest[s.chunk] = s
    return [s for s in latest.values() if s.voxels]


@lru_cache(maxsize=None)
def _morton_tables():
    """x, y and z of each chunk-local Morton index (bytes), and the Morton index of each position in x-y-z order."""
    spread = [sum(((v >> b) & 1) << (3 * b) for b in range(5)) for v in range(32)]
    xs, ys, zs, order = bytearray(32768), bytearray(32768), bytearray(32768), []
    for x in range(32):
        for y in range(32):
            for z in range(32):
                m = spread[x] | spread[y] << 1 | spread[z] << 2
                xs[m], ys[m], zs[m] = x, y, z
                order.append(m)
    return bytes(xs), bytes(ys), bytes(zs), order


@lru_cache(maxsize=None)
def _row_text():
    """The text pieces of a geometry line: "y z " for each y << 9 | z, "layer colour\n" for each layer | colour << 8,
    and a getter that puts a chunk's Morton-ordered values into x-y-z order."""
    numbers = ["%d " % n for n in range(512)]
    return [y + z for y in numbers for z in numbers], ["%d %d\n" % (v & 255, v >> 8) for v in range(65536)], \
        itemgetter(*_morton_tables()[3])


@dataclass
class History:
    """Decoded active snapshot history (history{N}.vmaxhvsb)."""
    encoding: str
    snapshots: List[Snapshot]


def _legacy_voxels(root):
    version = _int_value(root.get("v"), 0)
    chunks, arrays = root.get("chunks"), root.get("voxels")
    if not isinstance(chunks, DATA) or not isinstance(arrays, list) or not all(isinstance(a, DATA) for a in arrays) \
            or len(chunks) != 16 * len(arrays):
        _fail("legacy voxel arrays")
    cells = []
    for i, data in enumerate(arrays):
        x0, y0, z0, w = struct.unpack_from("<4i", chunks, 16 * i)
        stride = 2 if version >= 1 and w == 1 else 1
        if len(data) % stride or len(data) // stride > VOXELS_PER_CHUNK:
            _fail("legacy chunk size")
        xs, ys, zs, _ = _morton_tables()
        for local in range(len(data) // stride):
            colour = data[local * stride + stride - 1]
            if colour:
                cells.append((x0 + xs[local], y0 + ys[local], z0 + zs[local], data[2 * local] if stride == 2 else 0,
                              colour))
    return cells


def read_contents(data, budget=None):
    """Decode an object contents or saved selection file in any encoding."""
    data = bytes(data)
    if data.startswith(MAGIC):
        encoding, records = _object_records(data, "OBJC", budget)
        metadata = [p for t, p in records if t == "META"]
        if len(metadata) != 1 or not metadata[0].startswith(PLIST):
            _fail("object metadata")
        root = plist_loads(metadata[0])
        if not isinstance(root, dict):
            _fail("object metadata")
        return ObjectContents(encoding, root, metadata[0], _snapshots(records))
    return _v1_contents("plist" if data.startswith(PLIST) else "original", _inflate_v1(data, budget))


def _v1_contents(encoding, plist):
    root = plist_loads(plist)
    if not isinstance(root, dict):
        _fail("object contents")
    if _int_value(root.get("v"), 0) < 4:
        if not isinstance(root.get("chunks"), DATA) or not isinstance(root.get("voxels"), list) \
                or not all(isinstance(a, DATA) for a in root["voxels"]):
            _fail("legacy voxel arrays")
        return ObjectContents(encoding, root, plist, [])
    entries = root.get("snapshots")
    if not isinstance(entries, list) or not all(isinstance(e, dict) for e in entries):
        _fail("object snapshots")
    if not entries:
        return ObjectContents(encoding, root, plist, [])
    if _has_uid(root):
        _fail("unsupported property list value")
    snapshots = [_v1_snapshot(e) for e in entries]
    return ObjectContents(encoding, _reencoded(dict(root, snapshots=[])), b"", snapshots)


def _reencoded(root):
    """The root as Swift's PropertyListEncoder writes it again. The encoder writes equal values once, so walking each
    dictionary's keys in sorted order, keys before values: a real equal to an earlier real of the same size, or a date
    equal to an earlier date, takes the earlier value (a later -0.0 becomes 0.0). Strings are compared exactly."""
    first, done = {}, {}

    def visit(v):
        if isinstance(v, (dict, list)):
            if id(v) not in done:
                if isinstance(v, list):
                    result = [visit(x) for x in v]
                else:
                    keys = sorted(v)
                    result = {k: x for k, x in zip(keys, [visit(v[k]) for k in keys])}
                done[id(v)] = (result, v)
            return done[id(v)][0]
        if isinstance(v, float) and v == v:
            return first.setdefault((type(v), v + 0.0), v)
        return v

    return visit(root)


def read_history(data, max_decoded=LIMIT):
    """Decode an active snapshot history file in any encoding.

    The file may inflate to `max_decoded` bytes, 1 GiB by default. The app can write active histories past 1 GiB: a
    batch holds up to 100 sessions, and each saves the chunks it touched. Raise it to read them."""
    data = bytes(data)
    budget = _Budget(max_decoded, max_decoded)
    if data.startswith(MAGIC):
        encoding, records = _object_records(data, "OSNP", budget)
        return History(encoding, _snapshots(records))
    encoding = "plist" if data.startswith(PLIST) else "original"
    try:
        plist = _inflate_v1(data, budget)
    except _OverLimit:
        _over("history inflates", max_decoded)
    entries = plist_loads(plist)
    if not isinstance(entries, list) or not all(isinstance(e, dict) for e in entries):
        _fail("snapshot list")
    return History(encoding, [_v1_snapshot(e) for e in entries])


# MARK: Summaries (interop/vectors/README.md)

def _sha(data):
    return sha256(data).hexdigest()


def _vec(v):
    return ",".join(str(x) for x in v)


def _snapshot_lines(snapshots):
    lines = ["snapshots %d" % len(snapshots)]
    for i, s in enumerate(snapshots):
        lines.append("snapshot %d session %d chunk %d type %d" % (i, s.session, s.chunk, s.type))
        if s.voxels is None:
            lines.append("voxels absent")
        elif not s.voxels:
            lines.append("voxels empty first %d" % s.first)
        else:
            lines.append("voxels first %d count %d %s" % (s.first, len(s.voxels) // 2, _sha(s.voxels)))
        t = s.stats
        region = "none" if t.extent_region is None else "%s %s %d" % (
            _vec(t.extent_region[0]), _vec(t.extent_region[1]), t.extent_region[2])
        opt = lambda v: "none" if v is None else _vec(v)
        lines.append("stats count %d scount %d order %d min %s max %s smin %s smax %s emin %s emax %s region %s "
                     "psum %s ecnt %s spsum %s" % (
                         t.count, t.selected_count, t.extent_order, _vec(t.min), _vec(t.max), _vec(t.selected_min),
                         _vec(t.selected_max), _vec(t.extent_min), _vec(t.extent_max), region, opt(t.position_sum),
                         "none" if t.extent_count is None else t.extent_count, opt(t.selected_position_sum)))
        mask = lambda m: "absent" if m is None else "empty" if not m else _sha(m)
        lines.append("masks occupied %s deselected %s" % (mask(s.occupied), mask(s.deselected)) if s.has_masks
                     else "masks absent")
        lines.append("extras " + (s.extras.hex() if s.extras is not None else "none"))
    return lines


def _geometry(contents):
    """The voxel count and the SHA-256 of an "x y z layer colour" line per voxel, sorted. Chunks are reordered into
    x-y-z order a slab of constant chunk x at a time, and each row of constant x and y becomes text in one join."""
    if contents.version < 4:
        cells = sorted(contents.voxels())
        return "%d %s" % (len(cells), _sha("".join("%d %d %d %d %d\n" % c for c in cells).encode()))
    xs, ys, zs, _ = _morton_tables()
    yz_text, pair_text, reorder = _row_text()
    empty = bytes(32)
    slabs = {}
    for s in _latest_voxels(contents.snapshots):
        slabs.setdefault(xs[s.chunk], []).append(s)
    digest, count = sha256(), 0
    for cx in sorted(slabs):
        columns = {}
        for s in slabs[cx]:
            words = bytearray(65536)
            words[2 * s.first:2 * s.first + len(s.voxels)] = s.voxels
            columns.setdefault(ys[s.chunk], {})[zs[s.chunk]] = array("H", reorder(memoryview(words).cast("H")))
        layout = []
        for cy in sorted(columns):
            stack = [w for _, w in sorted(columns[cy].items())]
            occupied = 0
            for w in stack:
                colours = w.tobytes()[1::2]
                occupied |= int.from_bytes(bytes(colours[r:r + 32] != empty for r in range(0, 32768, 32)), "big")
            z_values = [32 * cz + z for cz in sorted(columns[cy]) for z in range(32)]
            keys = [[(32 * cy + y) << 9 | z for z in z_values] for y in range(32)]
            layout.append((stack, occupied.to_bytes(1024, "big"), keys))
        for x in range(32):
            values, keys = array("H"), []
            for stack, occupied, column_keys in layout:
                for y in compress(range(32), occupied[x << 5:(x << 5) + 32]):
                    at = x << 10 | y << 5
                    for w in stack:
                        values.extend(w[at:at + 32])
                    keys.append(column_keys[y])
            picked = values.tobytes()[1::2]
            n = len(picked) - picked.count(0)
            if n:
                count += n
                head = "%d " % (32 * cx + x)
                digest.update((head + head.join(map(str.__add__,
                                                    map(yz_text.__getitem__, compress(chain.from_iterable(keys), picked)),
                                                    map(pair_text.__getitem__, compress(values, picked))))).encode())
    return "%d %s" % (count, digest.hexdigest())


def contents_summary(contents):
    digest = sha256()
    plist_dump(contents.metadata, digest)
    lines = ["kind contents", "metadata " + digest.hexdigest()]
    lines += _snapshot_lines(contents.snapshots)
    lines.append("geometry " + _geometry(contents))
    return "\n".join(lines) + "\n"


def history_summary(history):
    return "\n".join(["kind history"] + _snapshot_lines(history.snapshots)) + "\n"


# MARK: Palettes (docs/palette.md)

_MIX_TYPES = {"n", "r", "v", "w", "p", "ng", "rg", "vg", "wg", "pg", "nd", "rd", "vd", "wd", "pd",
              "ndg", "rdg", "vdg", "wdg", "pdg", "u", "dg", "dr"}


def png_strip(data):
    """Pixels of a 1-pixel-high palette strip PNG as RGBA bytes, or None if the image is not a usable strip."""
    if not data or not data.startswith(b"\x89PNG\r\n\x1a\n"):
        return None
    at, header, idat = 8, None, bytearray()
    while at + 8 <= len(data):
        size, tag = struct.unpack_from(">I4s", data, at)
        if at + 12 + size > len(data):
            return None
        body = data[at + 8:at + 8 + size]
        if tag == b"IHDR" and len(body) == 13:
            header = struct.unpack(">IIBBBBB", body)
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            break
        at += 12 + size
    if header is None:
        return None
    width, height, depth, colour, compression, filtering, interlace = header
    if height != 1 or not 1 <= width <= 256 or depth != 8 or colour not in (2, 6) or compression or filtering or interlace:
        return None
    channels = 4 if colour == 6 else 3
    try:
        row = zlib.decompressobj().decompress(bytes(idat), 1 + width * channels + 1)
    except zlib.error:
        return None
    if len(row) < 1 + width * channels:
        return None
    kind, line = row[0], bytearray(row[1:1 + width * channels])
    if kind > 4:
        return None
    for i in range(len(line)):
        left = line[i - channels] if i >= channels else 0
        if kind in (1, 4):
            line[i] = (line[i] + left) & 255
        elif kind == 3:
            line[i] = (line[i] + left // 2) & 255
    if channels == 4:
        return bytes(line)
    return b"".join(bytes(line[i:i + 3]) + b"\xff" for i in range(0, len(line), 3))


@dataclass
class Material:
    layer: str
    self_illumination: float
    metalness: float
    roughness: float
    shadows: bool = True
    medium: Optional[Tuple[float, float, float]] = None
    name: Optional[str] = None


@dataclass
class Palette:
    """`source` is settings, settings+png, png, picture or default. `colors` holds (r, g, b, a) per palette index."""
    source: str
    colors: List[Tuple[int, int, int, int]]
    materials: List[Material]
    settings: Optional[Dict[str, Any]] = None


def _number(v):
    return _nsnumber(v) and not isinstance(v, bool)


def _settings_ok(s):
    return (isinstance(s, dict) and isinstance(s.get("indices"), list) and _is_int(s.get("current"))
            and isinstance(s.get("name"), str) and _is_int(s.get("type")) and _number(s.get("transparency"))
            and ("cmt" not in s or s["cmt"] in _MIX_TYPES))


def _is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def _materials(settings):
    result = []
    entries = settings.get("materials")
    for entry in entries if isinstance(entries, list) else []:
        if not isinstance(entry, dict):
            continue
        medium = entry.get("md")
        result.append(Material(entry.get("mi"), entry.get("sic"), entry.get("mc"), entry.get("rc"), entry.get("sh", True),
                               (medium.get("t"), medium.get("i"), medium.get("a")) if isinstance(medium, dict) else None,
                               entry.get("nm")))
    return result


def read_palette(settings_bytes, png_bytes):
    settings = None
    if settings_bytes is not None:
        try:
            parsed = plist_loads(settings_bytes)
            settings = parsed if _settings_ok(parsed) else None
        except FormatError:
            settings = None
    strip = png_strip(png_bytes) if png_bytes is not None else None
    split = lambda rgba: [tuple(rgba[i:i + 4]) for i in range(0, min(len(rgba), 1020), 4)]
    if settings is not None:
        colors = settings.get("colors")
        if isinstance(colors, DATA) and colors[:len(PLIST)] != PLIST and len(colors) % 4 == 0:
            return Palette("settings", split(colors), _materials(settings), settings)
        if strip is not None:
            return Palette("settings+png", split(strip), _materials(settings), settings)
        return Palette("settings", [], _materials(settings), settings)
    if strip is not None:
        return Palette("png", split(strip), [])
    return Palette("picture" if png_bytes is not None else "default", [], [])


# MARK: Scenes (docs/scene-json.md, docs/animation.md, docs/compatibility.md)

@dataclass
class SceneNode:
    """An object (with `data`) or a group from scene.json. `fields` keeps every key as read."""
    id: str
    name: Optional[str]
    parent: Optional[str]
    hidden: bool
    fields: Dict[str, Any]
    contents: Optional[ObjectContents] = None
    contents_status: str = "missing"
    palette: Optional[Palette] = None

    @property
    def is_object(self):
        return "data" in self.fields

    def file(self, key):
        return self.fields.get(key)


@dataclass
class Scene:
    version: int
    objects: List[SceneNode]
    groups: List[SceneNode]
    animation: Optional[Dict[str, Any]]
    manifest: Dict[str, Any]
    files: Mapping = field(repr=False, default_factory=dict)
    animation_error: bool = False


class _Package(Mapping):
    """The files of a scene package, each read when first used; at most `limit` (1 GiB by default) in total."""

    def __init__(self, sizes, read, limit=LIMIT):
        self._sizes, self._read, self._files, self._used, self._limit = sizes, read, {}, 0, limit

    def __getitem__(self, name):
        if name not in self._files:
            if self._sizes[name] > self._limit - self._used:
                _over("scene files read", self._limit)
            data = self._read(name)
            self._used += len(data)
            self._files[name] = data
        return self._files[name]

    def __contains__(self, name):
        return name in self._sizes

    def __iter__(self):
        return iter(self._sizes)

    def __len__(self):
        return len(self._sizes)


_ZIP_ERRORS = (zipfile.BadZipFile, zlib.error, EOFError, NotImplementedError, RuntimeError, ValueError, OSError)


def _zip_directory(data):
    """Whether the central directory starts at the end record's offset, holds exactly its number of entries and ends
    where the end record (or the Zip64 end record) starts."""
    end = data.rfind(b"PK\x05\x06", max(0, len(data) - 22 - 0xFFFF), len(data) - 18)
    if end < 0:
        return False
    count, size, at = struct.unpack_from("<HII", data, end + 10)
    if end >= 20 and data[end - 20:end - 16] == b"PK\x06\x07":
        end, = struct.unpack_from("<Q", data, end - 12)
        if data[end:end + 4] != b"PK\x06\x06" or end + 56 > len(data):
            return False
        count, size, at = struct.unpack_from("<QQQ", data, end + 32)
    if at + size != end:
        return False
    for _ in range(count):
        if at + 46 > end or data[at:at + 4] != b"PK\x01\x02":
            return False
        names, extra, comment = struct.unpack_from("<HHH", data, at + 28)
        at += 46 + names + extra + comment
    return at == end


def _package_files(path, limit=LIMIT):
    path = Path(path)
    if path.is_dir():
        sizes = {str(p.relative_to(path)).replace("\\", "/"): p.stat().st_size for p in path.rglob("*") if p.is_file()}
        return _Package(sizes, lambda name: (path / name).read_bytes(), limit)
    data = path.read_bytes()
    if not data.startswith(b"PK\x03\x04"):
        _fail("not a scene directory or ZIP archive")
    if not _zip_directory(data):
        _fail("invalid ZIP archive: the central directory is not where its end record says")
    try:
        archive = zipfile.ZipFile(io.BytesIO(data))
        names = [i for i in archive.infolist() if not i.filename.endswith("/")]
    except _ZIP_ERRORS as error:
        _fail("invalid ZIP archive: %s" % error)
    roots = {i.filename.split("/", 1)[0] for i in names if "/" in i.filename and i.filename.split("/", 1)[0].endswith(".vmax")}
    prefix = ""
    if not any(i.filename == "scene.json" for i in names) and roots:
        prefix = sorted(roots)[0] + "/"
    entries = {i.filename[len(prefix):]: i for i in names
               if i.filename.startswith(prefix) and not i.filename.startswith("__MACOSX/")}

    def read(name):
        try:
            return archive.read(entries[name])
        except _ZIP_ERRORS as error:
            _fail("invalid ZIP entry %s: %s" % (name, error))

    return _Package({n: i.file_size for n, i in entries.items()}, read, limit)


def _node(raw, is_object):
    if not isinstance(raw, dict) or not isinstance(raw.get("id"), str):
        _fail("scene node without id")
    name = raw.get("n" if is_object else "name")
    return SceneNode(raw["id"], name if isinstance(name, str) else None,
                     raw.get("pid") if isinstance(raw.get("pid"), str) else None, raw.get("h") is True, raw)


def _scndata_plist(data, budget):
    """The inflated plist of an LZFSE .scndata file, or None for a mesh: inflated once, for the check and the read."""
    if not data.startswith(b"bvx"):
        return None
    try:
        plist, _ = budget.inflate(data)
    except FormatError:
        return None
    budget.take(len(plist))
    if b"NSKeyedArchiver" in plist:
        return None
    if not plist.startswith(PLIST):
        _fail("expected binary plist")
    return plist


def _plain(name):
    """A file name the scene may reference: no directories, not empty, not . or .."""
    return isinstance(name, str) and name not in ("", ".", "..") and "/" not in name and "\\" not in name


def _finite_number(convert):
    """A json.loads number hook: a number must be finite as a double, so 1e400 is invalid as it is in Swift."""
    def parse(text):
        if not math.isfinite(float(text)):
            raise ValueError("number %s is out of range" % text[:24])
        return convert(text)
    return parse


def _no_constant(text):
    raise ValueError("%s is not JSON" % text)


def _json(data, name):
    try:
        value = json.loads(data.decode("utf-8"), parse_float=_finite_number(float), parse_int=_finite_number(int),
                           parse_constant=_no_constant)
    except (ValueError, RecursionError) as error:
        _fail("%s is not valid JSON: %s" % (name, error))
    stack = [(value, 0)]
    while stack:
        v, depth = stack.pop()
        if depth > MAX_DEPTH:
            _fail("%s is nested too deeply" % name)
        if isinstance(v, dict):
            stack.extend((x, depth + 1) for pair in v.items() for x in pair)
        elif isinstance(v, list):
            stack.extend((x, depth + 1) for x in v)
    return value


def _object_contents(files, name, budget):
    """(contents, status) for an object's data file. Objects that name the same file share one result."""
    if not _plain(name):
        return None, "error"
    data = files.get(name)
    if data is None:
        return None, "missing"
    try:
        if name.endswith(".scndata") and not (data.startswith(MAGIC) and len(data) >= 5 and data[4] & 0xC0 == 0x80):
            plist = _scndata_plist(data, budget)
            return (None, "mesh") if plist is None else (_v1_contents("original", plist), "ok")
        return read_contents(data, budget), "ok"
    except FormatError:
        return None, "error"


def read_scene(path, max_decoded=LIMIT):
    """Read a .vmax directory, a Name.vmax.zip or a single-file zipped .vmax.

    `max_decoded` bounds both the bytes of package files read and the bytes inflated from object data files, 1 GiB by
    default. The app can write scenes past 1 GiB (about 31 solid 256³ objects); raise it to read them. Each object
    file stays limited to 1 GiB inflated."""
    files = _package_files(path, max_decoded)
    if "scene.json" not in files:
        _fail("scene.json is missing")
    manifest = _json(files["scene.json"], "scene.json")
    if not isinstance(manifest, dict) or not _is_int(manifest.get("v")) or not -(1 << 63) <= manifest["v"] < 1 << 63 \
            or not isinstance(manifest.get("objects"), list):
        _fail("scene.json needs v and objects")
    raw_objects = manifest["objects"]
    if manifest["v"] == 2 and raw_objects and isinstance(raw_objects[0], str):
        if len(raw_objects) % 2 or not all(isinstance(k, str) and isinstance(o, dict)
                                           for k, o in zip(raw_objects[0::2], raw_objects[1::2])):
            _fail("version 2 objects must alternate an ID string and an object")
        raw_objects = [dict(o, id=k) for k, o in zip(raw_objects[0::2], raw_objects[1::2])]
    objects = [_node(o, True) for o in raw_objects]
    raw_groups = manifest.get("groups", [])
    if not isinstance(raw_groups, list):
        _fail("scene.json groups is not an array")
    groups = [_node(g, False) for g in raw_groups]
    contents, palettes, budget = {}, {}, _Budget(max_decoded)
    for obj in objects:
        name = obj.file("data")
        if name not in contents:
            contents[name] = _object_contents(files, name, budget)
            if budget.used > budget.limit:
                _over("scene data inflates", budget.limit)
        obj.contents, obj.contents_status = contents[name]
        pal = obj.file("pal") if _plain(obj.file("pal")) else None
        settings = pal[:-4] + ".settings.vmaxpsb" if pal and pal.endswith(".png") else pal
        if (settings, pal) not in palettes:
            palettes[settings, pal] = read_palette(files.get(settings), files.get(pal))
        obj.palette = palettes[settings, pal]
    animation, broken = None, False
    if "animations.vmaxa" in files:
        try:
            animation = _json(files["animations.vmaxa"], "animations.vmaxa")
        except FormatError:
            pass
        broken = not isinstance(animation, dict)
        animation = None if broken else animation
    return Scene(manifest["v"], objects, groups, animation, manifest, files, broken)


def _g(v):
    return "%.17g" % v


def _text(v):
    if not isinstance(v, str):
        return "-"
    return "".join("?" if ord(c) < 0x20 else c for c in v)


def _nums(v, n):
    if not isinstance(v, list) or len(v) != n or not all(_number(x) for x in v):
        return "-"
    return ",".join(_g(x) for x in v)


def _int_text(v):
    if _number(v) and v == int(v):
        return str(int(v))
    return "-"


def scene_summary(scene):
    lines = ["scene %d objects %d groups %d" % (scene.version, len(scene.objects), len(scene.groups))]
    geometry = {}
    for i, g in enumerate(scene.groups):
        kind = g.fields.get("groupType")
        lines.append("group %d id %s name %s parent %s type %s" % (
            i, _text(g.id), _text(g.name), _text(g.parent), kind if kind in ("geometry", "bone") else "group"))
    for i, o in enumerate(scene.objects):
        f = o.fields
        lines.append("object %d id %s name %s parent %s data %s pal %s hist %s hidden %d" % (
            i, _text(o.id), _text(o.name), _text(o.parent), _text(f.get("data")), _text(f.get("pal")),
            _text(f.get("hist")), 1 if o.hidden else 0))
        rotation = _nums(f.get("t_r"), 4) if "t_r" in f else "euler " + _nums(f.get("t_a"), 3)
        lines.append("object %d transform %s %s %s" % (i, _nums(f.get("t_p"), 3), rotation, _nums(f.get("t_s"), 3)))
        contents = o.contents_status
        if contents == "ok":
            if id(o.contents) not in geometry:
                try:
                    geometry[id(o.contents)] = _geometry(o.contents)
                except FormatError:
                    geometry[id(o.contents)] = "error"
            contents = geometry[id(o.contents)]
        lines.append("object %d contents %s" % (i, contents))
        p = o.palette
        rgba = b"".join(bytes(c) for c in p.colors)
        lines.append("object %d palette %s colors %d %s" % (i, p.source, len(p.colors), _sha(rgba)))
        for m in p.materials:
            medium = "none" if m.medium is None or not all(_number(x) for x in m.medium) else ",".join(_g(x) for x in m.medium)
            num = lambda v: _g(v) if _number(v) else "-"
            lines.append("object %d material %s sic %s mc %s rc %s shadows %d medium %s name %s" % (
                i, _text(m.layer), num(m.self_illumination), num(m.metalness), num(m.roughness),
                0 if m.shadows is False else 1, medium, _text(m.name)))
    a = scene.animation
    if scene.animation_error:
        lines.append("animation error")
    elif not isinstance(a, dict):
        lines.append("animation none")
    else:
        clips = a.get("clips") if isinstance(a.get("clips"), list) else []
        plays = a.get("scene_composition") if isinstance(a.get("scene_composition"), list) else []
        lines.append("animation %s clips %d plays %d" % (_int_text(a.get("format_version")), len(clips), len(plays)))
        num = lambda v, default=None: _g(v) if _number(v) else (_g(default) if default is not None else "-")
        for c, clip in enumerate(clips):
            clip = clip if isinstance(clip, dict) else {}
            tracks = clip.get("tracks") if isinstance(clip.get("tracks"), list) else []
            markers = clip.get("markers") if isinstance(clip.get("markers"), list) else []
            lines.append("clip %d id %s name %s duration %s fps %s loop %s tracks %d markers %d" % (
                c, _text(clip.get("id")), _text(clip.get("name")), num(clip.get("duration")), num(clip.get("frameRate")),
                _text(clip.get("loopMode")), len(tracks), len(markers)))
            for t, track in enumerate(tracks):
                track = track if isinstance(track, dict) else {}
                keys = track.get("keyframes") if isinstance(track.get("keyframes"), list) else []
                lines.append("track %d %d id %s target %s channel %s keys %d" % (
                    c, t, _text(track.get("id")), _text(track.get("targetID")), _text(track.get("channel")), len(keys)))
                for k, key in enumerate(keys):
                    key = key if isinstance(key, dict) else {}
                    value = key.get("value") if isinstance(key.get("value"), dict) else {}
                    kind = value.get("kind")
                    body = value.get(kind) if isinstance(kind, str) else None
                    if kind in ("vector3", "quaternion") and isinstance(body, dict):
                        axes = "xyz" if kind == "vector3" else "xyzw"
                        shown = ",".join(num(body.get(a)) for a in axes)
                    elif kind == "scalar":
                        shown = num(body)
                    elif kind == "boolean" and isinstance(body, bool):
                        shown = "true" if body else "false"
                    else:
                        shown = "-"
                    lines.append("key %d %d %d time %s interpolation %s value %s %s" % (
                        c, t, k, num(key.get("time")), _text(key.get("interpolation")), _text(kind), shown))
            for m, marker in enumerate(markers):
                marker = marker if isinstance(marker, dict) else {}
                lines.append("marker %d %d time %s name %s color %s" % (
                    c, m, num(marker.get("time")), _text(marker.get("name")), _int_text(marker.get("color"))))
        for p, play in enumerate(plays):
            play = play if isinstance(play, dict) else {}
            lines.append("play %d element %s clip %s start %s speed %s repeat %s" % (
                p, _text(play.get("element_id")), _text(play.get("clip_id")), num(play.get("start_time"), 0),
                num(play.get("playback_speed"), 1), _int_text(play.get("repeat_count"))))
    return "\n".join(lines) + "\n"


def _read_line(snapshots):
    """The `read` mode's line, as vmax-object prints it: the snapshots, the voxel pairs they decode to, and a walk of
    every pair with a colour, summing x << 36 | y << 26 | z << 16 | layer << 8 | colour modulo 2 ** 64."""
    xs, ys, zs, _ = _morton_tables()
    count = pairs = occupied = total = 0
    for s in snapshots:
        count += 1
        if s.voxels:
            pairs += len(s.voxels) // 2
            for x, y, z, layer, colour in _snapshot_voxels(s, xs, ys, zs):
                occupied += 1
                total += x << 36 | y << 26 | z << 16 | layer << 8 | colour
    return "snapshots %d voxels %d occupied %d sum %d\n" % (count, pairs, occupied, total % (1 << 64))


def main(argv):
    read = argv[:1] == ["read"]
    if read:
        argv = argv[1:]
    max_decoded, flagged = LIMIT, argv[:1] == ["--max-decoded-mib"]
    if flagged and len(argv) > 1 and argv[1].isascii() and argv[1].isdigit() and 0 < int(argv[1]) < 1 << 44:
        max_decoded, argv = int(argv[1]) << 20, argv[2:]
    if len(argv) != 2 or argv[0] not in ("contents", "history", "scene") or flagged and argv[0] == "contents":
        sys.stderr.write("usage: vmax.py [read] contents FILE | vmax.py [read] [--max-decoded-mib N] (history FILE|scene PATH)\n")
        return 2
    try:
        if argv[0] == "scene":
            scene = read_scene(argv[1], max_decoded)
            if read:
                files = {id(o.contents): o.contents for o in scene.objects if o.contents is not None}
                text = _read_line(s for c in files.values() for s in c.snapshots)
            else:
                text = scene_summary(scene)
        else:
            data = Path(argv[1]).read_bytes()
            if argv[0] == "contents":
                contents = read_contents(data)
                text = _read_line(contents.snapshots) if read else contents_summary(contents)
            else:
                history = read_history(data, max_decoded)
                text = _read_line(history.snapshots) if read else history_summary(history)
    except (FormatError, OSError, ValueError, zipfile.BadZipFile) as error:
        sys.stderr.write("%s: %s\n" % (argv[1], error))
        return 1
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
