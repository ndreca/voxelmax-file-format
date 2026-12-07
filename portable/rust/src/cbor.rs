//! CBOR for the SIDX extension tail and SMSK (SPEC §8), following the
//! reference decoder in Sources/VXSceneFormat/CBOR.swift and its canonical encoder.
use crate::bad;
use std::collections::HashSet;
use std::io::Result;

/// The deepest level a value may occupy; the top value is at depth 0.
pub const MAX_DEPTH: usize = 100;

#[derive(Debug, Clone)]
pub enum Cbor {
    Unsigned(u64),
    Negative(u64),
    Bytes(Vec<u8>),
    Text(String),
    Array(Vec<Cbor>),
    Map(Vec<(Cbor, Cbor)>),
    Tagged(u64, Box<Cbor>),
    Simple(u8),
    Bool(bool),
    Null,
    Undefined,
    Float(f64),
}

/// Equality as the reference compares values: floats numerically and maps
/// regardless of key order.
impl PartialEq for Cbor {
    fn eq(&self, other: &Self) -> bool {
        use Cbor::*;
        match (self, other) {
            (Unsigned(a), Unsigned(b)) | (Negative(a), Negative(b)) => a == b,
            (Tagged(t, a), Tagged(u, b)) => t == u && a == b,
            (Bytes(a), Bytes(b)) => a == b,
            (Text(a), Text(b)) => a == b,
            (Array(a), Array(b)) => a == b,
            (Map(a), Map(b)) => {
                a.len() == b.len() && a.iter().all(|(k, v)| lookup(b, k) == Some(v))
            }
            (Simple(a), Simple(b)) => a == b,
            (Bool(a), Bool(b)) => a == b,
            (Null, Null) | (Undefined, Undefined) => true,
            (Float(a), Float(b)) => a == b,
            _ => false,
        }
    }
}

pub fn lookup<'a>(map: &'a [(Cbor, Cbor)], key: &Cbor) -> Option<&'a Cbor> {
    map.iter().find(|(k, _)| k == key).map(|(_, v)| v)
}

/// Records a map key, compared by its canonical encoding so that the same
/// value written in different widths repeats; an error when it does.
pub fn new_key(seen: &mut HashSet<Vec<u8>>, key: &Cbor) -> Result<()> {
    let mut bytes = Vec::new();
    encode(key, &mut bytes);
    if seen.insert(bytes) {
        Ok(())
    } else {
        Err(bad("duplicate CBOR map key"))
    }
}

pub struct Reader<'a> {
    pub bytes: &'a [u8],
    pub at: usize,
}

impl<'a> Reader<'a> {
    pub fn new(bytes: &'a [u8]) -> Self {
        Reader { bytes, at: 0 }
    }

    pub fn remaining(&self) -> usize {
        self.bytes.len() - self.at
    }

    pub fn u8(&mut self) -> Result<u8> {
        let b = *self
            .bytes
            .get(self.at)
            .ok_or_else(|| bad("truncated CBOR"))?;
        self.at += 1;
        Ok(b)
    }

