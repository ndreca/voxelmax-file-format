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

use crate::bad;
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

fn decode_literal(state: &mut u16, table: &[Entry], s: &mut BitStream) -> Result<u8> {
    let e = *table
        .get(usize::from(*state))
        .ok_or_else(|| bad("invalid LZFSE state"))?;
    *state = (i32::from(e.delta) + s.pull(u32::from(e.k))? as i32) as u16;
    Ok(e.symbol)
}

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
        out.extend_from_slice(&literals[lit..lit + l]);
        lit += l;
        copy_match(out, d as usize, m)?;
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

#[cfg(test)]
mod tests {
    use super::*;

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
