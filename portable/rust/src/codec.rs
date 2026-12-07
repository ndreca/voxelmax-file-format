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

#[cfg(test)]
mod tests {
    use super::*;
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
