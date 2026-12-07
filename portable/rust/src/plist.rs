//! Apple binary property lists (`bplist00`).
use crate::bad;
use std::io::Result;

pub const MAGIC: &[u8] = b"bplist00";
const MAX_DEPTH: usize = 512;

#[derive(Debug, Clone, PartialEq)]
pub enum Value {
    Null,
    Fill,
    Bool(bool),
    /// 1-, 2- and 4-byte integers are unsigned, 8-byte integers signed, and a
    /// 16-byte integer keeps its low 64 bits as an unsigned value.
    Int(i128),
    Real32(f32),
    Real64(f64),
    /// Seconds since 1 January 2001.
    Date(f64),
    Data(Vec<u8>),
    String(String),
    Uid(u64),
    Array(Vec<Value>),
    Dict(Vec<(String, Value)>),
}

impl Value {
    pub fn get(&self, key: &str) -> Option<&Value> {
        match self {
            Value::Dict(pairs) => pairs.iter().find(|(k, _)| k == key).map(|(_, v)| v),
            _ => None,
        }
    }

    pub fn as_dict(&self) -> Option<&[(String, Value)]> {
        match self {
            Value::Dict(pairs) => Some(pairs),
            _ => None,
        }
    }

    pub fn as_array(&self) -> Option<&[Value]> {
        match self {
            Value::Array(items) => Some(items),
            _ => None,
        }
    }

    pub fn as_data(&self) -> Option<&[u8]> {
        match self {
            Value::Data(bytes) => Some(bytes),
            _ => None,
        }
    }

    pub fn as_str(&self) -> Option<&str> {
        match self {
            Value::String(s) => Some(s),
            _ => None,
        }
    }

    /// The number as a double: integers, both real widths and booleans as 0 or 1.
    pub fn as_f64(&self) -> Option<f64> {
        match *self {
            Value::Int(i) => Some(i as f64),
            Value::Real32(f) => Some(f64::from(f)),
            Value::Real64(d) => Some(d),
            Value::Bool(b) => Some(f64::from(u8::from(b))),
            _ => None,
        }
    }

    /// Foundation's `NSNumber.intValue`: integers keep their low 64 bits,
    /// reals truncate toward zero, booleans are 0 or 1.
    pub fn int_value(&self) -> Option<i64> {
        match *self {
            Value::Int(i) => Some(i as i64),
            Value::Bool(b) => Some(i64::from(b)),
            _ => self.as_f64().map(|d| d as i64),
        }
    }

    /// An integer that a number represents exactly (`Int(exactly: NSNumber)`).
    pub fn exact_int(&self) -> Option<i64> {
        match *self {
            Value::Int(i) => i64::try_from(i).ok(),
            Value::Bool(b) => Some(i64::from(b)),
            _ => {
                let d = self.as_f64()?;
                let limit = 2f64.powi(63);
                (d.fract() == 0.0 && (-limit..limit).contains(&d)).then_some(d as i64)
            }
        }
    }

    /// A boolean, or a number equal to 0 or 1 (`as? Bool` on an `NSNumber`).
    pub fn exact_bool(&self) -> Option<bool> {
        match self {
            Value::Bool(b) => Some(*b),
            _ => match self.as_f64()? {
                0.0 => Some(false),
                1.0 => Some(true),
                _ => None,
            },
        }
    }

    fn is_number(&self) -> bool {
        matches!(
            self,
            Value::Int(_) | Value::Real32(_) | Value::Real64(_) | Value::Bool(_)
        )
    }

    /// `as? [NSNumber]`: an array of numbers.
    pub fn numbers(&self) -> Option<&[Value]> {
        self.as_array().filter(|a| a.iter().all(Value::is_number))
    }
}

struct Parser<'a> {
    bytes: &'a [u8],
    offsets: Vec<usize>,
    ref_size: usize,
    active: Vec<bool>,
    budget: usize,
}

fn be(bytes: &[u8]) -> u64 {
    bytes.iter().fold(0, |v, &b| v << 8 | u64::from(b))
}

