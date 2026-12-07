//! Apple binary property lists (`bplist00`).
use crate::bad;
use std::collections::HashSet;
use std::io::Result;
use std::ops::{Deref, Range};
use std::sync::Arc;

pub const MAGIC: &[u8] = b"bplist00";
pub const MAX_DEPTH: usize = 100;

#[derive(Debug, Clone, PartialEq)]
pub enum Value {
    Null,
    Bool(bool),
    /// 1-, 2- and 4-byte integers are unsigned, 8-byte integers signed, and a
    /// 16-byte integer keeps its low 64 bits as an unsigned value.
    Int(i128),
    Real32(f32),
    Real64(f64),
    /// Seconds since 1 January 2001.
    Date(f64),
    Data(Bytes),
    String(Arc<str>),
    Uid(u64),
    Array(Vec<Value>),
    Dict(Vec<(Arc<str>, Value)>),
}

/// Bytes that share the buffer they were read from.
#[derive(Clone)]
pub struct Bytes {
    buffer: Arc<Vec<u8>>,
    range: Range<usize>,
}

impl Bytes {
    pub(crate) fn new(buffer: Arc<Vec<u8>>, range: Range<usize>) -> Bytes {
        assert!(range.start <= range.end && range.end <= buffer.len());
        Bytes { buffer, range }
    }
}

impl Deref for Bytes {
    type Target = [u8];
    fn deref(&self) -> &[u8] {
        &self.buffer[self.range.clone()]
    }
}

impl From<Vec<u8>> for Bytes {
    fn from(bytes: Vec<u8>) -> Bytes {
        Bytes {
            range: 0..bytes.len(),
            buffer: Arc::new(bytes),
        }
    }
}

impl PartialEq for Bytes {
    fn eq(&self, other: &Bytes) -> bool {
        **self == **other
    }
}

impl std::fmt::Debug for Bytes {
    fn fmt(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
        (**self).fmt(f)
    }
}

impl Value {
    pub fn get(&self, key: &str) -> Option<&Value> {
        match self {
            Value::Dict(pairs) => pairs.iter().find(|(k, _)| **k == *key).map(|(_, v)| v),
            _ => None,
        }
    }

