//! LZFSE stream decoder (blocks `bvx-`, `bvxn`, `bvx1`, `bvx2`, `bvx$`).
//!
//! Ported from the reference decoder at https://github.com/lzfse/lzfse
//! (lzfse_decode_base.c, lzfse_fse.h, lzfse_fse.c, lzfse_internal.h and
//! lzvn_decode_base.c). The port decodes a whole stream into memory, checks
//! every read and write, and fails where the reference would read outside its
//! buffers, stop early or return a partial block.
//!
//! Copyright (c) 2015-2016, Apple Inc. All rights reserved.
//!
//! Redistribution and use in source and binary forms, with or without modification,
//! are permitted provided that the following conditions are met:
//!
//! 1.  Redistributions of source code must retain the above copyright notice,
//!     this list of conditions and the following disclaimer.
//!
//! 2.  Redistributions in binary form must reproduce the above copyright notice,
//!     this list of conditions and the following disclaimer in the documentation
//!     and/or other materials provided with the distribution.
//!
//! 3.  Neither the name of the copyright holder(s) nor the names of any contributors
//!     may be used to endorse or promote products derived from this software without
//!     specific prior written permission.
//!
//! THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY
//! EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
//! OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
//! SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
//! INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
//! TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
//! BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
//! CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
//! IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
//! OF SUCH DAMAGE.

use crate::{bad, codec};
use std::io::{Error, ErrorKind, Result};

const END_OF_STREAM: u32 = 0x2478_7662;
const UNCOMPRESSED: u32 = 0x2d78_7662;
const COMPRESSED_V1: u32 = 0x3178_7662;
const COMPRESSED_V2: u32 = 0x3278_7662;
const COMPRESSED_LZVN: u32 = 0x6e78_7662;

const L_SYMBOLS: usize = 20;
const M_SYMBOLS: usize = 20;
const D_SYMBOLS: usize = 64;
const LITERAL_SYMBOLS: usize = 256;
const L_STATES: usize = 64;
const M_STATES: usize = 64;
const D_STATES: usize = 256;
const LITERAL_STATES: usize = 1024;
const MATCHES_PER_BLOCK: u32 = 10_000;
const LITERALS_PER_BLOCK: usize = 4 * MATCHES_PER_BLOCK as usize;
const V1_HEADER_SIZE: usize = 772;
const V2_FIXED_SIZE: usize = 32;

const L_EXTRA_BITS: [u8; L_SYMBOLS] = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 5, 8];
const L_BASE_VALUE: [i32; L_SYMBOLS] = [
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 20, 28, 60,
];
const M_EXTRA_BITS: [u8; M_SYMBOLS] = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 5, 8, 11];
const M_BASE_VALUE: [i32; M_SYMBOLS] = [
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 24, 56, 312,
];
const D_EXTRA_BITS: [u8; D_SYMBOLS] = [
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7,
    8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14,
    14, 14, 15, 15, 15, 15,
];
const D_BASE_VALUE: [i32; D_SYMBOLS] = [
    0, 1, 2, 3, 4, 6, 8, 10, 12, 16, 20, 24, 28, 36, 44, 52, 60, 76, 92, 108, 124, 156, 188, 220,
    252, 316, 380, 444, 508, 636, 764, 892, 1020, 1276, 1532, 1788, 2044, 2556, 3068, 3580, 4092,
    5116, 6140, 7164, 8188, 10236, 12284, 14332, 16380, 20476, 24572, 28668, 32764, 40956, 49148,
    57340, 65532, 81916, 98300, 114684, 131068, 163836, 196604, 229372,
];

fn u32_at(src: &[u8], at: usize) -> Result<u32> {
    src.get(at..at.wrapping_add(4))
        .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
        .ok_or_else(|| bad("truncated LZFSE stream"))
}

fn le(bytes: &[u8]) -> u64 {
    bytes.iter().rev().fold(0, |v, &b| v << 8 | u64::from(b))
}

/// Decode an LZFSE stream up to its end-of-stream block, producing at most
/// `limit` bytes. Returns the output and the number of input bytes consumed.
pub fn decode(src: &[u8], limit: usize) -> Result<(Vec<u8>, usize)> {
    let mut out = Vec::new();
    let mut at = 0usize;
    loop {
        match u32_at(src, at)? {
            END_OF_STREAM => return Ok((out, at + 4)),
            UNCOMPRESSED => {
                let n = u32_at(src, at + 4)? as usize;
                at += 8;
                let block = src
                    .get(at..at.saturating_add(n))
                    .ok_or_else(|| bad("truncated LZFSE block"))?;
                grow(&out, n, limit)?;
                out.extend_from_slice(block);
                at += n;
            }
            COMPRESSED_LZVN => {
                let raw = u32_at(src, at + 4)? as usize;
                let payload = u32_at(src, at + 8)? as usize;
                at += 12;
                let block = src
                    .get(at..at.saturating_add(payload))
                    .ok_or_else(|| bad("truncated LZVN block"))?;
                grow(&out, raw, limit)?;
                lzvn(block, raw, &mut out)?;
                at += payload;
            }
            magic @ (COMPRESSED_V1 | COMPRESSED_V2) => {
                at = fse_block(src, at, magic, &mut out, limit)?;
            }
            _ => return Err(bad("invalid LZFSE block magic")),
        }
    }
}

fn grow(out: &[u8], n: usize, limit: usize) -> Result<()> {
    if n > limit.saturating_sub(out.len()) {
        return Err(Error::new(
            ErrorKind::OutOfMemory,
            "LZFSE output exceeds its limit",
        ));
    }
    Ok(())
}

struct Header {
    n_raw_bytes: u32,
    n_literals: u32,
    n_matches: u32,
    n_literal_payload_bytes: u32,
    n_lmd_payload_bytes: u32,
    literal_bits: i32,
    literal_state: [u16; 4],
    lmd_bits: i32,
    l_state: u16,
    m_state: u16,
    d_state: u16,
    freq: [u16; L_SYMBOLS + M_SYMBOLS + D_SYMBOLS + LITERAL_SYMBOLS],
}

fn field(v: u64, offset: u32, bits: u32) -> u32 {
    ((v >> offset) & ((1u64 << bits) - 1)) as u32
}

