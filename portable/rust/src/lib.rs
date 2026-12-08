//! Read Voxel Max `.vmax` scenes: object files in both encodings ([`object`]),
//! scene packages with palettes and animations ([`scene`]), and the summaries
//! the interop harnesses compare ([`summary`]).
//!
//! The functions at the crate root handle the compact object-file framing
//! alone (SPEC.md §4). Stored payloads borrow the input. Codec 0 is raw, 1 raw
//! LZ4 and 2 LZFSE. This layer does not inflate them.
use std::io::{Error, ErrorKind, Result};

pub mod cbor;
pub mod codec;
pub mod hash;
pub mod lzfse;
pub mod object;
pub mod plist;
pub mod scene;
pub mod summary;
pub mod write;

pub use object::{
    read_contents, read_history, read_history_with_max_decoded, Contents, Kind, Snapshot,
};
pub use scene::Scene;
pub use write::{convert, convert_scene, Encoding};

const MAGIC: &[u8] = b"VXC\x1a";
const LIMIT: usize = 1 << 30;

fn bad(reason: impl Into<String>) -> Error {
    Error::new(ErrorKind::InvalidData, reason.into())
}
fn crc(payload: &[u8], header: &[u8]) -> u32 {
    hash::crc32c(header, hash::crc32c(payload, 0))
}
fn length(bytes: &[u8], i: &mut usize) -> Result<usize> {
    let mut v = 0u64;
    for shift in (0..35).step_by(7) {
        let b = *bytes.get(*i).ok_or_else(|| bad("missing length"))?;
        *i += 1;
        v |= u64::from(b & 127) << shift;
        if v > LIMIT as u64 {
            return Err(bad("length limit"));
        }
        if b & 128 == 0 {
            return Ok(v as usize);
        }
    }
    Err(bad("unterminated length"))
}
fn put_length(out: &mut Vec<u8>, mut v: usize) {
    while v >= 128 {
        out.push((v as u8 & 127) | 128);
        v >>= 7;
    }
    out.push(v as u8);
}
#[derive(Debug, PartialEq, Clone)]
pub struct Record<'a> {
    pub record_type: u8,
    pub codec: u8,
    /// Absent only for final LZFSE-compressed metadata.
    pub decoded_size: Option<usize>,
    pub stored: &'a [u8],
}
#[derive(Debug, PartialEq)]
pub struct ObjectFile<'a> {
    pub kind: u8,
    pub records: Vec<Record<'a>>,
}