    pub fn as_dict(&self) -> Option<&[(Arc<str>, Value)]> {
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
    shared: Option<&'a Arc<Vec<u8>>>,
    offsets: Vec<u64>,
    ref_size: usize,
    active: Vec<bool>,
    scalars: Vec<Option<(Value, usize)>>,
    values: usize,
    payload: usize,
}

fn be(bytes: &[u8]) -> u64 {
    bytes.iter().fold(0, |v, &b| v << 8 | u64::from(b))
}

/// Parse a binary property list. Shared objects expand into copies that share
/// their string and data bytes. The expansion (the top value plus every
/// reference, counted each time it is reached) may not hold more values than
/// the property list has bytes, nor more string and data bytes (as stored)
/// than 64 times its length plus 64 MiB, and no value may lie deeper than
/// [`MAX_DEPTH`].
pub fn parse(bytes: &[u8]) -> Result<Value> {
    let (mut parser, top) = parser(bytes, None)?;
    parser.object(top, 0)
}

/// [`parse`] whose data values share `bytes` instead of copying out of it.
pub fn parse_shared(bytes: &Arc<Vec<u8>>) -> Result<Value> {
    let (mut parser, top) = parser(bytes, Some(bytes))?;
    parser.object(top, 0)
}

/// [`parse_shared`] for a property list whose top object must be an array,
/// refused before anything is decoded when it is not.
pub fn parse_array(bytes: &Arc<Vec<u8>>) -> Result<Value> {
    let (mut parser, top) = parser(bytes, Some(bytes))?;
    let at = parser.offsets[top];
    if usize::try_from(at)
        .ok()
        .and_then(|at| parser.bytes.get(at))
        .map(|m| m >> 4)
        != Some(0xA)
    {
        return Err(bad("property list top object is not an array"));
    }
    parser.object(top, 0)
}

fn parser<'a>(bytes: &'a [u8], shared: Option<&'a Arc<Vec<u8>>>) -> Result<(Parser<'a>, usize)> {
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
    let offsets: Vec<u64> = bytes[table..table + count as usize * offset_size]
        .chunks_exact(offset_size)
        .map(be)
        .collect();
    let parser = Parser {
        bytes: &bytes[..table],
        shared,
        active: vec![false; offsets.len()],
        scalars: vec![None; offsets.len()],
        offsets,
        ref_size,
        values: bytes.len(),
        payload: bytes.len().saturating_mul(64).saturating_add(64 << 20),
    };
    Ok((parser, top as usize))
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
        if index >= self.offsets.len() || self.active[index] {
            return Err(bad("property list reference cycle or index out of range"));
        }
        if depth > MAX_DEPTH {
            return Err(bad("property list nested too deeply"));
        }
        if self.values == 0 {
            return Err(bad(
                "property list expands to more values than it has bytes",
            ));
        }
        self.values -= 1;
        let (value, payload) = match &self.scalars[index] {
            Some(scalar) => scalar.clone(),
            None => {
                let decoded = self.decode(index, depth)?;
                if !matches!(decoded.0, Value::Array(_) | Value::Dict(_)) {
                    self.scalars[index] = Some(decoded.clone());
                }
                decoded
            }
        };
        self.payload = self.payload.checked_sub(payload).ok_or_else(|| {
            bad("property list strings and data expand past 64 times its size plus 64 MiB")
        })?;
        Ok(value)
    }

    /// The value and, for a string or data, the bytes it is stored in.
    fn decode(&mut self, index: usize, depth: usize) -> Result<(Value, usize)> {
        let mut at = usize::try_from(self.offsets[index])
            .ok()
            .filter(|&at| at >= MAGIC.len() && at < self.bytes.len())
            .ok_or_else(|| bad("property list offset out of range"))?;
        let marker = self.take(at, 1)?[0];
        at += 1;
        let value = match marker >> 4 {
            0 => match marker {
                0x00 => Value::Null,
                0x08 => Value::Bool(false),
                0x09 => Value::Bool(true),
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
                let data = self.take(at, n)?;
                let data = match self.shared {
                    Some(buffer) => Bytes::new(buffer.clone(), at..at + n),
                    None => data.to_vec().into(),
                };
                return Ok((Value::Data(data), n));
            }
            5 => {
                let n = self.length(marker, &mut at)?;
                let raw = self.take(at, n)?;
                if !raw.is_ascii() {
                    return Err(bad("non-ASCII byte in a property list ASCII string"));
                }
                return Ok((Value::String(String::from_utf8_lossy(raw).into()), n));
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
                return Ok((
                    Value::String(String::from_utf16_lossy(&units).into()),
                    raw.len(),
                ));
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
                let pairs = self.pairs(keys, values, depth + 1);
                self.active[index] = false;
                Value::Dict(pairs?)
            }
            _ => return Err(bad("unsupported property list marker")),
        };
        Ok((value, 0))
    }

    fn pairs(
        &mut self,
        keys: Vec<usize>,
        values: Vec<usize>,
        depth: usize,
    ) -> Result<Vec<(Arc<str>, Value)>> {
        let mut pairs = Vec::with_capacity(keys.len());
        let mut seen = HashSet::with_capacity(keys.len());
        for (k, v) in keys.into_iter().zip(values) {
            let Value::String(key) = self.object(k, depth)? else {
                return Err(bad("property list dictionary key is not a string"));
            };
            if !seen.insert(key.clone()) {
                return Err(bad("duplicate property list dictionary key"));
            }
            pairs.push((key, self.object(v, depth)?));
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
        for n in 0..bytes.len() {
            let _ = parse(&bytes[..n]);
        }
        assert!(parse_array(&Arc::new(bytes)).is_err());
        assert_eq!(
            parse_array(&Arc::new(plist(&[&[0xa1, 1], &[0x09]], 0))).unwrap(),
            Value::Array(vec![Value::Bool(true)])
        );
    }

    #[test]
    fn shared_data_values_borrow_the_buffer() {
        let buffer = Arc::new(plist(&[&[0xa1, 1], b"\x43abc"], 0));
        let Value::Array(items) = parse_shared(&buffer).unwrap() else {
            panic!("not an array");
        };
        let Value::Data(data) = &items[0] else {
            panic!("not data");
        };
        assert_eq!(&data[..], b"abc");
        assert!(buffer.as_ptr_range().contains(&data.as_ptr()));
        assert_eq!(parse(&buffer).unwrap(), Value::Array(items.clone()));
    }

    fn objects(list: &[Vec<u8>]) -> Vec<u8> {
        let refs: Vec<&[u8]> = list.iter().map(Vec::as_slice).collect();
        plist(&refs, 0)
    }

    #[test]
    fn shared_objects_expand_within_the_file_length() {
        let mut bomb: Vec<Vec<u8>> = (0..30u8).map(|k| vec![0xa2, k + 1, k + 1]).collect();
        bomb.push(vec![0x10, 7]);
        let started = std::time::Instant::now();
        assert!(parse(&objects(&bomb)).is_err());
        assert!(started.elapsed() < std::time::Duration::from_secs(1));
        let shared = objects(&[vec![0xa3, 1, 1, 1], vec![0xa2, 2, 2], vec![0x09]]);
        let item = Value::Array(vec![Value::Bool(true); 2]);
        assert_eq!(parse(&shared).unwrap(), Value::Array(vec![item; 3]));
        let mut text = vec![0x5f, 0x11, 0x01, 0x00];
        text.extend([b'x'; 256]);
        let mut wide = vec![0xaf, 0x10, 200];
        wide.extend([1; 200]);
        let Value::Array(items) = parse(&objects(&[wide, text])).unwrap() else {
            panic!()
        };
        let Value::String(first) = &items[0] else {
            panic!()
        };
        assert!(items
            .iter()
            .all(|i| matches!(i, Value::String(s) if Arc::ptr_eq(s, first))));
    }

    #[test]
    fn strings_and_data_expand_within_64_times_the_length_plus_64_mib() {
        let shared = |count: u32| {
            let mut objects: Vec<u8> = b"bplist00".to_vec();
            let mut offsets = vec![objects.len() as u32];
            objects.extend([0xaf, 0x12]);
            objects.extend(count.to_be_bytes());
            objects.extend(std::iter::repeat_n([0, 1], count as usize).flatten());
            offsets.push(objects.len() as u32);
            objects.extend([0x6f, 0x12]);
            objects.extend((1u32 << 15).to_be_bytes());
            objects.extend([0, b'x'].repeat(1 << 15));
            let table = objects.len() as u64;
            objects.extend(offsets.iter().flat_map(|o| o.to_be_bytes()));
            objects.extend([0, 0, 0, 0, 0, 0, 4, 2]);
            objects.extend([2u64, 0, table].iter().flat_map(|v| v.to_be_bytes()));
            parse(&objects)
        };
        assert!(shared(1080).is_ok());
        let error = shared(1200).unwrap_err().to_string();
        assert!(error.contains("64 MiB"), "{error}");
        assert!(parse(&plist(&[&[0x0f]], 0)).is_err());
    }

    #[test]
    fn nesting_stops_at_depth_100() {
        let chain = |levels: u8| {
            let mut list: Vec<Vec<u8>> = (0..levels).map(|k| vec![0xa1, k + 1]).collect();
            list.push(vec![0x09]);
            objects(&list)
        };
        assert!(parse(&chain(100)).is_ok());
        assert!(parse(&chain(101)).is_err());
        let reused = |top: Vec<u8>| {
            let mut list = vec![top];
            list.extend((1..51u8).map(|k| vec![0xa1, k + 1]));
            list.push(vec![0xa1, 52]);
            list.extend((52..101u8).map(|k| vec![0xa1, k + 1]));
            list.push(vec![0x09]);
            parse(&objects(&list))
        };
        assert!(reused(vec![0xa1, 52]).is_ok());
        assert!(reused(vec![0xa2, 52, 1]).is_err());
    }
}