fn freq_value(bits: u32) -> (u16, u32) {
    const NBITS: [u8; 32] = [
        2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14, 2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3,
        2, 14,
    ];
    const VALUE: [u8; 32] = [
        0, 2, 1, 4, 0, 3, 1, 0, 0, 2, 1, 5, 0, 3, 1, 0, 0, 2, 1, 6, 0, 3, 1, 0, 0, 2, 1, 7, 0, 3,
        1, 0,
    ];
    let b = (bits & 31) as usize;
    match NBITS[b] {
        8 => (8 + ((bits >> 4) & 0xf) as u16, 8),
        14 => (24 + ((bits >> 4) & 0x3ff) as u16, 14),
        n => (u16::from(VALUE[b]), u32::from(n)),
    }
}

fn v2_header(src: &[u8], at: usize) -> Result<(Header, usize)> {
    let fixed = src
        .get(at..at + V2_FIXED_SIZE)
        .ok_or_else(|| bad("truncated LZFSE header"))?;
    let v0 = le(&fixed[8..16]);
    let v1 = le(&fixed[16..24]);
    let v2 = le(&fixed[24..32]);
    let size = field(v2, 0, 32) as usize;
    let freq_bytes = src
        .get(at + V2_FIXED_SIZE..at.saturating_add(size))
        .ok_or_else(|| bad("truncated LZFSE header"))?;
    let mut h = Header {
        n_raw_bytes: u32::from_le_bytes([fixed[4], fixed[5], fixed[6], fixed[7]]),
        n_literals: field(v0, 0, 20),
        n_literal_payload_bytes: field(v0, 20, 20),
        n_matches: field(v0, 40, 20),
        literal_bits: field(v0, 60, 3) as i32 - 7,
        literal_state: [0, 10, 20, 30].map(|o| field(v1, o, 10) as u16),
        n_lmd_payload_bytes: field(v1, 40, 20),
        lmd_bits: field(v1, 60, 3) as i32 - 7,
        l_state: field(v2, 32, 10) as u16,
        m_state: field(v2, 42, 10) as u16,
        d_state: field(v2, 52, 10) as u16,
        freq: [0; L_SYMBOLS + M_SYMBOLS + D_SYMBOLS + LITERAL_SYMBOLS],
    };
    if !freq_bytes.is_empty() {
        let mut accum = 0u32;
        let mut accum_bits = 0u32;
        let mut next = freq_bytes.iter();
        for slot in h.freq.iter_mut() {
            while accum_bits + 8 <= 32 {
                match next.next() {
                    Some(&b) => {
                        accum |= u32::from(b) << accum_bits;
                        accum_bits += 8;
                    }
                    None => break,
                }
            }
            let (value, nbits) = freq_value(accum);
            if nbits > accum_bits {
                return Err(bad("invalid LZFSE frequency table"));
            }
            *slot = value;
            accum >>= nbits;
            accum_bits -= nbits;
        }
        if accum_bits >= 8 || next.next().is_some() {
            return Err(bad("invalid LZFSE frequency table"));
        }
    }
    Ok((h, size))
}

fn v1_header(src: &[u8], at: usize) -> Result<(Header, usize)> {
    let b = src
        .get(at..at + V1_HEADER_SIZE)
        .ok_or_else(|| bad("truncated LZFSE header"))?;
    let u32_le = |o: usize| u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
    let u16_le = |o: usize| u16::from_le_bytes([b[o], b[o + 1]]);
    let mut freq = [0u16; L_SYMBOLS + M_SYMBOLS + D_SYMBOLS + LITERAL_SYMBOLS];
    for (i, f) in freq.iter_mut().enumerate() {
        *f = u16_le(50 + 2 * i);
    }
    Ok((
        Header {
            n_raw_bytes: u32_le(4),
            n_literals: u32_le(12),
            n_matches: u32_le(16),
            n_literal_payload_bytes: u32_le(20),
            n_lmd_payload_bytes: u32_le(24),
            literal_bits: u32_le(28) as i32,
            literal_state: [32, 34, 36, 38].map(u16_le),
            lmd_bits: u32_le(40) as i32,
            l_state: u16_le(44),
            m_state: u16_le(46),
            d_state: u16_le(48),
            freq,
        },
        V1_HEADER_SIZE,
    ))
}

/// Backward bit stream (`fse_in_stream64`).
struct BitStream {
    accum: u64,
    bits: u32,
    at: usize,
}

impl BitStream {
    fn new(src: &[u8], n: i32, end: usize, lower: usize) -> Result<Self> {
        let width = if n != 0 { 8 } else { 7 };
        if end < lower + width || end > src.len() {
            return Err(bad("LZFSE bit stream out of range"));
        }
        let at = end - width;
        let accum = le(&src[at..end]);
        let bits = i64::from(n) + 8 * width as i64;
        if !(56..64).contains(&bits) || accum >> bits != 0 {
            return Err(bad("invalid LZFSE bit stream"));
        }
        Ok(BitStream {
            accum,
            bits: bits as u32,
            at,
        })
    }

    #[inline(always)]
    fn flush(&mut self, src: &[u8], lower: usize) -> Result<()> {
        let nbits = (63 - self.bits) & !7;
        let nbytes = (nbits >> 3) as usize;
        if self.at < lower + nbytes {
            return Err(bad("LZFSE bit stream out of range"));
        }
        self.at -= nbytes;
        // `new` consumed at least seven bytes above `at`, so eight are there.
        let word = src[self.at..].first_chunk::<8>().map_or_else(
            || le(&src[self.at..self.at + nbytes]),
            |w| u64::from_le_bytes(*w),
        );
        self.accum = (self.accum << nbits) | (word & ((1 << nbits) - 1));
        self.bits += nbits;
        Ok(())
    }

    #[inline(always)]
    fn pull(&mut self, n: u32) -> Result<u64> {
        if n > self.bits {
            return Err(bad("LZFSE bit stream underflow"));
        }
        self.bits -= n;
        let result = self.accum >> self.bits;
        self.accum &= (1u64 << self.bits) - 1;
        Ok(result)
    }
}

#[derive(Clone, Copy, Default)]
struct Entry {
    k: u8,
    symbol: u8,
    delta: i16,
}