/// Parse a binary property list. Shared objects expand into copies; the total
/// is capped so that a small file cannot expand without bound.
pub fn parse(bytes: &[u8]) -> Result<Value> {
    if !bytes.starts_with(MAGIC) || bytes.len() < MAGIC.len() + 32 {
        return Err(bad("not a binary property list"));
    }
    let trailer = &bytes[bytes.len() - 32..];
    let offset_size = usize::from(trailer[6]);
    let ref_size = usize::from(trailer[7]);
    let count = be(&trailer[8..16]);
    let top = be(&trailer[16..24]);
    let table = be(&trailer[24..32]);
    let body_end = (bytes.len() - 32) as u64;
    if !(1..=8).contains(&offset_size)
        || !(1..=8).contains(&ref_size)
        || count == 0
        || top >= count
        || table < MAGIC.len() as u64
        || table > body_end
        || count > (body_end - table) / offset_size as u64
    {
        return Err(bad("invalid property list trailer"));
    }
    let table = table as usize;
    let offsets = (0..count as usize)
        .map(|i| {
            let at = table + i * offset_size;
            match be(&bytes[at..at + offset_size]) {
                o if o >= MAGIC.len() as u64 && o < table as u64 => Ok(o as usize),
                _ => Err(bad("property list offset out of range")),
            }
        })
        .collect::<Result<Vec<_>>>()?;
    let mut parser = Parser {
        bytes: &bytes[..table],
        active: vec![false; offsets.len()],
        offsets,
        ref_size,
        budget: (1 << 20) + 16 * bytes.len(),
    };
    parser.object(top as usize, 0)
}