    fn take(&mut self, n: usize) -> Result<&'a [u8]> {
        if n > self.remaining() {
            return Err(bad("truncated CBOR"));
        }
        self.at += n;
        Ok(&self.bytes[self.at - n..self.at])
    }

    pub fn peek_break(&self) -> bool {
        self.bytes.get(self.at) == Some(&0xff)
    }

    /// The head argument; `None` for indefinite length.
    pub fn argument(&mut self, info: u8) -> Result<Option<u64>> {
        let n = match info {
            0..=23 => return Ok(Some(u64::from(info))),
            24 => 1,
            25 => 2,
            26 => 4,
            27 => 8,
            31 => return Ok(None),
            _ => return Err(bad("reserved CBOR additional information")),
        };
        Ok(Some(
            self.take(n)?.iter().fold(0, |v, &b| v << 8 | u64::from(b)),
        ))
    }

    pub fn length(&self, n: u64) -> Result<usize> {
        usize::try_from(n)
            .ok()
            .filter(|&n| n <= self.remaining())
            .ok_or_else(|| bad("CBOR length exceeds the data"))
    }

    /// Run `body` once per item of a definite or indefinite container.
    pub fn items(&mut self, info: u8, mut body: impl FnMut(&mut Self) -> Result<()>) -> Result<()> {
        match self.argument(info)? {
            Some(n) => {
                for _ in 0..self.length(n)? {
                    body(self)?;
                }
            }
            None => {
                while !self.peek_break() {
                    body(self)?;
                }
                self.u8()?;
            }
        }
        Ok(())
    }

    pub fn item(&mut self, depth: usize) -> Result<Cbor> {
        if depth > MAX_DEPTH {
            return Err(bad("CBOR nesting too deep"));
        }
        let head = self.u8()?;
        let (major, info) = (head >> 5, head & 31);
        Ok(match major {
            0 | 1 => {
                let n = self
                    .argument(info)?
                    .ok_or_else(|| bad("indefinite CBOR integer"))?;
                if major == 0 {
                    Cbor::Unsigned(n)
                } else {
                    Cbor::Negative(n)
                }
            }
            2 | 3 => {
                let bytes = match self.argument(info)? {
                    Some(n) => {
                        let n = self.length(n)?;
                        self.take(n)?.to_vec()
                    }
                    None => {
                        let mut bytes = Vec::new();
                        while !self.peek_break() {
                            match (major, self.item(depth + 1)?) {
                                (2, Cbor::Bytes(part)) => bytes.extend(part),
                                (3, Cbor::Text(part)) => bytes.extend(part.into_bytes()),
                                _ => return Err(bad("bad indefinite CBOR string chunk")),
                            }
                        }
                        self.u8()?;
                        bytes
                    }
                };
                if major == 2 {
                    Cbor::Bytes(bytes)
                } else {
                    Cbor::Text(
                        String::from_utf8(bytes).map_err(|_| bad("invalid UTF-8 in CBOR text"))?,
                    )
                }
            }
            4 => {
                let mut items = Vec::new();
                self.items(info, |r| {
                    items.push(r.item(depth + 1)?);
                    Ok(())
                })?;
                Cbor::Array(items)
            }
            5 => {
                let mut pairs: Vec<(Cbor, Cbor)> = Vec::new();
                let mut seen = HashSet::new();
                self.items(info, |r| {
                    let key = r.item(depth + 1)?;
                    new_key(&mut seen, &key)?;
                    pairs.push((key, r.item(depth + 1)?));
                    Ok(())
                })?;
                Cbor::Map(pairs)
            }
            6 => {
                let tag = self
                    .argument(info)?
                    .ok_or_else(|| bad("indefinite CBOR tag"))?;
                Cbor::Tagged(tag, Box::new(self.item(depth + 1)?))
            }
            _ => match info {
                20 => Cbor::Bool(false),
                21 => Cbor::Bool(true),
                22 => Cbor::Null,
                23 => Cbor::Undefined,
                24 => Cbor::Simple(self.u8()?),
                25 => Cbor::Float(half_to_f64(self.argument(info)?.unwrap_or(0) as u16)),
                26 => Cbor::Float(f64::from(f32::from_bits(
                    self.argument(info)?.unwrap_or(0) as u32
                ))),
                27 => Cbor::Float(f64::from_bits(self.argument(info)?.unwrap_or(0))),
                0..=19 => Cbor::Simple(info),
                _ => return Err(bad("reserved CBOR simple value or unexpected break")),
            },
        })
    }
}

/// Decode exactly one item with no trailing bytes.
pub fn decode(bytes: &[u8]) -> Result<Cbor> {
    let mut r = Reader::new(bytes);
    let value = r.item(0)?;
    if r.remaining() != 0 {
        return Err(bad("trailing bytes after CBOR item"));
    }
    Ok(value)
}

fn half_to_f64(h: u16) -> f64 {
    let sign = if h & 0x8000 != 0 { -1.0 } else { 1.0 };
    let exp = i32::from((h >> 10) & 0x1f);
    let mant = f64::from(h & 0x3ff);
    match exp {
        0 => sign * mant * 2f64.powi(-24),
        31 if mant == 0.0 => sign * f64::INFINITY,
        31 => f64::NAN,
        _ => sign * (1.0 + mant / 1024.0) * 2f64.powi(exp - 15),
    }
}

pub fn head(major: u8, arg: u64, out: &mut Vec<u8>) {
    let m = major << 5;
    match arg {
        0..=23 => out.push(m | arg as u8),
        24..=0xff => out.extend([m | 24, arg as u8]),
        0x100..=0xffff => {
            out.push(m | 25);
            out.extend((arg as u16).to_be_bytes());
        }
        0x1_0000..=0xffff_ffff => {
            out.push(m | 26);
            out.extend((arg as u32).to_be_bytes());
        }
        _ => {
            out.push(m | 27);
            out.extend(arg.to_be_bytes());
        }
    }
}

fn half_bits(d: f64) -> Option<u16> {
    let f = d as f32;
    if f64::from(f) != d {
        return None;
    }
    let bits = f.to_bits();
    let sign = ((bits >> 16) & 0x8000) as u16;
    let exp = ((bits >> 23) & 0xff) as i32;
    let mant = bits & 0x7f_ffff;
    match exp {
        0xff => (mant == 0).then_some(sign | 0x7c00),
        0 => (mant == 0).then_some(sign),
        _ => {
            let e = exp - 127;
            if !(-24..=15).contains(&e) {
                None
            } else if e >= -14 {
                (mant & 0x1fff == 0).then(|| sign | ((e + 15) as u16) << 10 | (mant >> 13) as u16)
            } else {
                let full = mant | 0x80_0000;
                let shift = (-(e + 1)) as u32;
                (full & ((1 << shift) - 1) == 0).then(|| sign | (full >> shift) as u16)
            }
        }
    }
}