#[derive(Clone, Copy, Default)]
struct ValueEntry {
    total_bits: u8,
    value_bits: u8,
    delta: i16,
    vbase: i32,
}

fn check_freq(freq: &[u16], states: usize) -> Result<()> {
    if freq.iter().map(|&f| usize::from(f)).sum::<usize>() > states {
        return Err(bad("invalid LZFSE frequency table"));
    }
    Ok(())
}

fn spread(states: usize, freq: &[u16], mut visit: impl FnMut(usize, usize, u8, i16)) {
    let n_clz = (states as u32).leading_zeros();
    let mut t = 0;
    for (symbol, &f) in freq.iter().enumerate() {
        let f = u32::from(f);
        if f == 0 {
            continue;
        }
        let k = f.leading_zeros() - n_clz;
        let j0 = ((2 * states as u32) >> k) - f;
        for j in 0..f {
            let (bits, delta) = if j < j0 {
                (k, (((f + j) << k) as i32 - states as i32) as i16)
            } else {
                (k - 1, ((j - j0) << (k - 1)) as i16)
            };
            visit(t, symbol, bits as u8, delta);
            t += 1;
        }
    }
}

fn decoder_table(states: usize, freq: &[u16]) -> Vec<Entry> {
    let mut table = vec![Entry::default(); states];
    spread(states, freq, |t, symbol, k, delta| {
        table[t] = Entry {
            k,
            symbol: symbol as u8,
            delta,
        };
    });
    table
}

fn value_table(states: usize, freq: &[u16], extra: &[u8], base: &[i32]) -> Vec<ValueEntry> {
    let mut table = vec![ValueEntry::default(); states];
    spread(states, freq, |t, symbol, k, delta| {
        table[t] = ValueEntry {
            total_bits: k + extra[symbol],
            value_bits: extra[symbol],
            delta,
            vbase: base[symbol],
        };
    });
    table
}

#[inline(always)]
fn decode_literal(state: &mut u16, table: &[Entry], s: &mut BitStream) -> Result<u8> {
    let e = *table
        .get(usize::from(*state))
        .ok_or_else(|| bad("invalid LZFSE state"))?;
    *state = (i32::from(e.delta) + s.pull(u32::from(e.k))? as i32) as u16;
    Ok(e.symbol)
}

#[inline(always)]
fn decode_value(state: &mut u16, table: &[ValueEntry], s: &mut BitStream) -> Result<i32> {
    let e = *table
        .get(usize::from(*state))
        .ok_or_else(|| bad("invalid LZFSE state"))?;
    let bits = s.pull(u32::from(e.total_bits))? as u32;
    *state = (i32::from(e.delta) + (bits >> e.value_bits) as i32) as u16;
    Ok(e.vbase + (bits & ((1u32 << e.value_bits) - 1)) as i32)
}

fn fse_block(
    src: &[u8],
    start: usize,
    magic: u32,
    out: &mut Vec<u8>,
    limit: usize,
) -> Result<usize> {
    let (h, header_size) = if magic == COMPRESSED_V2 {
        v2_header(src, start)?
    } else {
        v1_header(src, start)?
    };
    let lmd_start = (start + header_size).saturating_add(h.n_literal_payload_bytes as usize);
    let lmd_end = lmd_start.saturating_add(h.n_lmd_payload_bytes as usize);
    if lmd_end > src.len() {
        return Err(bad("truncated LZFSE block"));
    }
    let (l_freq, rest) = h.freq.split_at(L_SYMBOLS);
    let (m_freq, rest) = rest.split_at(M_SYMBOLS);
    let (d_freq, literal_freq) = rest.split_at(D_SYMBOLS);
    if h.n_literals as usize > LITERALS_PER_BLOCK
        || h.n_matches > MATCHES_PER_BLOCK
        || h.literal_state
            .iter()
            .any(|&s| usize::from(s) >= LITERAL_STATES)
        || usize::from(h.l_state) >= L_STATES
        || usize::from(h.m_state) >= M_STATES
        || usize::from(h.d_state) >= D_STATES
    {
        return Err(bad("invalid LZFSE block header"));
    }
    check_freq(l_freq, L_STATES)?;
    check_freq(m_freq, M_STATES)?;
    check_freq(d_freq, D_STATES)?;
    check_freq(literal_freq, LITERAL_STATES)?;
    let literal_decoder = decoder_table(LITERAL_STATES, literal_freq);
    let l_decoder = value_table(L_STATES, l_freq, &L_EXTRA_BITS, &L_BASE_VALUE);
    let m_decoder = value_table(M_STATES, m_freq, &M_EXTRA_BITS, &M_BASE_VALUE);
    let d_decoder = value_table(D_STATES, d_freq, &D_EXTRA_BITS, &D_BASE_VALUE);

    let mut literals = vec![0u8; LITERALS_PER_BLOCK + 64];
    let mut s = BitStream::new(src, h.literal_bits, lmd_start, 0)?;
    let mut states = h.literal_state;
    for i in (0..h.n_literals as usize).step_by(4) {
        s.flush(src, 0)?;
        for (k, state) in states.iter_mut().enumerate() {
            literals[i + k] = decode_literal(state, &literal_decoder, &mut s)?;
        }
    }

    let mut s = BitStream::new(src, h.lmd_bits, lmd_end, lmd_start)?;
    let (mut l_state, mut m_state, mut d_state) = (h.l_state, h.m_state, h.d_state);
    let mut d: i32 = -1;
    let mut lit = 0usize;
    let decoded = (h.n_literals as usize).div_ceil(4) * 4;
    let block_start = out.len();
    for _ in 0..h.n_matches {
        s.flush(src, 0)?;
        let l = decode_value(&mut l_state, &l_decoder, &mut s)? as usize;
        if lit + l > decoded {
            return Err(bad("LZFSE literal overrun"));
        }
        let m = decode_value(&mut m_state, &m_decoder, &mut s)? as usize;
        let new_d = decode_value(&mut d_state, &d_decoder, &mut s)?;
        if new_d != 0 {
            d = new_d;
        }
        if d as u32 as usize > out.len() + l {
            return Err(bad("LZFSE match distance out of range"));
        }
        grow(out, l + m, limit)?;
        out.reserve(l + m + 16);
        let at = out.len();
        if l <= 16 {
            out.extend_from_slice(&literals[lit..lit + 16]);
            out.truncate(at + l);
        } else {
            out.extend_from_slice(&literals[lit..lit + l]);
        }
        lit += l;
        let d = d as usize;
        if d >= 16 && m <= 16 {
            let from = out.len() - d;
            let chunk: [u8; 16] = out[from..from + 16].try_into().unwrap_or_default();
            out.extend_from_slice(&chunk);
            out.truncate(at + l + m);
        } else {
            copy_match(out, d, m)?;
        }
    }
    if out.len() - block_start != h.n_raw_bytes as usize {
        return Err(bad("LZFSE block size differs from its header"));
    }
    Ok(lmd_end)
}

