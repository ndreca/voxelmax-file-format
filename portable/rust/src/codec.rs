//! Record payload codecs (SPEC §4): 0 raw, 1 raw LZ4 block, 2 LZFSE stream.
use crate::{bad, lzfse};
use std::io::Result;

/// Largest record payload and largest inflated final META (SPEC §4).
pub const LIMIT: usize = 1 << 30;

/// Decode one plain LZ4 block (no frame) to exactly `raw` bytes.
pub fn lz4(src: &[u8], raw: usize) -> Result<Vec<u8>> {
    let truncated = || bad("truncated LZ4 block");
    let byte = |i: usize| src.get(i).copied().ok_or_else(truncated);
    let length = |i: &mut usize, base: usize| -> Result<usize> {
        let mut n = base;
        if base == 15 {
            loop {
                let b = byte(*i)?;
                *i += 1;
                n += usize::from(b);
                if b != 255 {
                    break;
                }
            }
        }
        Ok(n)
    };
    let mut out = Vec::new();
    let mut i = 0;
    loop {
        let token = byte(i)?;
        i += 1;
        let l = length(&mut i, usize::from(token >> 4))?;
        let literal = src.get(i..i.saturating_add(l)).ok_or_else(truncated)?;
        if l > raw - out.len() {
            return Err(bad("LZ4 output exceeds the declared length"));
        }
        out.extend_from_slice(literal);
        i += l;
        if i == src.len() {
            break;
        }
        let offset = usize::from(byte(i)?) | usize::from(byte(i + 1)?) << 8;
        i += 2;
        if offset == 0 || offset > out.len() {
            return Err(bad("invalid LZ4 match offset"));
        }
        let m = length(&mut i, usize::from(token & 15))? + 4;
        if m > raw - out.len() {
            return Err(bad("LZ4 output exceeds the declared length"));
        }
        let from = out.len() - offset;
        for k in 0..m {
            out.push(out[from + k]);
        }
        if i == src.len() {
            break;
        }
    }
    if out.len() != raw {
        return Err(bad("LZ4 output is shorter than the declared length"));
    }
    Ok(out)
}

/// Expand a stored payload. `raw` is the declared uncompressed length; only a
/// final compressed META has none, and then the LZFSE stream must fill the payload.
pub fn decompress(codec: u8, stored: &[u8], raw: Option<usize>) -> Result<Vec<u8>> {
    match (codec, raw) {
        (_, Some(n)) if n > LIMIT => Err(bad("declared length exceeds 1 GiB")),
        (0, None) => Ok(stored.to_vec()),
        (0, Some(n)) if n == stored.len() => Ok(stored.to_vec()),
        (1 | 2, Some(0)) => Ok(Vec::new()),
        (1, Some(n)) => lz4(stored, n),
        (2, Some(n)) => match lzfse::decode(stored, n)? {
            (out, _) if out.len() == n => Ok(out),
            _ => Err(bad("LZFSE output differs from the declared length")),
        },
        (_, None) => stream(codec, stored, LIMIT),
        _ => Err(bad("unsupported or inconsistent record compression")),
    }
}

/// An LZFSE stream without a declared length, inflating to at most `limit`
/// bytes and ending exactly at the end of `stored`.
pub fn stream(codec: u8, stored: &[u8], limit: usize) -> Result<Vec<u8>> {
    if codec != 2 || stored.len() < 8 {
        return Err(bad("unsupported or inconsistent record compression"));
    }
    match lzfse::decode(stored, limit)? {
        (out, used) if used == stored.len() => Ok(out),
        _ => Err(bad("bytes after the end of the metadata stream")),
    }
}

#[inline]
pub(crate) fn load32(src: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([src[at], src[at + 1], src[at + 2], src[at + 3]])
}

#[inline]
pub(crate) fn load64(src: &[u8], at: usize) -> u64 {
    u64::from_le_bytes(src[at..at + 8].try_into().unwrap_or_default())
}