fn check_set(file: &ObjectFile<'_>) -> Result<()> {
    let count = |code| {
        file.records
            .iter()
            .filter(|r| r.record_type == code)
            .count()
    };
    if file.records.is_empty()
        || !matches!(file.kind, 2 | 3)
        || count(1) != usize::from(file.kind == 2)
        || count(2) > 1
        || count(4) + count(5) > 1
        || (count(3) + count(4) + count(5) > 0 && count(2) != 1)
        || (count(0) > 0
            && (file.kind != 3
                || file.records.len() != 1
                || file.records[0].codec != 0
                || !file.records[0].stored.is_empty()))
    {
        return Err(bad("invalid record set"));
    }
    Ok(())
}
/// Verify record bounds, types and checksums. The object model is a separate layer.
pub fn read(bytes: &[u8]) -> Result<ObjectFile<'_>> {
    if !bytes.starts_with(MAGIC) {
        return Err(bad(
            "not a compact object file; decode the original encoding with the apple-codec feature",
        ));
    }
    if bytes.len() < 9 {
        return Err(bad("truncated compact object file"));
    }
    let mut i = 4;
    let mut file = ObjectFile {
        kind: bytes[4] >> 6,
        records: Vec::new(),
    };
    loop {
        let start = i;
        let tag = *bytes.get(i).ok_or_else(|| bad("missing tag"))?;
        i += 1;
        let more = tag & 32 != 0;
        let codec = (tag >> 3) & 3;
        let record_type = tag & 7;
        if tag >> 6 != file.kind || codec > 2 || record_type > 5 {
            return Err(bad("unknown tag"));
        }
        let stored_len = if more {
            Some(length(bytes, &mut i)?)
        } else {
            None
        };
        let mut decoded_size = None;
        if codec != 0 && (more || record_type != 1) {
            decoded_size = Some(length(bytes, &mut i)?);
        } else if codec == 1 {
            return Err(bad("final compressed META requires LZFSE"));
        }
        let room = bytes
            .len()
            .checked_sub(i + 4)
            .ok_or_else(|| bad("short record"))?;
        let n = stored_len.unwrap_or(room);
        if n > room || n > LIMIT {
            return Err(bad("stored length"));
        }
        let stored = &bytes[i..i + n];
        if crc(stored, &bytes[start..i]).to_le_bytes() != bytes[i + n..i + n + 4] {
            return Err(bad("checksum"));
        }
        if codec == 0 {
            decoded_size = Some(n);
        }
        file.records.push(Record {
            record_type,
            codec,
            decoded_size,
            stored,
        });
        i += n + 4;
        if !more {
            break;
        }
    }
    check_set(&file)?;
    Ok(file)
}
/// Write canonical length fields and recompute CRCs; payloads are already encoded.
pub fn write(file: &ObjectFile<'_>) -> Result<Vec<u8>> {
    check_set(file)?;
    let mut out = MAGIC.to_vec();
    for (i, r) in file.records.iter().enumerate() {
        let more = i + 1 < file.records.len();
        if r.record_type > 5 || r.codec > 2 || r.stored.len() > LIMIT {
            return Err(bad("invalid record"));
        }
        let mut h = vec![file.kind << 6 | u8::from(more) << 5 | r.codec << 3 | r.record_type];
        if more {
            put_length(&mut h, r.stored.len());
        }
        if r.codec != 0 && (more || r.record_type != 1) {
            put_length(
                &mut h,
                r.decoded_size
                    .filter(|&n| n <= LIMIT)
                    .ok_or_else(|| bad("decoded length"))?,
            );
        } else if r.codec == 1 {
            return Err(bad("final compressed META requires LZFSE"));
        } else if r.codec == 0 && r.decoded_size != Some(r.stored.len()) {
            return Err(bad("raw length"));
        }
        out.extend_from_slice(&h);
        out.extend_from_slice(r.stored);
        out.extend_from_slice(&crc(r.stored, &h).to_le_bytes());
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn empty_history_and_damage() {
        let bytes = b"VXC\x1a\xc0\x95\x75\xf0\x91";
        assert_eq!(write(&read(bytes).unwrap()).unwrap(), bytes);
        for n in 0..bytes.len() {
            assert!(read(&bytes[..n]).is_err());
        }
        let mut damaged = bytes.to_vec();
        damaged[5] ^= 1;
        assert!(read(&damaged).is_err());
    }
}

/// Optional Apple reference codec. Build VXSceneBridge first and make its
/// library directory available to the linker and the executable.
#[cfg(all(feature = "apple-codec", target_vendor = "apple"))]
pub mod apple {
    use std::{io, ptr, slice};
    #[repr(u32)]
    pub enum Kind {
        Contents = 2,
        History = 3,
    }
    #[repr(u32)]
    pub enum Encoding {
        Original = 1,
        Compact = 2,
        BinaryPlist = 3,
    }
    #[link(name = "VXSceneBridge")]
    extern "C" {
        fn vmax_convert(
            kind: u32,
            output: u32,
            input: *const u8,
            length: usize,
            out: *mut *mut u8,
            out_length: *mut usize,
        ) -> i32;
        fn vmax_release(out: *mut u8);
    }
    pub fn convert(input: &[u8], kind: Kind, output: Encoding) -> io::Result<Vec<u8>> {
        let mut p = ptr::null_mut();
        let mut len = 0;
        // The input slice lives through the call; the bridge returns its own allocation.
        let status = unsafe {
            vmax_convert(
                kind as u32,
                output as u32,
                input.as_ptr(),
                input.len(),
                &mut p,
                &mut len,
            )
        };
        if status != 0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "conversion failed",
            ));
        }
        // Success promises len initialized bytes owned by the bridge.
        let bytes = unsafe { slice::from_raw_parts(p, len).to_vec() };
        unsafe {
            vmax_release(p);
        }
        Ok(bytes)
    }
}