/// Everything from `from` on repeats with period `distance`, so each pass can
/// copy all of it.
fn copy_match(out: &mut Vec<u8>, distance: usize, mut length: usize) -> Result<()> {
    if distance == 0 || distance > out.len() {
        return Err(bad("match distance out of range"));
    }
    let from = out.len() - distance;
    while length > 0 {
        let n = length.min(out.len() - from);
        out.extend_from_within(from..from + n);
        length -= n;
    }
    Ok(())
}

/// One LZVN block: exactly `raw` output bytes from exactly `src`, ending with
/// the end-of-stream opcode.
fn lzvn(src: &[u8], raw: usize, out: &mut Vec<u8>) -> Result<()> {
    let end = out.len() + raw;
    let truncated = || bad("truncated LZVN block");
    let byte = |i: usize| src.get(i).copied().ok_or_else(truncated);
    let mut i = 0usize;
    let mut d = 0usize;
    loop {
        let opc = byte(i)?;
        let (len, l, m, distance) = match opc {
            0x06 => {
                if src.len() - i < 8 {
                    return Err(truncated());
                }
                if i + 8 != src.len() || out.len() != end {
                    return Err(bad("LZVN block length mismatch"));
                }
                return Ok(());
            }
            0x0e | 0x16 => (1, 0, 0, None),
            0x70..=0x7f | 0xd0..=0xdf | 0x1e | 0x26 | 0x2e | 0x36 | 0x3e => {
                return Err(bad("undefined LZVN opcode"))
            }
            0xa0..=0xbf => {
                let opc23 = usize::from(byte(i + 1)?) | usize::from(byte(i + 2)?) << 8;
                let m = ((usize::from(opc & 7) << 2) | (opc23 & 3)) + 3;
                (3, usize::from((opc >> 3) & 3), m, Some(opc23 >> 2))
            }
            0xe0 => (2, usize::from(byte(i + 1)?) + 16, 0, None),
            0xe1..=0xef => (1, usize::from(opc & 0xf), 0, None),
            0xf0 => (2, 0, usize::from(byte(i + 1)?) + 16, Some(d)),
            0xf1..=0xff => (1, 0, usize::from(opc & 0xf), Some(d)),
            _ => {
                let l = usize::from(opc >> 6);
                let m = usize::from((opc >> 3) & 7) + 3;
                match opc & 7 {
                    7 => (
                        3,
                        l,
                        m,
                        Some(usize::from(byte(i + 1)?) | usize::from(byte(i + 2)?) << 8),
                    ),
                    6 => (1, l, m, Some(d)),
                    _ => (
                        2,
                        l,
                        m,
                        Some(usize::from(opc & 7) << 8 | usize::from(byte(i + 1)?)),
                    ),
                }
            }
        };
        let literal = src.get(i + len..i + len + l).ok_or_else(truncated)?;
        if l > end - out.len() {
            return Err(bad("LZVN output overrun"));
        }
        out.extend_from_slice(literal);
        i += len + l;
        if let Some(distance) = distance {
            if distance == 0 || distance > out.len() {
                return Err(bad("invalid LZVN match distance"));
            }
            if m > end - out.len() {
                return Err(bad("LZVN output overrun"));
            }
            d = distance;
            copy_match(out, d, m)?;
        }
    }
}

const L_MAX: usize = 315;
const M_MAX: usize = 2359;
const D_MAX: i32 = 262_139;
const MAX_MATCH: usize = 100 * M_MAX;
const GOOD_MATCH: usize = 40;
const LITERAL_FLUSH: usize = 3 * L_MAX;

pub fn encode(src: &[u8], stream: bool) -> Vec<u8> {
    let n = src.len();
    if n >= 4096 {
        return Encoder::new(src).encode(stream);
    }
    let mut out = Vec::with_capacity(n + 16);
    if n >= 8 {
        let payload = lzvn_encode(src);
        if payload.len() < n {
            out.extend_from_slice(b"bvxn");
            out.extend_from_slice(&(n as u32).to_le_bytes());
            out.extend_from_slice(&(payload.len() as u32).to_le_bytes());
            out.extend_from_slice(&payload);
            out.extend_from_slice(b"bvx$");
            return out;
        }
    }
    out.extend_from_slice(b"bvx-");
    out.extend_from_slice(&(n as u32).to_le_bytes());
    out.extend_from_slice(src);
    out.extend_from_slice(b"bvx$");
    out
}

fn passes(n: usize, stream: bool) -> Vec<(usize, usize, usize)> {
    let mut out = Vec::new();
    let (mut origin, mut fill) = (0, if stream { n.min(3 << 18) } else { n });
    while fill < n {
        out.push((origin, fill, fill - 400));
        origin = fill - 400 - (1 << 18);
        fill = n.min(origin + (3 << 18));
    }
    out.push((origin, n, n - 8));
    out
}

#[derive(Clone, Copy, Default)]
struct Piece {
    pos: usize,
    reference: usize,
    length: usize,
}

#[derive(Clone, Copy)]
struct Row {
    pos: [i32; 4],
    value: [u32; 4],
}

#[derive(Clone, Copy, Default)]
struct EncoderEntry {
    s0: i32,
    k: u32,
    delta0: i32,
    delta1: i32,
}

#[derive(Default)]
struct Bits {
    accum: u64,
    count: u32,
}