#[inline]
pub(crate) fn common(src: &[u8], a: usize, b: usize, max: usize) -> usize {
    let mut n = 0;
    while n + 8 <= max {
        let x = load64(src, a + n) ^ load64(src, b + n);
        if x != 0 {
            return n + (x.trailing_zeros() / 8) as usize;
        }
        n += 8;
    }
    while n < max && src[a + n] == src[b + n] {
        n += 1;
    }
    n
}

fn lz4_length(out: &mut Vec<u8>, rest: usize) {
    out.resize(out.len() + rest / 255, 255);
    out.push((rest % 255) as u8);
}

fn lz4_sequence(out: &mut Vec<u8>, literals: &[u8], offset: usize, length: usize) {
    let n = literals.len();
    let token = if offset > 0 { (length - 4).min(15) } else { 0 };
    out.push((n.min(15) << 4 | token) as u8);
    if n >= 15 {
        lz4_length(out, n - 15);
    }
    out.extend_from_slice(literals);
    if offset > 0 {
        out.extend_from_slice(&[offset as u8, (offset >> 8) as u8]);
        if length - 4 >= 15 {
            lz4_length(out, length - 19);
        }
    }
}

pub fn lz4_encode(src: &[u8]) -> Vec<u8> {
    let n = src.len();
    let mut out = Vec::with_capacity(n + n / 255 + 16);
    let mut table = [usize::MAX; 4096];
    let mut anchor = 0;
    let mut i = 0;
    while i + 13 <= n {
        let v = load32(src, i);
        let h = (v.wrapping_mul(2_654_435_761) >> 20) as usize;
        let c = std::mem::replace(&mut table[h], i);
        if c != usize::MAX && i - c <= 65535 && load32(src, c) == v {
            let m = 4 + common(src, c + 4, i + 4, n - 9 - i);
            lz4_sequence(&mut out, &src[anchor..i], i - c, m);
            i += m;
            anchor = i;
        } else {
            i += 1;
        }
    }
    lz4_sequence(&mut out, &src[anchor..], 0, 0);
    out
}

#[cfg(test)]
pub(crate) fn samples() -> Vec<Vec<u8>> {
    let mut seed = 0x2545_f491_4f6c_dd1du64;
    let mut random = move || {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        seed
    };
    let mut list: Vec<Vec<u8>> = (0..40).map(|n| vec![7; n]).collect();
    for n in [
        13, 14, 19, 20, 100, 271, 300, 1000, 4095, 4096, 5000, 70_000, 300_000,
    ] {
        list.push((0..n).map(|_| random() as u8).collect());
        list.push((0..n).map(|_| (random() % 3) as u8).collect());
        list.push((0..n).map(|i| (i / 7 % 5) as u8).collect());
        list.push((0..n).map(|i| [0, 0, 3, 9][i % 4]).collect());
    }
    list.push(include_bytes!("../../../interop/vectors/contents-many.original.vmaxb").to_vec());
    list
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lz4_round_trips() {
        for src in samples() {
            let encoded = lz4_encode(&src);
            assert_eq!(lz4(&encoded, src.len()).unwrap(), src, "{}", src.len());
        }
        assert_eq!(lz4_encode(b""), [0]);
        assert_eq!(lz4_encode(&[1; 20]), [0x1a, 1, 1, 0, 0x50, 1, 1, 1, 1, 1]);
    }

    #[test]
    fn lz4_blocks() {
        assert_eq!(lz4(&[0x20, 2, 9], 2).unwrap(), [2, 9]);
        assert_eq!(
            lz4(&[0x11, 7, 1, 0, 0x10, 8], 7).unwrap(),
            [7, 7, 7, 7, 7, 7, 8]
        );
        assert!(lz4(&[0x10, 2, 5, 0], 6).is_err());
        assert!(lz4(&[0x20, 2, 9], 3).is_err());
        assert!(lz4(&[0x30, 2, 9], 3).is_err());
    }
}