impl Parser<'_> {
    fn take(&self, at: usize, n: usize) -> Result<&[u8]> {
        self.bytes
            .get(at..at.saturating_add(n))
            .ok_or_else(|| bad("truncated property list object"))
    }

    fn length(&self, marker: u8, at: &mut usize) -> Result<usize> {
        if marker & 15 != 15 {
            return Ok(usize::from(marker & 15));
        }
        let head = self.take(*at, 1)?[0];
        if head >> 4 != 1 || head & 15 > 3 {
            return Err(bad("invalid property list length"));
        }
        let width = 1usize << (head & 15);
        let n = be(self.take(*at + 1, width)?);
        *at += 1 + width;
        usize::try_from(n)
            .ok()
            .filter(|&n| n <= self.bytes.len())
            .ok_or_else(|| bad("property list length out of range"))
    }

    fn refs(&self, at: usize, n: usize) -> Result<Vec<usize>> {
        let raw = self.take(at, n.saturating_mul(self.ref_size))?;
        Ok(raw
            .chunks_exact(self.ref_size)
            .map(|r| be(r) as usize)
            .collect())
    }

    fn object(&mut self, index: usize, depth: usize) -> Result<Value> {
        if depth > MAX_DEPTH || index >= self.offsets.len() || self.active[index] {
            return Err(bad(
                "property list reference cycle, depth or index out of range",
            ));
        }
        if self.budget == 0 {
            return Err(bad("property list expands beyond the limit"));
        }
        self.budget -= 1;
        let mut at = self.offsets[index];
        let marker = self.take(at, 1)?[0];
        at += 1;
        let value = match marker >> 4 {
            0 => match marker {
                0x00 => Value::Null,
                0x08 => Value::Bool(false),
                0x09 => Value::Bool(true),
                0x0f => Value::Fill,
                _ => return Err(bad("unsupported property list marker")),
            },
            1 => {
                let raw = self.take(at, 1 << (marker & 15).min(5))?;
                match marker & 15 {
                    0..=2 => Value::Int(i128::from(be(raw))),
                    3 => Value::Int(i128::from(be(raw) as i64)),
                    4 => Value::Int(i128::from(be(&raw[8..]))),
                    _ => return Err(bad("unsupported property list integer")),
                }
            }
            2 => match marker & 15 {
                2 => Value::Real32(f32::from_bits(be(self.take(at, 4)?) as u32)),
                3 => Value::Real64(f64::from_bits(be(self.take(at, 8)?))),
                _ => return Err(bad("unsupported property list real")),
            },
            3 if marker == 0x33 => Value::Date(f64::from_bits(be(self.take(at, 8)?))),
            4 => {
                let n = self.length(marker, &mut at)?;
                Value::Data(self.take(at, n)?.to_vec())
            }
            5 => {
                let n = self.length(marker, &mut at)?;
                let raw = self.take(at, n)?;
                if !raw.is_ascii() {
                    return Err(bad("non-ASCII byte in a property list ASCII string"));
                }
                Value::String(String::from_utf8_lossy(raw).into_owned())
            }
            6 => {
                let n = self.length(marker, &mut at)?;
                let raw = self.take(at, n.saturating_mul(2))?;
                let units: Vec<u16> = raw
                    .as_chunks::<2>()
                    .0
                    .iter()
                    .map(|u| u16::from_be_bytes(*u))
                    .collect();
                Value::String(String::from_utf16_lossy(&units))
            }
            8 => Value::Uid(be(self.take(at, usize::from(marker & 15) + 1)?)),
            0xa => {
                let n = self.length(marker, &mut at)?;
                let refs = self.refs(at, n)?;
                self.active[index] = true;
                let items = refs
                    .into_iter()
                    .map(|r| self.object(r, depth + 1))
                    .collect::<Result<Vec<_>>>();
                self.active[index] = false;
                Value::Array(items?)
            }
            0xd => {
                let n = self.length(marker, &mut at)?;
                let keys = self.refs(at, n)?;
                let values = self.refs(at + n * self.ref_size, n)?;
                self.active[index] = true;
                let pairs = self.pairs(keys, values, depth);
                self.active[index] = false;
                Value::Dict(pairs?)
            }
            _ => return Err(bad("unsupported property list marker")),
        };
        Ok(value)
    }

    fn pairs(
        &mut self,
        keys: Vec<usize>,
        values: Vec<usize>,
        depth: usize,
    ) -> Result<Vec<(String, Value)>> {
        let mut pairs: Vec<(String, Value)> = Vec::with_capacity(keys.len());
        for (k, v) in keys.into_iter().zip(values) {
            let Value::String(key) = self.object(k, depth + 1)? else {
                return Err(bad("property list dictionary key is not a string"));
            };
            if pairs.iter().any(|(existing, _)| *existing == key) {
                return Err(bad("duplicate property list dictionary key"));
            }
            let value = self.object(v, depth + 1)?;
            pairs.push((key, value));
        }
        Ok(pairs)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn plist(objects: &[&[u8]], top: u8) -> Vec<u8> {
        let mut out = MAGIC.to_vec();
        let mut offsets = Vec::new();
        for o in objects {
            offsets.push(out.len() as u8);
            out.extend_from_slice(o);
        }
        let table = out.len() as u64;
        out.extend_from_slice(&offsets);
        out.extend_from_slice(&[0, 0, 0, 0, 0, 0, 1, 1]);
        out.extend_from_slice(&(objects.len() as u64).to_be_bytes());
        out.extend_from_slice(&u64::from(top).to_be_bytes());
        out.extend_from_slice(&table.to_be_bytes());
        out
    }

    #[test]
    fn values_cycles_and_duplicates() {
        let bytes = plist(
            &[
                &[0xd2, 1, 2, 3, 4],
                b"\x51a",
                b"\x61\x00b",
                &[0x22, 0x3f, 0xc0, 0, 0],
                &[0x13, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe],
            ],
            0,
        );
        let v = parse(&bytes).unwrap();
        assert_eq!(v.get("a"), Some(&Value::Real32(1.5)));
        assert_eq!(v.get("b"), Some(&Value::Int(-2)));
        assert!(parse(&plist(&[&[0xa1, 0]], 0)).is_err());
        assert!(parse(&plist(&[&[0xd2, 1, 1, 2, 2], b"\x51a", &[0x09]], 0)).is_err());
        let mut bomb: Vec<Vec<u8>> = (0..40u8).map(|i| vec![0xa2, i + 1, i + 1]).collect();
        bomb.push(vec![0x09]);
        let refs: Vec<&[u8]> = bomb.iter().map(Vec::as_slice).collect();
        assert!(parse(&plist(&refs, 0)).is_err());
        for n in 0..bytes.len() {
            let _ = parse(&bytes[..n]);
        }
    }
}