impl Bits {
    fn push(&mut self, n: u32, bits: u64) {
        self.accum |= bits << self.count;
        self.count += n;
    }

    fn encode(&mut self, state: i32, e: &EncoderEntry) -> i32 {
        let (n, delta) = if state >= e.s0 {
            (e.k, e.delta0)
        } else {
            (e.k - 1, e.delta1)
        };
        self.push(n, (state & ((1 << n) - 1)) as u64);
        delta + (state >> n)
    }

    fn flush(&mut self, out: &mut Vec<u8>) {
        let n = self.count >> 3;
        let end = out.len() + n as usize;
        out.extend_from_slice(&self.accum.to_le_bytes());
        out.truncate(end);
        self.accum = if n == 8 { 0 } else { self.accum >> (8 * n) };
        self.count -= 8 * n;
    }

    fn finish(&mut self, out: &mut Vec<u8>) -> i32 {
        let n = (self.count + 7) >> 3;
        out.extend_from_slice(&self.accum.to_le_bytes()[..n as usize]);
        self.accum = 0;
        self.count as i32 - 8 * n as i32
    }
}

fn symbol(base: &[i32], v: u32) -> usize {
    base.partition_point(|&b| b as u32 <= v) - 1
}

fn normalize(nstates: u32, counts: &[u32], freq: &mut [u16]) {
    let total: u64 = counts.iter().map(|&c| u64::from(c)).sum();
    let step = (1u64 << 31).checked_div(total).unwrap_or(0);
    let shift = 31 - (32 - nstates.leading_zeros());
    let mut remaining = i64::from(nstates);
    let (mut top, mut top_symbol) = (0, 0);
    for (i, &t) in counts.iter().enumerate() {
        let mut f = (((u64::from(t) * step) >> shift) + 1) >> 1;
        if f == 0 && t > 0 {
            f = 1;
        }
        freq[i] = f as u16;
        remaining -= f as i64;
        if f > top {
            (top, top_symbol) = (f, i);
        }
    }
    if -remaining < (top >> 2) as i64 {
        freq[top_symbol] = (i64::from(freq[top_symbol]) + remaining) as u16;
        return;
    }
    let mut overrun = -remaining;
    let mut shift = 3;
    while overrun > 0 {
        for f in freq.iter_mut() {
            if *f > 1 {
                let n = ((i64::from(*f) - 1) >> shift.max(0)).min(overrun);
                *f -= n as u16;
                overrun -= n;
                if overrun == 0 {
                    break;
                }
            }
        }
        shift -= 1;
    }
}

fn encoder_table(nstates: i32, freq: &[u16]) -> Vec<EncoderEntry> {
    let width = 32 - nstates.leading_zeros();
    let mut offset = 0;
    freq.iter()
        .map(|&f| {
            if f == 0 {
                return EncoderEntry::default();
            }
            let f = i32::from(f);
            let k = width - (32 - f.leading_zeros());
            let entry = EncoderEntry {
                s0: (f << k) - nstates,
                k,
                delta0: offset - f + (nstates >> k),
                delta1: if k > 0 {
                    offset - f + (nstates >> (k - 1))
                } else {
                    0
                },
            };
            offset += f;
            entry
        })
        .collect()
}

fn freq_bits(value: u16) -> (u32, u32) {
    const SMALL: [(u32, u32); 8] = [
        (2, 0),
        (2, 2),
        (3, 1),
        (3, 5),
        (5, 3),
        (5, 11),
        (5, 19),
        (5, 27),
    ];
    let v = u32::from(value);
    match v {
        0..8 => SMALL[v as usize],
        8..24 => (8, 7 + ((v - 8) << 4)),
        _ => (14, ((v - 24) << 4) + 15),
    }
}

struct Encoder<'a> {
    src: &'a [u8],
    out: Vec<u8>,
    literal: usize,
    l: Vec<u16>,
    m: Vec<u16>,
    d: Vec<u32>,
    literals: Vec<u8>,
}