/// Canonical encoding as the reference writes it: shortest heads, map keys
/// sorted by their encoded bytes, and the shortest float that keeps the value.
pub fn encode(value: &Cbor, out: &mut Vec<u8>) {
    match value {
        Cbor::Unsigned(n) => head(0, *n, out),
        Cbor::Negative(n) => head(1, *n, out),
        Cbor::Bytes(b) => {
            head(2, b.len() as u64, out);
            out.extend_from_slice(b);
        }
        Cbor::Text(s) => {
            head(3, s.len() as u64, out);
            out.extend_from_slice(s.as_bytes());
        }
        Cbor::Array(items) => {
            head(4, items.len() as u64, out);
            for item in items {
                encode(item, out);
            }
        }
        Cbor::Map(pairs) => {
            let mut encoded: Vec<(Vec<u8>, &Cbor)> = pairs
                .iter()
                .map(|(k, v)| {
                    let mut key = Vec::new();
                    encode(k, &mut key);
                    (key, v)
                })
                .collect();
            encoded.sort_by(|a, b| a.0.cmp(&b.0));
            head(5, encoded.len() as u64, out);
            for (key, v) in encoded {
                out.extend(key);
                encode(v, out);
            }
        }
        Cbor::Tagged(tag, v) => {
            head(6, *tag, out);
            encode(v, out);
        }
        Cbor::Simple(s) if *s < 24 => out.push(0xe0 | s),
        Cbor::Simple(s) => out.extend([0xf8, *s]),
        Cbor::Bool(b) => out.push(if *b { 0xf5 } else { 0xf4 }),
        Cbor::Null => out.push(0xf6),
        Cbor::Undefined => out.push(0xf7),
        Cbor::Float(d) if d.is_nan() => out.extend([0xf9, 0x7e, 0x00]),
        Cbor::Float(d) => {
            if let Some(h) = half_bits(*d) {
                out.push(0xf9);
                out.extend(h.to_be_bytes());
            } else if f64::from(*d as f32) == *d {
                out.push(0xfa);
                out.extend((*d as f32).to_bits().to_be_bytes());
            } else {
                out.push(0xfb);
                out.extend(d.to_bits().to_be_bytes());
            }
        }
    }
}

pub fn encoded(value: &Cbor) -> Vec<u8> {
    let mut out = Vec::new();
    encode(value, &mut out);
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn round_trips_and_rejections() {
        for hex in [
            "f93800",
            "f94200",
            "f90000",
            "f98000",
            "fa47c35000",
            "fb3ff199999999999a",
            "f90001",
            "f97c00",
            "a2616101616202",
        ] {
            let bytes: Vec<u8> = (0..hex.len())
                .step_by(2)
                .map(|i| u8::from_str_radix(&hex[i..i + 2], 16).unwrap())
                .collect();
            assert_eq!(encoded(&decode(&bytes).unwrap()), bytes, "{hex}");
        }
        assert_eq!(encoded(&Cbor::Float(65504.0)), [0xf9, 0x7b, 0xff]);
        assert_eq!(
            encoded(&Cbor::Float(f64::from(0.1f32))),
            [0xfa, 0x3d, 0xcc, 0xcc, 0xcd]
        );
        assert_eq!(encoded(&Cbor::Float(0.1))[0], 0xfb);
        assert!(decode(&[0xa2, 0x01, 0x00, 0x01, 0x00]).is_err());
        assert!(decode(&[0x00, 0x00]).is_err());
        assert!(decode(&[0x1c]).is_err());
        assert!(decode(&[0x9f, 0x01]).is_err());
        let nested = |levels: usize| {
            let bytes: Vec<u8> = std::iter::repeat_n(0x81, levels).chain([0x00]).collect();
            decode(&bytes)
        };
        assert!(nested(100).is_ok());
        assert!(nested(101).is_err());
        let tagged: Vec<u8> = std::iter::repeat_n(0xc1, 101).chain([0x00]).collect();
        assert!(decode(&tagged).is_err());
        let mut keyed: Vec<u8> = std::iter::repeat_n(0x81, 99).collect();
        keyed.extend([0xa1, 0x80, 0x00]);
        assert!(decode(&keyed).is_ok());
        keyed.insert(99, 0x81);
        assert!(decode(&keyed).is_err());
    }

    #[test]
    fn container_keys_compare_without_panic() {
        assert!(decode(&[0xa2, 0x01, 0x00, 0x18, 0x01, 0x00]).is_err());
        assert!(
            decode(&[0xa2, 0xf9, 0x3c, 0x00, 0x00, 0xfb, 0x3f, 0xf0, 0, 0, 0, 0, 0, 0, 0x00])
                .is_err()
        );
        assert!(decode(&[0xa2, 0x01, 0x00, 0xf9, 0x3c, 0x00, 0x00]).is_ok());
        assert!(decode(&[0xa2, 0x7f, 0x61, 0x61, 0xff, 0x00, 0x61, 0x61, 0x00]).is_err());
        let two = decode(&[0xa2, 0xa0, 0x00, 0x80, 0x01]).unwrap();
        assert_eq!(encoded(&two), [0xa2, 0x80, 0x01, 0xa0, 0x00]);
        assert!(decode(&[0xa2, 0xa1, 0x01, 0x02, 0x00, 0xa1, 0x01, 0x02, 0x01]).is_err());
        assert!(decode(&[0xa2, 0x81, 0x80, 0x00, 0x81, 0x80, 0x01]).is_err());
    }
}