impl<'a> Encoder<'a> {
    fn new(src: &'a [u8]) -> Encoder<'a> {
        Encoder {
            src,
            out: Vec::with_capacity(src.len() / 4 + 64),
            literal: 0,
            l: Vec::with_capacity(MATCHES_PER_BLOCK as usize),
            m: Vec::with_capacity(MATCHES_PER_BLOCK as usize),
            d: Vec::with_capacity(MATCHES_PER_BLOCK as usize),
            literals: Vec::with_capacity(LITERALS_PER_BLOCK),
        }
    }

    fn push_lmd(&mut self, l: usize, m: usize, d: usize) -> bool {
        if self.l.len() + 9 > MATCHES_PER_BLOCK as usize
            || self.literals.len() + l + 16 > LITERALS_PER_BLOCK
        {
            return false;
        }
        self.l.push(l as u16);
        self.m.push(m as u16);
        self.d.push(d as u32);
        self.literals
            .extend_from_slice(&self.src[self.literal..self.literal + l]);
        self.literal += l + m;
        true
    }

    fn push_match(&mut self, p: Piece) -> bool {
        let saved = (self.l.len(), self.literals.len(), self.literal);
        let mut l = p.pos - self.literal;
        let mut m = p.length;
        let d = p.pos - p.reference;
        let mut ok = true;
        while ok && l > L_MAX {
            ok = self.push_lmd(L_MAX, 0, 1);
            l -= L_MAX;
        }
        while ok && m > M_MAX {
            ok = self.push_lmd(l, M_MAX, d);
            l = 0;
            m -= M_MAX;
        }
        if ok && (l > 0 || m > 0) {
            ok = self.push_lmd(l, m, d);
        }
        if !ok {
            self.l.truncate(saved.0);
            self.m.truncate(saved.0);
            self.d.truncate(saved.0);
            self.literals.truncate(saved.1);
            self.literal = saved.2;
        }
        ok
    }

    fn backend(&mut self, p: Piece) {
        if !self.push_match(p) {
            self.block();
            self.push_match(p);
        }
    }

    fn block(&mut self) {
        if self.literals.is_empty() && self.l.is_empty() {
            return;
        }
        let raw: u32 = self
            .l
            .iter()
            .zip(&self.m)
            .map(|(&l, &m)| u32::from(l) + u32::from(m))
            .sum();
        while !self.literals.len().is_multiple_of(4) {
            self.literals.push(0);
        }
        let mut previous = 0;
        for v in self.d.iter_mut() {
            if *v == previous {
                *v = 0;
            } else {
                previous = *v;
            }
        }
        let l_sym: Vec<u8> = self
            .l
            .iter()
            .map(|&v| symbol(&L_BASE_VALUE, u32::from(v)) as u8)
            .collect();
        let m_sym: Vec<u8> = self
            .m
            .iter()
            .map(|&v| symbol(&M_BASE_VALUE, u32::from(v)) as u8)
            .collect();
        let d_sym: Vec<u8> = self
            .d
            .iter()
            .map(|&v| symbol(&D_BASE_VALUE, v) as u8)
            .collect();
        let mut counts = [0u32; L_SYMBOLS + M_SYMBOLS + D_SYMBOLS + LITERAL_SYMBOLS];
        let (lc, rest) = counts.split_at_mut(L_SYMBOLS);
        let (mc, rest) = rest.split_at_mut(M_SYMBOLS);
        let (dc, literal_counts) = rest.split_at_mut(D_SYMBOLS);
        l_sym.iter().for_each(|&s| lc[usize::from(s)] += 1);
        m_sym.iter().for_each(|&s| mc[usize::from(s)] += 1);
        d_sym.iter().for_each(|&s| dc[usize::from(s)] += 1);
        self.literals
            .iter()
            .for_each(|&b| literal_counts[usize::from(b)] += 1);
        let mut freq = [0u16; L_SYMBOLS + M_SYMBOLS + D_SYMBOLS + LITERAL_SYMBOLS];
        let (lf, rest) = freq.split_at_mut(L_SYMBOLS);
        let (mf, rest) = rest.split_at_mut(M_SYMBOLS);
        let (df, literal_freq) = rest.split_at_mut(D_SYMBOLS);
        normalize(L_STATES as u32, lc, lf);
        normalize(M_STATES as u32, mc, mf);
        normalize(D_STATES as u32, dc, df);
        normalize(LITERAL_STATES as u32, literal_counts, literal_freq);
        let header_at = self.out.len();
        self.out.extend_from_slice(&[0; V2_FIXED_SIZE]);
        let (mut accum, mut count) = (0u64, 0u32);
        for &f in &freq {
            let (n, bits) = freq_bits(f);
            accum |= u64::from(bits) << count;
            count += n;
            while count >= 8 {
                self.out.push(accum as u8);
                accum >>= 8;
                count -= 8;
            }
        }
        if count > 0 {
            self.out.push(accum as u8);
        }
        let header_size = self.out.len() - header_at;
        let l_table = encoder_table(L_STATES as i32, &freq[..L_SYMBOLS]);
        let m_table = encoder_table(M_STATES as i32, &freq[L_SYMBOLS..L_SYMBOLS + M_SYMBOLS]);
        let d_table = encoder_table(
            D_STATES as i32,
            &freq[L_SYMBOLS + M_SYMBOLS..L_SYMBOLS + M_SYMBOLS + D_SYMBOLS],
        );
        let literal_table = encoder_table(
            LITERAL_STATES as i32,
            &freq[L_SYMBOLS + M_SYMBOLS + D_SYMBOLS..],
        );
        let literal_start = self.out.len();
        let mut bits = Bits::default();
        let mut states = [0i32; 4];
        for chunk in self.literals.as_chunks::<4>().0.iter().rev() {
            for k in (0..4).rev() {
                states[k] = bits.encode(states[k], &literal_table[usize::from(chunk[k])]);
            }
            bits.flush(&mut self.out);
        }
        let literal_bits = bits.finish(&mut self.out);
        let literal_len = self.out.len() - literal_start;
        let lmd_start = self.out.len();
        self.out.extend_from_slice(&[0; 8]);
        let mut bits = Bits::default();
        let (mut ls, mut ms, mut ds) = (0, 0, 0);
        for i in (0..self.l.len()).rev() {
            let s = usize::from(d_sym[i]);
            bits.push(
                u32::from(D_EXTRA_BITS[s]),
                u64::from(self.d[i] - D_BASE_VALUE[s] as u32),
            );
            ds = bits.encode(ds, &d_table[s]);
            let s = usize::from(m_sym[i]);
            bits.push(
                u32::from(M_EXTRA_BITS[s]),
                u64::from(u32::from(self.m[i]) - M_BASE_VALUE[s] as u32),
            );
            ms = bits.encode(ms, &m_table[s]);
            let s = usize::from(l_sym[i]);
            bits.push(
                u32::from(L_EXTRA_BITS[s]),
                u64::from(u32::from(self.l[i]) - L_BASE_VALUE[s] as u32),
            );
            ls = bits.encode(ls, &l_table[s]);
            bits.flush(&mut self.out);
        }
        let lmd_bits = bits.finish(&mut self.out);
        let lmd_len = self.out.len() - lmd_start;
        let v0 = self.literals.len() as u64
            | (literal_len as u64) << 20
            | (self.l.len() as u64) << 40
            | ((7 + literal_bits) as u64) << 60;
        let v1 = states[0] as u64
            | (states[1] as u64) << 10
            | (states[2] as u64) << 20
            | (states[3] as u64) << 30
            | (lmd_len as u64) << 40
            | ((7 + lmd_bits) as u64) << 60;
        let v2 = header_size as u64 | (ls as u64) << 32 | (ms as u64) << 42 | (ds as u64) << 52;
        let header = &mut self.out[header_at..header_at + V2_FIXED_SIZE];
        header[..4].copy_from_slice(b"bvx2");
        header[4..8].copy_from_slice(&raw.to_le_bytes());
        header[8..16].copy_from_slice(&v0.to_le_bytes());
        header[16..24].copy_from_slice(&v1.to_le_bytes());
        header[24..32].copy_from_slice(&v2.to_le_bytes());
        self.l.clear();
        self.m.clear();
        self.d.clear();
        self.literals.clear();
    }

    fn encode(mut self, stream: bool) -> Vec<u8> {
        let src = self.src;
        let end = src.len();
        let empty = Row {
            pos: [-4 * D_MAX; 4],
            value: [0; 4],
        };
        let mut rows: Box<[Row; 1 << 14]> = vec![empty; 1 << 14]
            .into_boxed_slice()
            .try_into()
            .unwrap_or_else(|_| unreachable!());
        let mut pending = Piece::default();
        let mut begin = 0;
        for (origin, fill, stop) in passes(end, stream) {
            for pos in begin..stop {
                let x = codec::load32(src, pos);
                let row = &mut rows[(x.wrapping_mul(2_654_435_761) >> 18) as usize];
                if pos >= self.literal {
                    let (mut best, mut best_ref) = (0, 0);
                    let limit = fill - pos - 8;
                    let oldest = pos as i32 - D_MAX;
                    let mut mask = 0u32;
                    for k in 0..4 {
                        mask |= u32::from(row.value[k] == x && row.pos[k] >= oldest) << k;
                    }
                    while mask != 0 {
                        let k = mask.trailing_zeros() as usize;
                        mask &= mask - 1;
                        let r = row.pos[k] as usize;
                        let mut length = 4;
                        while length < limit {
                            let diff =
                                codec::load64(src, r + length) ^ codec::load64(src, pos + length);
                            if diff != 0 {
                                length += (diff.trailing_zeros() / 8) as usize;
                                break;
                            }
                            length += 8;
                        }
                        if length > best {
                            (best, best_ref) = (length, r);
                        }
                    }
                    if best == 0 {
                        if pos - self.literal > LITERAL_FLUSH {
                            if pending.length > 0 {
                                self.backend(pending);
                                pending = Piece::default();
                            } else {
                                let p = self.literal + L_MAX;
                                self.backend(Piece {
                                    pos: p,
                                    reference: p - 1,
                                    length: 0,
                                });
                            }
                        }
                    } else {
                        let (mut start, mut r) = (pos, best_ref);
                        while start > self.literal && r > origin && src[r - 1] == src[start - 1] {
                            start -= 1;
                            r -= 1;
                        }
                        let incoming = Piece {
                            pos: start,
                            reference: r,
                            length: best.min(MAX_MATCH) + pos - start,
                        };
                        if incoming.length >= GOOD_MATCH {
                            self.backend(incoming);
                            pending = Piece::default();
                        } else if pending.length == 0 {
                            pending = incoming;
                        } else if pending.pos + pending.length <= incoming.pos {
                            self.backend(pending);
                            pending = incoming;
                        } else {
                            self.backend(if incoming.length > pending.length {
                                incoming
                            } else {
                                pending
                            });
                            pending = Piece::default();
                        }
                    }
                }
                row.pos = [pos as i32, row.pos[0], row.pos[1], row.pos[2]];
                row.value = [x, row.value[0], row.value[1], row.value[2]];
            }
            begin = stop;
        }
        if pending.length > 0 {
            self.backend(pending);
        }
        if end > self.literal {
            self.backend(Piece {
                pos: end,
                reference: end - 1,
                length: 0,
            });
        }
        self.block();
        self.out.extend_from_slice(b"bvx$");
        self.out
    }
}

#[derive(Clone, Copy)]
struct Candidate {
    m: usize,
    m_end: usize,
    length: usize,
    d: usize,
    k: usize,
}

fn same4(src: &[u8], i: usize, j: usize) -> usize {
    match codec::load32(src, i) ^ codec::load32(src, j) {
        0 => 4,
        x => (x.trailing_zeros() / 8) as usize,
    }
}

fn candidate(src: &[u8], l_begin: usize, m0: usize, m: usize, mut n: usize) -> Option<Candidate> {
    if n < 3 || m0 >= m || m - m0 > 0xffff {
        return None;
    }
    let d = m - m0;
    let mut m_end = m + n;
    while n == 4 && m_end + 4 < src.len() {
        n = same4(src, m_end, m_end - d);
        m_end += n;
    }
    let (mut m0, mut m) = (m0, m);
    while m0 > 0 && m > l_begin && src[m - 1] == src[m0 - 1] {
        m0 -= 1;
        m -= 1;
    }
    let length = m_end - m;
    Some(Candidate {
        m,
        m_end,
        length,
        d,
        k: length - if d < 0x600 { 2 } else { 3 },
    })
}

fn better(best: &Option<Candidate>, c: &Candidate) -> bool {
    best.is_none_or(|b| c.k > b.k || (c.k == b.k && c.m_end > b.m_end + 1))
}

fn lzvn_long_literals(out: &mut Vec<u8>, src: &[u8], mut p: usize, mut l: usize) -> (usize, usize) {
    while l > 15 {
        let x = l.min(271);
        out.extend_from_slice(&[0xe0, (x - 16) as u8]);
        out.extend_from_slice(&src[p..p + x]);
        p += x;
        l -= x;
    }
    (p, l)
}

fn lzvn_literals(out: &mut Vec<u8>, src: &[u8], p: usize, l: usize) {
    let (p, l) = lzvn_long_literals(out, src, p, l);
    if l > 0 {
        out.push(0xe0 + l as u8);
        out.extend_from_slice(&src[p..p + l]);
    }
}

fn lzvn_emit(out: &mut Vec<u8>, src: &[u8], literal: usize, c: &Candidate, previous: usize) {
    let (mut p, mut l) = lzvn_long_literals(out, src, literal, c.m - literal);
    if l > 3 {
        out.push(0xe0 + l as u8);
        out.extend_from_slice(&src[p..p + l]);
        p += l;
        l = 0;
    }
    let (mut m, d) = (c.length, c.d);
    let mut x = m.min(10 - 2 * l);
    m -= x;
    x -= 3;
    if d == previous {
        out.push(if l == 0 {
            (0xf0 + x + 3) as u8
        } else {
            ((l << 6) + (x << 3) + 6) as u8
        });
    } else if d < 1536 {
        out.extend_from_slice(&[((d >> 8) + (l << 6) + (x << 3)) as u8, d as u8]);
    } else if d >= 1 << 14 || m == 0 || x + 3 + m > 34 {
        out.extend_from_slice(&[((l << 6) + (x << 3) + 7) as u8, d as u8, (d >> 8) as u8]);
    } else {
        x += m;
        m = 0;
        let word = d << 2 | (x & 3);
        out.extend_from_slice(&[
            (0xa0 + (x >> 2) + (l << 3)) as u8,
            word as u8,
            (word >> 8) as u8,
        ]);
    }
    out.extend_from_slice(&src[p..p + l]);
    while m > 15 {
        let x = m.min(271);
        out.extend_from_slice(&[0xf0, (x - 16) as u8]);
        m -= x;
    }
    if m > 0 {
        out.push(0xf0 + m as u8);
    }
}

fn lzvn_encode(src: &[u8]) -> Vec<u8> {
    let end = src.len();
    let mut out = Vec::with_capacity(end + 16);
    let mut literal = 0;
    let mut previous = 0;
    let mut pending: Option<Candidate> = None;
    if end >= 8 {
        let v = codec::load32(src, 0);
        let mut rows = vec![([0u32; 4], [v; 4]); 1 << 16];
        for cur in 0..end - 8 {
            let vi = codec::load32(src, cur);
            let h = ((vi & 0xff_ffff).wrapping_mul(4161) >> 10 & 0xffff) as usize;
            let (indices, values) = rows[h];
            if cur >= literal {
                let mut incoming = None;
                for k in 0..4 {
                    let diff = values[k] ^ vi;
                    let n = if diff == 0 {
                        4
                    } else {
                        (diff.trailing_zeros() / 8) as usize
                    };
                    if let Some(c) = candidate(src, literal, indices[k] as usize, cur, n) {
                        if better(&incoming, &c) {
                            incoming = Some(c);
                        }
                    }
                }
                if previous > 0 {
                    let n = same4(src, cur, cur - previous);
                    if let Some(mut c) = candidate(src, literal, cur - previous, cur, n) {
                        c.k = c.length - 1;
                        if better(&incoming, &c) {
                            incoming = Some(c);
                        }
                    }
                }
                let chosen = match (incoming, pending) {
                    (None, Some(p)) if cur - literal >= 400 => {
                        pending = None;
                        Some(p)
                    }
                    (None, None) if cur - literal >= 400 => {
                        lzvn_literals(&mut out, src, literal, 271);
                        literal += 271;
                        None
                    }
                    (None, _) => None,
                    (Some(c), None) => {
                        pending = Some(c);
                        None
                    }
                    (Some(c), Some(p)) if p.m_end <= c.m => {
                        pending = Some(c);
                        Some(p)
                    }
                    (Some(c), Some(p)) => {
                        pending = None;
                        Some(if c.k > p.k { c } else { p })
                    }
                };
                if let Some(c) = chosen {
                    lzvn_emit(&mut out, src, literal, &c, previous);
                    previous = c.d;
                    literal = c.m_end;
                }
            }
            rows[h] = (
                [cur as u32, indices[0], indices[1], indices[2]],
                [vi, values[0], values[1], values[2]],
            );
        }
    }
    lzvn_literals(&mut out, src, literal, end - literal);
    out.extend_from_slice(&[6, 0, 0, 0, 0, 0, 0, 0]);
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encoded_streams_round_trip() {
        for src in codec::samples() {
            let stream = encode(&src, false);
            let block = &stream[..4];
            match src.len() {
                0..8 => assert_eq!(block, b"bvx-"),
                8..4096 => assert!(block == b"bvxn" || block == b"bvx-"),
                _ => assert_eq!(block, b"bvx2"),
            }
            assert_eq!(
                decode(&stream, src.len()).unwrap(),
                (src.clone(), stream.len())
            );
            let stream = encode(&src, true);
            assert_eq!(decode(&stream, src.len()).unwrap(), (src, stream.len()));
        }
    }

    #[test]
    fn streamed_encoding_round_trips_across_windows() {
        let mut seed = 7u32;
        let src: Vec<u8> = (0..2_000_000u32)
            .map(|i| {
                seed = seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                if i % 3000 < 2000 {
                    (i / 11 % 7) as u8
                } else {
                    (seed >> 24) as u8
                }
            })
            .collect();
        assert_eq!(passes(src.len(), true).len(), 4);
        for stream in [false, true] {
            let out = encode(&src, stream);
            assert_eq!(decode(&out, src.len()).unwrap(), (src.clone(), out.len()));
        }
    }

    #[test]
    fn match_distance_zero_or_past_the_output_is_an_error() {
        let mut out = b"ab".to_vec();
        assert!(copy_match(&mut out, 0, 4).is_err());
        assert!(copy_match(&mut out, 3, 4).is_err());
        copy_match(&mut out, 2, 5).unwrap();
        assert_eq!(out, b"abababa");
    }

    #[test]
    fn raw_lzvn_and_end_blocks() {
        let mut stream = b"bvx-\x03\x00\x00\x00abc".to_vec();
        let raw = [
            0xe2, b'x', b'y', 0x0f, 0x02, 0x00, 0x06, 0, 0, 0, 0, 0, 0, 0,
        ];
        stream.extend_from_slice(b"bvxn");
        stream.extend_from_slice(&6u32.to_le_bytes());
        stream.extend_from_slice(&(raw.len() as u32).to_le_bytes());
        stream.extend_from_slice(&raw);
        stream.extend_from_slice(b"bvx$trailing");
        let (out, used) = decode(&stream, 100).unwrap();
        assert_eq!(out, b"abcxyxyxy");
        assert_eq!(used, stream.len() - 8);
        assert!(decode(&stream, 5).is_err());
        for n in 0..used {
            assert!(decode(&stream[..n], 100).is_err());
        }
    }

    #[test]
    fn lzfse_blocks_produce_exactly_their_declared_size() {
        let stream = include_bytes!("../../../interop/vectors/contents-metadata.original.vmaxb");
        assert_eq!(&stream[..4], b"bvx2");
        let raw = u32::from_le_bytes([stream[4], stream[5], stream[6], stream[7]]);
        let (out, _) = decode(stream, 1 << 30).unwrap();
        assert_eq!(out.len(), raw as usize);
        for declared in [raw - 1, raw + 1] {
            let mut changed = stream.to_vec();
            changed[4..8].copy_from_slice(&declared.to_le_bytes());
            assert!(decode(&changed, 1 << 30).is_err());
        }
    }
}
