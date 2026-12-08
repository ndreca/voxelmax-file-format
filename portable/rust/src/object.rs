//! Object contents (`.vmaxb`) and active snapshot history (`.vmaxhvsb`):
//! the compact record framing, the earlier VXC fixed headers and the original
//! LZFSE-compressed property list (SPEC §2–§11). Sources/VXSceneFormat is the
//! reference for every check here.
use crate::cbor::{self, lookup, Cbor, Reader};
use crate::hash::crc32c;
use crate::plist::{self, Value};
use crate::{bad, codec, lzfse};
use std::borrow::Cow;
use std::cell::Cell;
use std::collections::{HashMap, HashSet};
use std::io::{Error, ErrorKind, Result};
use std::ops::Range;
use std::sync::Arc;

const MAGIC: &[u8] = b"VXC\x1a";
pub const VOXELS_PER_CHUNK: usize = 32 * 32 * 32;
const DESCRIPTOR: usize = 26;
const RUN_LIMIT: usize = 1 << 20;
const META: u8 = 1;
const SIDX: u8 = 2;
const SDAT: u8 = 3;
const SMSK: u8 = 4;
const MASK: u8 = 5;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Contents,
    History,
}

#[derive(Debug, Clone, PartialEq)]
pub enum Voxels {
    /// Mode 0: no voxel buffer.
    Absent,
    /// Mode 3: a present, empty buffer.
    Empty { first: u16 },
    /// Interleaved layer and colour bytes for local indexes `first..`,
    /// shared between snapshots that use the same stored bytes.
    Span { first: u16, bytes: plist::Bytes },
}

#[derive(Debug, Clone, PartialEq)]
pub enum Mask {
    Absent,
    Empty,
    /// 256 bytes of layer bits by palette slot.
    Bytes(Vec<u8>),
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Region {
    pub min: [i64; 3],
    pub max: [i64; 3],
    pub flat: bool,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Stats {
    pub count: i64,
    pub selected_count: i64,
    pub extent_order: i64,
    pub min: [i64; 4],
    pub max: [i64; 4],
    pub selected_min: [i64; 4],
    pub selected_max: [i64; 4],
    /// Effective values: equal to `min` and `max` when not stored.
    pub extent_min: [i64; 4],
    pub extent_max: [i64; 4],
    pub extent_region: Option<Region>,
    pub position_sum: Option<[i64; 3]>,
    pub extent_count: Option<i64>,
    pub selected_position_sum: Option<[i64; 3]>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Snapshot {
    pub session: i64,
    pub chunk: i64,
    pub snapshot_type: i64,
    pub voxels: Voxels,
    pub stats: Stats,
    pub occupied: Mask,
    pub deselected: Mask,
    /// The snapshot's CBOR map from the SIDX extension tail; for the original
    /// encoding, the difference between the generated and the stored entry.
    pub extras: Option<Extras>,
}

/// The bytes of [`Snapshot::extras`], sharing the SIDX record they were read from.
pub type Extras = plist::Bytes;

#[derive(Debug, Clone, PartialEq)]
pub struct Contents {
    /// The object metadata dictionary; `snapshots` is empty when the object
    /// version is 4 or more.
    pub metadata: Value,
    pub snapshots: Vec<Snapshot>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub struct Voxel {
    pub x: i64,
    pub y: i64,
    pub z: i64,
    pub layer: u8,
    pub colour: u8,
}

pub fn read_contents(bytes: &[u8]) -> Result<Contents> {
    read_contents_in(bytes, &Budget::default())
}

/// Reads object contents, charging what inflates to `budget`.
pub(crate) fn read_contents_in(bytes: &[u8], budget: &Budget) -> Result<Contents> {
    if !bytes.starts_with(MAGIC) {
        return v1_contents(bytes, budget);
    }
    compact_contents(bytes, budget).map(|(_, contents)| contents)
}

pub(crate) fn compact_contents(bytes: &[u8], budget: &Budget) -> Result<(Vec<u8>, Contents)> {
    let (mut records, runs) = container(bytes, Kind::Contents, budget)?;
    if records.iter().filter(|r| r.code == META).count() != 1 {
        return Err(bad("object metadata must be one META record"));
    }
    let at = records
        .iter()
        .position(|r| r.code == META)
        .unwrap_or_default();
    let meta = records.remove(at).payload;
    if !meta.starts_with(plist::MAGIC) {
        return Err(bad("object metadata is not a binary property list"));
    }
    let metadata = plist::parse(&meta)?;
    if metadata.as_dict().is_none() {
        return Err(bad("object metadata is not a dictionary"));
    }
    let snapshots = snapshots(records, &runs)?;
    Ok((
        meta,
        Contents {
            metadata,
            snapshots,
        },
    ))
}

pub fn read_history(bytes: &[u8]) -> Result<Vec<Snapshot>> {
    read_history_with_max_decoded(bytes, codec::LIMIT)
}

/// Like [`read_history`], with `max_decoded` bytes in place of the 1 GiB the
/// file may inflate to. The app can write active histories past 1 GiB: a
/// batch holds up to 100 sessions, and each saves the chunks it touched.
pub fn read_history_with_max_decoded(bytes: &[u8], max_decoded: usize) -> Result<Vec<Snapshot>> {
    if bytes.starts_with(MAGIC) {
        let budget = Budget::history(max_decoded);
        let (records, runs) = container(bytes, Kind::History, &budget)?;
        return snapshots(records, &runs);
    }
    let plist = if bytes.starts_with(plist::MAGIC) {
        bytes.to_vec()
    } else {
        inflate_plist(bytes, max_decoded).map_err(|e| {
            if e.kind() == ErrorKind::OutOfMemory {
                over("history inflates", max_decoded as u64)
            } else {
                e
            }
        })?
    };
    let root = plist::parse_array(&Arc::new(plist))?;
    let entries = root
        .as_array()
        .ok_or_else(|| bad("snapshot history is not an array"))?;
    entries.iter().map(v1_snapshot).collect()
}

impl Contents {
    /// Object schema version (`v`, 0 when missing).
    pub fn version(&self) -> i64 {
        self.metadata
            .get("v")
            .and_then(Value::int_value)
            .unwrap_or(0)
    }

    /// Voxels with a nonzero colour, in x, y, z order: from the legacy chunk
    /// arrays below version 4, otherwise from the last snapshot of each chunk.
    pub fn voxels(&self) -> Result<Vec<Voxel>> {
        let mut cells = Vec::new();
        self.each_voxel(|v| cells.push(v))?;
        Ok(cells)
    }

    /// The voxels of [`Contents::voxels`], one at a time.
    pub fn each_voxel(&self, each: impl FnMut(Voxel)) -> Result<()> {
        if self.version() < 4 {
            let mut cells = legacy_voxels(&self.metadata)?;
            cells.sort_unstable();
            cells.into_iter().for_each(each);
        } else {
            snapshot_voxels(&self.snapshots, each);
        }
        Ok(())
    }
}

fn unmorton(index: i64, bits: u32) -> [i64; 3] {
    let mut p = [0i64; 3];
    for bit in 0..bits {
        for (axis, v) in p.iter_mut().enumerate() {
            *v |= ((index >> (3 * bit + axis as u32)) & 1) << bit;
        }
    }
    p
}

/// The voxels of the last snapshot of each chunk, in x, y, z order: the
/// chunks that share an x origin one x plane at a time, row by row.
pub fn snapshot_voxels(snapshots: &[Snapshot], mut each: impl FnMut(Voxel)) {
    let mut latest: HashMap<i64, &Snapshot> = HashMap::new();
    for s in snapshots {
        latest.insert(s.chunk, s);
    }
    let mut chunks: Vec<_> = latest
        .values()
        .filter_map(|s| match &s.voxels {
            Voxels::Span { first, bytes } => Some((
                unmorton(s.chunk, 4).map(|v| v * 32),
                usize::from(*first),
                &bytes[..],
            )),
            _ => None,
        })
        .filter(|c| c.2.as_chunks::<2>().0.iter().any(|p| p[1] != 0))
        .collect();
    chunks.sort_unstable_by_key(|c| c.0);
    let spread: [usize; 32] =
        std::array::from_fn(|v| (0..5).map(|b| (v >> b & 1) << (3 * b)).sum());
    for slab in chunks.chunk_by(|a, b| a.0[0] == b.0[0]) {
        for x in 0..32 {
            for row in slab.chunk_by(|a, b| a.0[1] == b.0[1]) {
                for y in 0..32 {
                    for &(origin, first, bytes) in row {
                        for z in 0..32 {
                            let local = spread[x] | spread[y] << 1 | spread[z] << 2;
                            let pair = local
                                .checked_sub(first)
                                .and_then(|j| bytes.get(2 * j..2 * j + 2));
                            if let Some(&[layer, colour]) = pair.filter(|p| p[1] != 0) {
                                each(Voxel {
                                    x: origin[0] + x as i64,
                                    y: origin[1] + y as i64,
                                    z: origin[2] + z as i64,
                                    layer,
                                    colour,
                                });
                            }
                        }
                    }
                }
            }
        }
    }
}

fn legacy_voxels(root: &Value) -> Result<Vec<Voxel>> {
    let version = root.get("v").and_then(Value::int_value).unwrap_or(0);
    let chunks = root.get("chunks").and_then(Value::as_data);
    let arrays = root.get("voxels").and_then(Value::as_array);
    let (Some(chunks), Some(arrays)) = (chunks, arrays) else {
        return Err(bad("legacy voxel arrays"));
    };
    if chunks.len() != 16 * arrays.len() {
        return Err(bad("legacy chunk records do not match the voxel arrays"));
    }
    let mut cells = Vec::new();
    for (i, data) in arrays.iter().enumerate() {
        let data = data
            .as_data()
            .ok_or_else(|| bad("legacy voxel array is not data"))?;
        let int32 = |at: usize| {
            let b = &chunks[16 * i + at..16 * i + at + 4];
            i64::from(i32::from_le_bytes([b[0], b[1], b[2], b[3]]))
        };
        let stride = if version >= 1 && int32(12) == 1 { 2 } else { 1 };
        if data.len() % stride != 0 || data.len() / stride > VOXELS_PER_CHUNK {
            return Err(bad("legacy chunk size"));
        }
        for (local, voxel) in data.chunks_exact(stride).enumerate() {
            let colour = voxel[stride - 1];
            if colour != 0 {
                let p = unmorton(local as i64, 5);
                let layer = if stride == 2 { voxel[0] } else { 0 };
                cells.push(Voxel {
                    x: int32(0) + p[0],
                    y: int32(4) + p[1],
                    z: int32(8) + p[2],
                    layer,
                    colour,
                });
            }
        }
    }
    Ok(cells)
}

struct Record {
    code: u8,
    payload: Vec<u8>,
}

/// An SDAT or mask record, inflated only when it is first needed.
struct Run<'a> {
    code: u8,
    codec: u8,
    stored: &'a [u8],
    raw: Option<usize>,
}

impl<'a> Run<'a> {
    fn size(&self) -> usize {
        self.raw.unwrap_or(self.stored.len())
    }

    fn inflate(&self) -> Result<Cow<'a, [u8]>> {
        match (self.codec, self.raw) {
            (0, raw) if raw.is_none_or(|n| n == self.stored.len() && n <= codec::LIMIT) => {
                Ok(Cow::Borrowed(self.stored))
            }
            _ => codec::decompress(self.codec, self.stored, self.raw).map(Cow::Owned),
        }
    }
}

type Records<'a> = (Vec<Record>, Vec<Run<'a>>);

/// Bytes inflated from a scene's object data files, which share `limit`
/// (1 GiB by default).
pub(crate) struct Budget {
    used: Cell<usize>,
    limit: usize,
    /// What one object file may inflate to: 1 GiB, except for a history read
    /// on its own with a raised limit.
    file_limit: usize,
}

impl Default for Budget {
    fn default() -> Budget {
        Budget::new(codec::LIMIT)
    }
}

/// The refusal when a scene passes its budget, saying how to raise it.
pub(crate) fn over(what: &str, limit: u64) -> Error {
    bad(format!(
        "{what} past {} MiB; pass a larger max_decoded (--max-decoded-mib) to read it",
        limit >> 20
    ))
}

impl Budget {
    pub(crate) fn new(limit: usize) -> Budget {
        Budget {
            used: Cell::new(0),
            limit,
            file_limit: codec::LIMIT,
        }
    }

    fn history(max_decoded: usize) -> Budget {
        Budget {
            used: Cell::new(0),
            limit: max_decoded,
            file_limit: max_decoded,
        }
    }

    pub(crate) fn take(&self, n: usize) -> Result<()> {
        self.used.set(self.used.get().saturating_add(n));
        if self.spent() {
            return Err(over("scene data inflates", self.limit as u64));
        }
        Ok(())
    }

    pub(crate) fn spent(&self) -> bool {
        self.used.get() > self.limit
    }

    /// Runs `inflate` with `limit` lowered to what the scene has left. If it
    /// stops at that lower limit, the budget is spent and the scene refused.
    pub(crate) fn within<T>(
        &self,
        limit: usize,
        inflate: impl FnOnce(usize) -> Result<T>,
    ) -> Result<T> {
        let cap = limit.min(self.limit.saturating_sub(self.used.get()));
        inflate(cap).inspect_err(|e| {
            if cap < limit && e.kind() == ErrorKind::OutOfMemory {
                self.used.set(self.limit.saturating_add(1));
            }
        })
    }
}

/// The checks every record passes as it is framed, before anything inflates.
struct Gate<'b> {
    seen: u8,
    inflated: usize,
    budget: &'b Budget,
    history: bool,
}

impl Gate<'_> {
    fn check(&mut self, code: u8, raw: usize, compressed: bool) -> Result<()> {
        let group = if code == SMSK { MASK } else { code };
        if code == SDAT {
            if raw == 0 || raw > RUN_LIMIT {
                return Err(bad("SDAT length outside 1 byte to 1 MiB"));
            }
        } else if self.seen & 1 << group != 0 {
            return Err(bad("duplicate META, SIDX or mask record"));
        }
        self.seen |= 1 << group;
        if compressed {
            self.inflated = self.inflated.saturating_add(raw);
            if self.inflated > self.budget.file_limit {
                return Err(if self.history {
                    over("history inflates", self.budget.file_limit as u64)
                } else {
                    bad("records inflate past 1 GiB")
                });
            }
            self.budget.take(raw)?;
        }
        Ok(())
    }

    fn remaining(&self) -> usize {
        self.budget.file_limit.saturating_sub(self.inflated)
    }
}

fn container<'a>(bytes: &'a [u8], kind: Kind, budget: &Budget) -> Result<Records<'a>> {
    if bytes.len() >= 5 && bytes[4] & 0x80 != 0 {
        compact(bytes, kind, budget)
    } else {
        fixed_headers(bytes, kind, budget)
    }
}

fn u16_at(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

fn u32_at(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn take<'a>(bytes: &'a [u8], at: &mut usize, n: usize) -> Result<&'a [u8]> {
    let slice = bytes
        .get(*at..at.saturating_add(n))
        .ok_or_else(|| bad("truncated object file"))?;
    *at += n;
    Ok(slice)
}

fn length(bytes: &[u8], at: &mut usize) -> Result<usize> {
    let mut n = 0u64;
    for shift in (0..=28).step_by(7) {
        let b = take(bytes, at, 1)?[0];
        n |= u64::from(b & 127) << shift;
        if b < 128 {
            return usize::try_from(n)
                .ok()
                .filter(|&n| n <= codec::LIMIT)
                .ok_or_else(|| bad("record length exceeds 1 GiB"));
        }
    }
    Err(bad("record length varint longer than five bytes"))
}

fn compact<'a>(bytes: &'a [u8], kind: Kind, budget: &Budget) -> Result<Records<'a>> {
    let prefix = if kind == Kind::Contents { 0x80 } else { 0xc0 };
    if bytes[4] & 0xc0 != prefix {
        return Err(bad("object file kind differs from its role"));
    }
    let mut records = Vec::new();
    let mut runs = Vec::new();
    let mut gate = Gate {
        seen: 0,
        inflated: 0,
        budget,
        history: kind == Kind::History,
    };
    let mut at = 4;
    loop {
        let start = at;
        let tag = take(bytes, &mut at, 1)?[0];
        let code = tag & 7;
        let more = tag & 0x20 != 0;
        let codec = (tag >> 3) & 3;
        if tag & 0xc0 != prefix || code > MASK || codec == 3 {
            return Err(bad("unsupported compact record tag"));
        }
        let stored = if more {
            Some(length(bytes, &mut at)?)
        } else {
            None
        };
        let raw = if codec != 0 && !(code == META && !more) {
            Some(length(bytes, &mut at)?)
        } else {
            None
        };
        let header = &bytes[start..at];
        let size = match stored {
            Some(n) => n,
            None => bytes
                .len()
                .checked_sub(at + 4)
                .ok_or_else(|| bad("truncated compact record"))?,
        };
        if size > codec::LIMIT {
            return Err(bad("compact record exceeds 1 GiB"));
        }
        let payload = take(bytes, &mut at, size)?;
        let crc = u32_at(take(bytes, &mut at, 4)?, 0);
        if crc32c(header, crc32c(payload, 0)) != crc {
            return Err(bad("compact record checksum mismatch"));
        }
        if code == 0 {
            if start != 4 || more || codec != 0 || size != 0 || kind != Kind::History {
                return Err(bad("NONE is only valid as the whole empty history"));
            }
        } else if kind == Kind::History && code == META {
            return Err(bad("META in a snapshot history file"));
        } else if raw.is_none() && codec != 0 {
            let payload = gate
                .budget
                .within(gate.remaining(), |cap| codec::stream(codec, payload, cap))?;
            gate.check(code, payload.len(), true)?;
            records.push(Record { code, payload });
        } else {
            gate.check(code, raw.unwrap_or(size), raw.is_some())?;
            if matches!(code, SDAT | SMSK | MASK) {
                runs.push(Run {
                    code,
                    codec,
                    stored: payload,
                    raw,
                });
            } else {
                records.push(Record {
                    code,
                    payload: codec::decompress(codec, payload, raw)?,
                });
            }
        }
        if !more {
            break;
        }
    }
    Ok((records, runs))
}

fn fixed_headers<'a>(bytes: &'a [u8], kind: Kind, budget: &Budget) -> Result<Records<'a>> {
    if bytes.len() < 32 {
        return Err(bad("truncated VXC header"));
    }
    if u16_at(bytes, 4) > 2 {
        return Err(bad("VXC file from a newer major version"));
    }
    if crc32c(&bytes[..28], 0) != u32_at(bytes, 28) {
        return Err(bad("VXC header checksum mismatch"));
    }
    let expected: &[u8] = if kind == Kind::Contents {
        b"OBJC"
    } else {
        b"OSNP"
    };
    if &bytes[8..12] != expected {
        return Err(bad("object file kind differs from its role"));
    }
    let count = u32_at(bytes, 24) as usize;
    if count > (bytes.len() - 32) / 32 {
        return Err(bad("VXC record count exceeds the data"));
    }
    let mut records = Vec::new();
    let mut runs = Vec::new();
    let mut gate = Gate {
        seen: 0,
        inflated: 0,
        budget,
        history: kind == Kind::History,
    };
    let mut at = 32;
    for _ in 0..count {
        let h = take(bytes, &mut at, 32)?;
        let flags = u32_at(h, 4);
        let stored_len = u64::from_le_bytes(h[8..16].try_into().unwrap_or_default());
        let raw_len = u64::from_le_bytes(h[16..24].try_into().unwrap_or_default());
        if stored_len > (bytes.len() - at) as u64 || raw_len >= 1 << 40 {
            return Err(bad("truncated VXC record"));
        }
        let stored = take(bytes, &mut at, stored_len as usize)?;
        at += ((8 - stored_len % 8) % 8).min((bytes.len() - at) as u64) as usize;
        let critical = flags & 1 != 0;
        let code = match &h[..4] {
            b"META" if kind == Kind::Contents => META,
            b"SIDX" => SIDX,
            b"SDAT" => SDAT,
            b"SMSK" => SMSK,
            b"MASK" => MASK,
            _ if critical => return Err(bad("unknown critical VXC record")),
            _ => 0,
        };
        if crc32c(stored, 0) != u32_at(h, 24) {
            return Err(bad("VXC record checksum mismatch"));
        }
        let codec = ((flags >> 8) & 0xff) as u8;
        if codec > 3 {
            return Err(bad("unknown VXC record codec"));
        }
        let (codec, raw) = if flags & 2 != 0 {
            (codec, Some(raw_len as usize))
        } else if raw_len == stored_len {
            (0, None)
        } else {
            return Err(bad("VXC raw record lengths differ"));
        };
        if code == 0 {
            continue;
        }
        gate.check(code, raw_len as usize, raw.is_some())?;
        if matches!(code, SDAT | SMSK | MASK) {
            runs.push(Run {
                code,
                codec,
                stored,
                raw,
            });
        } else {
            records.push(Record {
                code,
                payload: codec::decompress(codec, stored, raw)?,
            });
        }
    }
    Ok((records, runs))
}

struct Cursor<'a> {
    bytes: &'a [u8],
    at: usize,
}

impl Cursor<'_> {
    fn u8(&mut self) -> Result<u8> {
        Ok(take(self.bytes, &mut self.at, 1)?[0])
    }

    fn signed(&mut self) -> Result<i64> {
        let mut u = 0u64;
        for shift in (0..=63).step_by(7) {
            let b = self.u8()?;
            if shift == 63 && b > 1 {
                return Err(bad("snapshot statistic overflows 64 bits"));
            }
            u |= u64::from(b & 127) << shift;
            if b < 128 {
                return Ok((u >> 1) as i64 ^ -((u & 1) as i64));
            }
        }
        Err(bad("unterminated snapshot statistic"))
    }

    fn signed3(&mut self) -> Result<[i64; 3]> {
        Ok([self.signed()?, self.signed()?, self.signed()?])
    }
}

pub(crate) fn split(w: i64) -> [i64; 4] {
    [w & 4681, w & 9362, w & 18724, w]
}

fn read_stats(r: &mut Cursor) -> Result<Stats> {
    let flags = u16::from(r.u8()?) | u16::from(r.u8()?) << 8;
    let n = 4 + u32::from(flags & 1) + u32::from((flags >> 1) & 1);
    if flags & 128 != 0 || flags >> (8 + n) != 0 || (flags & 64 != 0 && flags & 4 == 0) {
        return Err(bad("invalid snapshot statistics flags"));
    }
    let count = r.signed()?;
    let selected_count = r.signed()?;
    let extent_order = r.signed()?;
    let mut vector = |ordinal: u32| -> Result<[i64; 4]> {
        let w = r.signed()?;
        if flags & (1 << (8 + ordinal)) == 0 {
            Ok(split(w))
        } else {
            let [x, y, z] = r.signed3()?;
            Ok([x, y, z, w])
        }
    };
    let min = vector(0)?;
    let max = vector(1)?;
    let selected_min = vector(2)?;
    let selected_max = vector(3)?;
    let extent_min = if flags & 1 != 0 { vector(4)? } else { min };
    let extent_max = if flags & 2 != 0 { vector(n - 1)? } else { max };
    let extent_region = if flags & 4 != 0 {
        let mut low = [0; 3];
        let mut high = [0; 3];
        for axis in 0..3 {
            low[axis] = r.signed()?;
            high[axis] = r.signed()?;
        }
        Some(Region {
            min: low,
            max: high,
            flat: flags & 64 != 0,
        })
    } else {
        None
    };
    let position_sum = if flags & 8 != 0 {
        Some(r.signed3()?)
    } else {
        None
    };
    let extent_count = if flags & 16 != 0 {
        Some(r.signed()?)
    } else {
        None
    };
    let selected_position_sum = if flags & 32 != 0 {
        Some(r.signed3()?)
    } else {
        None
    };
    Ok(Stats {
        count,
        selected_count,
        extent_order,
        min,
        max,
        selected_min,
        selected_max,
        extent_min,
        extent_max,
        extent_region,
        position_sum,
        extent_count,
        selected_position_sum,
    })
}

fn skip(r: &mut Reader, depth: usize) -> Result<()> {
    if depth > cbor::MAX_DEPTH {
        return Err(bad("CBOR nesting too deep"));
    }
    let tag = r.u8()?;
    match tag >> 5 {
        4 => r.items(tag & 31, |r| skip(r, depth + 1)),
        5 => {
            let mut seen = HashSet::new();
            r.items(tag & 31, |r| {
                cbor::new_key(&mut seen, &r.item(depth + 1)?)?;
                skip(r, depth + 1)
            })
        }
        6 => {
            r.argument(tag & 31)?
                .ok_or_else(|| bad("indefinite CBOR tag"))?;
            skip(r, depth + 1)
        }
        2 if tag & 31 != 31 => {
            let n = r.argument(tag & 31)?.unwrap_or(0);
            let n = r.length(n)?;
            r.at += n;
            Ok(())
        }
        _ => {
            r.at -= 1;
            r.item(depth).map(drop)
        }
    }
}

fn int_value(c: &Cbor) -> Option<i64> {
    match *c {
        Cbor::Unsigned(u) => i64::try_from(u).ok(),
        Cbor::Negative(n) => i64::try_from(n).ok().map(|n| -1 - n),
        Cbor::Float(d) if d.round() == d && d.abs() < 9.0e15 => Some(d as i64),
        _ => None,
    }
}

fn read_extensions(tail: &[u8], count: usize) -> Result<Vec<Option<Range<usize>>>> {
    let mut fields = vec![None; count];
    if tail.is_empty() {
        return Ok(fields);
    }
    let mut r = Reader::new(tail);
    let tag = r.u8()?;
    if tag >> 5 != 5 {
        return Err(bad("SIDX extension tail is not a map"));
    }
    r.items(tag & 31, |r| {
        let key = int_value(&r.item(1)?)
            .and_then(|k| usize::try_from(k).ok())
            .filter(|&k| k < count && fields[k].is_none());
        let Some(key) = key.filter(|_| r.bytes.get(r.at).is_some_and(|b| b >> 5 == 5)) else {
            return Err(bad("invalid SIDX extension ordinal"));
        };
        let start = r.at;
        skip(r, 1)?;
        fields[key] = Some(start..r.at);
        Ok(())
    })?;
    if r.remaining() != 0 {
        return Err(bad("trailing bytes after the SIDX extension map"));
    }
    Ok(fields)
}

fn mask_value(r: &mut Cursor, mode: u8, previous: &Mask) -> Result<Mask> {
    Ok(match mode {
        0 => Mask::Absent,
        1 => Mask::Empty,
        2 => match previous {
            Mask::Bytes(b) => Mask::Bytes(b.clone()),
            _ => return Err(bad("repeated mask without a preceding mask")),
        },
        _ => {
            let n = r.u8()?;
            if n == 255 {
                return Ok(Mask::Bytes(take(r.bytes, &mut r.at, 256)?.to_vec()));
            }
            if n >= 128 {
                return Err(bad("invalid sparse mask count"));
            }
            let mut data = vec![0u8; 256];
            let mut last = -1i32;
            for _ in 0..n {
                let index = r.u8()?;
                let value = r.u8()?;
                if i32::from(index) <= last || value == 0 {
                    return Err(bad("invalid sparse mask entry"));
                }
                data[usize::from(index)] = value;
                last = i32::from(index);
            }
            Mask::Bytes(data)
        }
    })
}

fn cbor_mask(c: &Cbor) -> Result<Mask> {
    match c {
        Cbor::Null => Ok(Mask::Absent),
        Cbor::Bytes(b) if b.is_empty() => Ok(Mask::Empty),
        Cbor::Bytes(b) if b.len() == 256 => Ok(Mask::Bytes(b.clone())),
        _ => Err(bad("invalid SMSK mask")),
    }
}

fn read_masks(record: Option<(u8, &[u8])>, count: usize) -> Result<Vec<(Mask, Mask)>> {
    let mut masks = vec![(Mask::Absent, Mask::Absent); count];
    match record {
        None => {}
        Some((SMSK, payload)) => {
            let Cbor::Map(entries) = cbor::decode(payload)? else {
                return Err(bad("SMSK is not a map"));
            };
            for (key, pair) in &entries {
                let ordinal = match *key {
                    Cbor::Unsigned(k) if k < count as u64 => k as usize,
                    _ => return Err(bad("invalid SMSK snapshot ordinal")),
                };
                let Cbor::Array(items) = pair else {
                    return Err(bad("invalid SMSK entry"));
                };
                let [a, b] = &items[..] else {
                    return Err(bad("invalid SMSK entry"));
                };
                if !matches!(a, Cbor::Null | Cbor::Bytes(_))
                    || !matches!(b, Cbor::Null | Cbor::Bytes(_))
                    || (a == &Cbor::Null && b == &Cbor::Null)
                {
                    return Err(bad("invalid SMSK entry"));
                }
                masks[ordinal] = (cbor_mask(a)?, cbor_mask(b)?);
            }
        }
        Some((_, payload)) => {
            let mut c = Cursor {
                bytes: payload,
                at: 0,
            };
            let mut previous = (Mask::Absent, Mask::Absent);
            for slot in masks.iter_mut() {
                let flags = c.u8()?;
                if flags >= 16 {
                    return Err(bad("invalid mask flags"));
                }
                let occupied = mask_value(&mut c, flags & 3, &previous.0)?;
                let deselected = mask_value(&mut c, flags >> 2, &previous.1)?;
                previous = (occupied, deselected);
                *slot = previous.clone();
            }
            if c.at != payload.len() {
                return Err(bad("trailing bytes after the masks"));
            }
        }
    }
    Ok(masks)
}

/// Unpacks plane H of zeroed pairs, layers (0) before colours (1); returns the bytes read.
fn unpacked_plane<const H: usize>(input: &[u8], out: &mut [[u8; 2]]) -> Option<usize> {
    let count = out.len();
    let k = usize::from(*input.first()?);
    if k == 0 {
        for (o, &v) in out.iter_mut().zip(input.get(1..1 + count)?) {
            o[H] = v;
        }
        return Some(1 + count);
    }
    if k > 16 || input.len() < 1 + k {
        return None;
    }
    let mut table = [0; 16];
    table[..k].copy_from_slice(&input[1..1 + k]);
    let bits = match k {
        1 => 0,
        2 => 1,
        3 | 4 => 2,
        _ => 4,
    };
    let encoded = (count * bits).div_ceil(8);
    let packed = input.get(1 + k..1 + k + encoded)?;
    let mut top = 0;
    if bits == 4 {
        let (twos, rest) = out.as_chunks_mut::<2>();
        let (whole, tail) = packed.split_at(twos.len());
        top = whole.iter().fold(0, |m, &b| m.max(b & 15).max(b >> 4));
        for (o, &b) in twos.iter_mut().zip(whole) {
            o[0][H] = table[usize::from(b & 15)];
            o[1][H] = table[usize::from(b >> 4)];
        }
        if let ([o], [b]) = (rest, tail) {
            o[H] = table[usize::from(b & 15)];
            top = top.max(b & 15);
        }
    } else if bits > 0 {
        let mask = (1 << bits) - 1;
        for (group, &b) in out.chunks_mut(8 / bits).zip(packed) {
            for (j, o) in group.iter_mut().enumerate() {
                let index = b >> (j * bits) & mask;
                o[H] = table[usize::from(index)];
                top = top.max(index);
            }
        }
    } else if H == 0 {
        out.fill([table[0], 0]);
    } else {
        out.iter_mut().for_each(|o| o[H] = table[0]);
    }
    (usize::from(top) < k).then_some(1 + k + encoded)
}

fn unpack(data: &[u8], occupied: usize, out: &mut [[u8; 2]]) -> Option<()> {
    let count = out.len();
    let sparse = occupied != count;
    let bitmap_len = if sparse { count.div_ceil(8) } else { 0 };
    if data.len() < bitmap_len + 2 || data.len() > bitmap_len + 2 * occupied + 2 {
        return None;
    }
    let (bitmap, planes) = data.split_at(bitmap_len);
    let mut values = vec![[0; 2]; if sparse { occupied } else { 0 }];
    let target = if sparse {
        &mut values[..]
    } else {
        &mut out[..]
    };
    let layers = unpacked_plane::<0>(planes, target)?;
    let colours = unpacked_plane::<1>(&planes[layers..], target)?;
    if layers + colours != planes.len() {
        return None;
    }
    let mut next = 0;
    for (byte, &bits) in bitmap.iter().enumerate() {
        let at = 8 * byte;
        if bits == 0xff {
            if let (Some(o), Some(v)) = (out.get_mut(at..at + 8), values.get(next..next + 8)) {
                o.copy_from_slice(v);
                next += 8;
                continue;
            }
        }
        let mut rest = bits;
        while rest != 0 {
            let (Some(o), Some(&v)) = (
                out.get_mut(at + rest.trailing_zeros() as usize),
                values.get(next),
            ) else {
                return None;
            };
            *o = v;
            next += 1;
            rest &= rest - 1;
        }
    }
    (!sparse || next == occupied).then_some(())
}

fn pair_runs(input: &[u8], out: &mut [[u8; 2]]) -> Option<()> {
    let mut used = 0;
    let mut i = 0;
    while i < input.len() {
        let mut token = 0usize;
        let mut shift = 0;
        loop {
            if shift > 14 {
                return None;
            }
            let b = *input.get(i)?;
            i += 1;
            token |= usize::from(b & 127) << shift;
            if b < 128 {
                break;
            }
            shift += 7;
        }
        let run = 1 + (token >> 1);
        if run > out.len() - used {
            return None;
        }
        let pair = if token & 1 != 0 {
            let p = input.get(i..i + 2)?;
            i += 2;
            [p[0], p[1]]
        } else {
            [0, 0]
        };
        out[used..used + run].fill(pair);
        used += run;
    }
    (used == out.len()).then_some(())
}

fn voxel_pairs(mode: u8, packed: &[u8], count: usize, occupied: usize) -> Option<plist::Bytes> {
    if mode == 4 {
        return Some(packed.to_vec().into());
    }
    let mut pairs = vec![0u8; 2 * count];
    let out = pairs.as_chunks_mut::<2>().0;
    match mode {
        5 => pair_runs(packed, out),
        _ => unpack(packed, occupied, out),
    }
    .map(|()| pairs.into())
}

struct Blob {
    run: usize,
    start: usize,
    length: usize,
    count: usize,
    occupied: usize,
    crc: u32,
    mode: u8,
}

fn snapshots(records: Vec<Record>, runs: &[Run]) -> Result<Vec<Snapshot>> {
    let mask = runs.iter().find(|r| r.code != SDAT);
    let runs: Vec<&Run> = runs.iter().filter(|r| r.code == SDAT).collect();
    let Some(index) = records.into_iter().find(|r| r.code == SIDX) else {
        if runs.is_empty() && mask.is_none() {
            return Ok(Vec::new());
        }
        return Err(bad("snapshot data needs exactly one SIDX"));
    };
    let sidx = Arc::new(index.payload);
    let p = &sidx;
    if p.len() < 4 {
        return Err(bad("truncated SIDX"));
    }
    let n = u32_at(p, 0) as usize;
    if n > (p.len() - 4) / DESCRIPTOR {
        return Err(bad("SIDX descriptor count exceeds the index"));
    }
    let table = &p[4..4 + n * DESCRIPTOR];
    let mut c = Cursor {
        bytes: &p[4 + n * DESCRIPTOR..],
        at: 0,
    };
    let stats = (0..n)
        .map(|_| read_stats(&mut c))
        .collect::<Result<Vec<_>>>()?;
    let tail = 4 + n * DESCRIPTOR + c.at;
    let extras = read_extensions(&p[tail..], n)?;
    let masks = match mask {
        Some(m) if m.size() > 1024 * (n + 1) => {
            return Err(bad("layer mask record larger than its snapshots need"))
        }
        Some(m) => read_masks(Some((m.code, &m.inflate()?)), n)?,
        None => read_masks(None, n)?,
    };
    let mut spans = Vec::with_capacity(runs.len());
    let mut total = 0usize;
    for r in &runs {
        spans.push(total);
        total += r.size();
    }
    let mut blobs: Vec<Blob> = Vec::new();
    let mut references: HashMap<usize, usize> = HashMap::new();
    let mut entries = Vec::with_capacity(n);
    let mut next_offset = 0usize;
    for d in table.as_chunks::<DESCRIPTOR>().0 {
        let session = i64::from(u32_at(d, 0) as i32);
        let chunk = u16_at(d, 4);
        let snapshot_type = d[6];
        let mode = d[7];
        let first = u16_at(d, 8);
        let count = usize::from(u16_at(d, 10));
        let occupied = usize::from(u16_at(d, 12));
        let offset = u32_at(d, 14) as usize;
        let length = u32_at(d, 18) as usize;
        let crc = u32_at(d, 22);
        let empty = mode == 0 || mode == 3;
        let valid = chunk < 4096
            && mode <= 5
            && occupied <= count
            && usize::from(first) + count <= VOXELS_PER_CHUNK
            && if empty {
                count == 0 && (mode == 3 || first == 0) && offset == 0 && length == 0 && crc == 0
            } else {
                count > 0
            };
        if !valid {
            return Err(bad("invalid snapshot descriptor"));
        }
        let mut blob = None;
        if !empty {
            if (mode != 2) != (occupied == count)
                || length == 0
                || (mode == 4 && length != 2 * count)
            {
                return Err(bad("invalid snapshot occupancy count"));
            }
            if let Some(&existing) = references.get(&offset) {
                let b: &Blob = &blobs[existing];
                if b.count != count
                    || b.occupied != occupied
                    || b.length != length
                    || b.crc != crc
                    || b.mode != mode
                {
                    return Err(bad("inconsistent snapshot reference"));
                }
                blob = Some(existing);
            } else {
                if offset != next_offset {
                    return Err(bad("overlapping or missing snapshot payload"));
                }
                let run = spans.partition_point(|&s| s <= offset).wrapping_sub(1);
                let fits = run < runs.len()
                    && offset.saturating_add(length) <= spans[run] + runs[run].size();
                if !fits {
                    return Err(bad("snapshot slice outside one SDAT"));
                }
                next_offset += length;
                references.insert(offset, blobs.len());
                blob = Some(blobs.len());
                blobs.push(Blob {
                    run,
                    start: offset - spans[run],
                    length,
                    count,
                    occupied,
                    crc,
                    mode,
                });
            }
        }
        entries.push((
            session,
            i64::from(chunk),
            i64::from(snapshot_type),
            first,
            blob,
            mode == 3,
        ));
    }
    if next_offset != total {
        return Err(bad("unreferenced snapshot payload"));
    }
    let mut inflated: Option<(usize, Cow<[u8]>)> = None;
    let expanded = blobs
        .iter()
        .map(|b| {
            if inflated.as_ref().is_none_or(|(run, _)| *run != b.run) {
                inflated = Some((b.run, runs[b.run].inflate()?));
            }
            let packed = inflated
                .as_ref()
                .and_then(|(_, run)| run.get(b.start..b.start + b.length))
                .ok_or_else(|| bad("snapshot slice outside one SDAT"))?;
            let value = voxel_pairs(b.mode, packed, b.count, b.occupied)
                .ok_or_else(|| bad("invalid packed voxels"))?;
            if crc32c(&value, 0) != b.crc {
                return Err(bad("voxel checksum mismatch"));
            }
            Ok(value)
        })
        .collect::<Result<Vec<_>>>()?;
    let snapshots = entries
        .into_iter()
        .zip(stats)
        .zip(masks)
        .zip(extras)
        .map(|(((e, stats), (occupied, deselected)), extras)| {
            let (session, chunk, snapshot_type, first, blob, empty) = e;
            let voxels = match blob {
                Some(b) => Voxels::Span {
                    first,
                    bytes: expanded[b].clone(),
                },
                None if empty => Voxels::Empty { first },
                None => Voxels::Absent,
            };
            Snapshot {
                session,
                chunk,
                snapshot_type,
                voxels,
                stats,
                occupied,
                deselected,
                extras: extras.map(|r| Extras::new(sidx.clone(), tail + r.start..tail + r.end)),
            }
        })
        .collect();
    Ok(snapshots)
}

/// The binary property list of an original-encoding file: already inflated,
/// or inflated from its LZFSE stream.
pub fn v1_plist(bytes: &[u8]) -> Result<Vec<u8>> {
    if bytes.starts_with(plist::MAGIC) {
        return Ok(bytes.to_vec());
    }
    inflate_plist(bytes, codec::LIMIT)
}

fn inflate_plist(bytes: &[u8], limit: usize) -> Result<Vec<u8>> {
    match lzfse::decode(bytes, limit) {
        Ok((out, _)) if out.starts_with(plist::MAGIC) => Ok(out),
        Err(e) if e.kind() == ErrorKind::OutOfMemory => Err(e),
        _ => Err(bad("expected an LZFSE-compressed binary property list")),
    }
}

/// The metadata as Swift's PropertyListEncoder writes it again: it writes each
/// equal real or date once, so in its write order (dictionary keys sorted,
/// keys before values) a value equal to an earlier one of its kind takes the
/// earlier value, and a later -0.0 becomes 0.0. NaN never merges.
fn reencode(v: &mut Value, first: &mut HashMap<(u8, u64), Value>) {
    let key = match v {
        Value::Real32(f) if !f.is_nan() => (4, u64::from((*f + 0.0).to_bits())),
        Value::Real64(d) if !d.is_nan() => (8, (*d + 0.0).to_bits()),
        Value::Date(d) if !d.is_nan() => (0, (*d + 0.0).to_bits()),
        Value::Array(items) => {
            items.iter_mut().for_each(|item| reencode(item, first));
            return;
        }
        Value::Dict(pairs) => {
            let mut order: Vec<usize> = (0..pairs.len()).collect();
            order.sort_by(|&a, &b| pairs[a].0.cmp(&pairs[b].0));
            for i in order {
                reencode(&mut pairs[i].1, first);
            }
            return;
        }
        _ => return,
    };
    *v = first.entry(key).or_insert_with(|| v.clone()).clone();
}

fn foundation_value(v: &Value) -> bool {
    match v {
        Value::Null | Value::Uid(_) => false,
        Value::Array(items) => items.iter().all(foundation_value),
        Value::Dict(pairs) => pairs.iter().all(|(_, v)| foundation_value(v)),
        _ => true,
    }
}

fn v1_contents(bytes: &[u8], budget: &Budget) -> Result<Contents> {
    if bytes.starts_with(plist::MAGIC) {
        return plist_contents(plist::parse(bytes)?);
    }
    let plist = budget.within(codec::LIMIT, |cap| inflate_plist(bytes, cap))?;
    budget.take(plist.len())?;
    plist_contents(plist::parse_shared(&Arc::new(plist))?)
}

/// Object contents from their binary property list.
pub(crate) fn plist_contents(mut root: Value) -> Result<Contents> {
    if root.as_dict().is_none() {
        return Err(bad("object contents is not a dictionary"));
    }
    let version = root.get("v").and_then(Value::int_value).unwrap_or(0);
    if version < 4 {
        let arrays = root.get("voxels").and_then(Value::as_array);
        if root.get("chunks").and_then(Value::as_data).is_none()
            || !arrays.is_some_and(|a| a.iter().all(|v| v.as_data().is_some()))
        {
            return Err(bad("legacy voxel arrays"));
        }
        return Ok(Contents {
            metadata: root,
            snapshots: Vec::new(),
        });
    }
    let entries = match root.get("snapshots").and_then(Value::as_array) {
        Some(e) if e.iter().all(|e| e.as_dict().is_some()) => e,
        _ => return Err(bad("object snapshots")),
    };
    if entries.is_empty() {
        return Ok(Contents {
            metadata: root,
            snapshots: Vec::new(),
        });
    }
    if !foundation_value(&root) {
        return Err(bad("UID or null in the object contents"));
    }
    let snapshots = entries
        .iter()
        .map(v1_snapshot)
        .collect::<Result<Vec<_>>>()?;
    if let Value::Dict(pairs) = &mut root {
        for (k, v) in pairs.iter_mut() {
            if &**k == "snapshots" {
                *v = Value::Array(Vec::new());
            }
        }
    }
    reencode(&mut root, &mut HashMap::new());
    Ok(Contents {
        metadata: root,
        snapshots,
    })
}

fn integer(v: Option<&Value>) -> Result<i64> {
    v.and_then(Value::exact_int)
        .ok_or_else(|| bad("snapshot statistic is not an integer"))
}

fn vector<const N: usize>(v: Option<&Value>) -> Result<[i64; N]> {
    let items = v
        .and_then(Value::numbers)
        .filter(|a| a.len() == N)
        .ok_or_else(|| bad("snapshot statistic vector"))?;
    let mut out = [0; N];
    for (o, item) in out.iter_mut().zip(items) {
        *o = integer(Some(item))?;
    }
    Ok(out)
}

fn plist_stats(st: &Value) -> Result<Stats> {
    let min = vector::<4>(st.get("min"))?;
    let max = vector::<4>(st.get("max"))?;
    let extent = st
        .get("extent")
        .filter(|e| e.as_dict().is_some())
        .ok_or_else(|| bad("snapshot extent"))?;
    let extent_region = match extent.get("r") {
        None => None,
        Some(r) => {
            let flag = r.get("f");
            if r.as_dict().is_none() || flag.is_some_and(|f| f.exact_bool().is_none()) {
                return Err(bad("snapshot region"));
            }
            Some(Region {
                min: vector(r.get("min"))?,
                max: vector(r.get("max"))?,
                flat: flag.and_then(Value::exact_bool).unwrap_or(false),
            })
        }
    };
    Ok(Stats {
        count: integer(st.get("count"))?,
        selected_count: integer(st.get("scount"))?,
        extent_order: integer(extent.get("o"))?,
        min,
        max,
        selected_min: vector(st.get("smin"))?,
        selected_max: vector(st.get("smax"))?,
        extent_min: st
            .get("emin")
            .map(|v| vector(Some(v)))
            .transpose()?
            .unwrap_or(min),
        extent_max: st
            .get("emax")
            .map(|v| vector(Some(v)))
            .transpose()?
            .unwrap_or(max),
        extent_region,
        position_sum: st.get("psum").map(|v| vector(Some(v))).transpose()?,
        extent_count: st.get("ecnt").map(|v| integer(Some(v))).transpose()?,
        selected_position_sum: st.get("spsum").map(|v| vector(Some(v))).transpose()?,
    })
}

fn plist_mask(storage: &Value, key: &str) -> Result<Mask> {
    match storage.get(key) {
        None => Ok(Mask::Absent),
        Some(Value::Data(d)) if d.is_empty() => Ok(Mask::Empty),
        Some(Value::Data(d)) if d.len() == 256 => Ok(Mask::Bytes(d.to_vec())),
        Some(_) => Err(bad("snapshot layer mask is not 0 or 256 bytes of data")),
    }
}

/// The voxel span of an original-encoding entry (`V1Snapshot.decode`), or
/// `None` when the entry is inconsistent.
fn v1_voxels(s: &Value, st: &Value, snapshot_type: i64) -> Option<Voxels> {
    let number = |k: &str| st.get(k).and_then(Value::int_value);
    let w = |k: &str| {
        st.get(k)
            .and_then(Value::numbers)
            .filter(|a| a.len() == 4)
            .and_then(|a| a[3].int_value())
    };
    let upper = VOXELS_PER_CHUNK as i64 - 1;
    let count = number("count").unwrap_or(0);
    let selected = number("scount").unwrap_or(0);
    if count < 0 || selected < 0 {
        return None;
    }
    if count == 0 {
        return Some(Voxels::Absent);
    }
    let (mn, mx) = (w("min")?, w("max")?);
    if mn < 0 || mx < mn || mx > upper {
        return None;
    }
    let (emn, emx) = (w("emin").unwrap_or(mn), w("emax").unwrap_or(mx));
    if emx >= emn && (emn < 0 || emx > upper) {
        return None;
    }
    let (mut smn, mut smx) = (0, -1);
    if selected > 0 {
        let (a, b) = (w("smin")?, w("smax")?);
        if a < 0 || b < a || b > upper {
            return None;
        }
        (smn, smx) = (a, b);
    }
    let selection = snapshot_type == 5;
    let expected = if selection {
        if selected > 0 {
            smx - smn + 1
        } else {
            0
        }
    } else {
        mx - mn + 1
    };
    let ds = match s.get("ds") {
        Some(Value::Data(d)) => d.clone(),
        _ => Vec::new().into(),
    };
    if !ds.len().is_multiple_of(2) || (ds.len() / 2) as i64 != expected {
        return None;
    }
    Some(if expected > 0 {
        Voxels::Span {
            first: (if selection { smn } else { mn }) as u16,
            bytes: ds,
        }
    } else {
        Voxels::Absent
    })
}

fn v1_snapshot(entry: &Value) -> Result<Snapshot> {
    let mut snapshot = v1_entry(entry)?;
    snapshot.extras =
        changes(&generated(&snapshot), &from_plist(entry)?).map(|c| cbor::encoded(&c).into());
    Ok(snapshot)
}

pub(crate) fn v1_entry(entry: &Value) -> Result<Snapshot> {
    let s = entry
        .get("s")
        .filter(|s| s.as_dict().is_some())
        .ok_or_else(|| bad("snapshot entry without its s dictionary"))?;
    let id = s.get("id").filter(|v| v.as_dict().is_some());
    let st = s.get("st").filter(|v| v.as_dict().is_some());
    let (Some(id), Some(st)) = (id, st) else {
        return Err(bad("snapshot entry without id or st"));
    };
    let field = |k: &str, default: i64| id.get(k).and_then(Value::int_value).unwrap_or(default);
    let (chunk, session, snapshot_type) = (field("c", -1), field("s", 0), field("t", 0));
    if !(0..4096).contains(&chunk) {
        return Err(bad("snapshot chunk id outside 0 to 4095"));
    }
    let voxels = v1_voxels(s, st, snapshot_type);
    let occupied = plist_mask(s, "lc")?;
    let deselected = plist_mask(s, "dlc")?;
    let stats = plist_stats(st)?;
    let voxels = voxels.ok_or_else(|| bad("inconsistent snapshot entry"))?;
    Ok(Snapshot {
        session,
        chunk,
        snapshot_type,
        voxels,
        stats,
        occupied,
        deselected,
        extras: None,
    })
}

fn int(v: i64) -> Cbor {
    if v >= 0 {
        Cbor::Unsigned(v as u64)
    } else {
        Cbor::Negative((-1 - v) as u64)
    }
}

fn text(s: &str) -> Cbor {
    Cbor::Text(s.to_owned())
}

fn ints(v: &[i64]) -> Cbor {
    Cbor::Array(v.iter().map(|&x| int(x)).collect())
}

fn mask_bytes(m: &Mask) -> Option<Cbor> {
    match m {
        Mask::Absent => None,
        Mask::Empty => Some(Cbor::Bytes(Vec::new())),
        Mask::Bytes(b) => Some(Cbor::Bytes(b.clone())),
    }
}

/// The original-encoding entry the reference generates for a snapshot (SPEC §11).
fn generated(s: &Snapshot) -> Cbor {
    let t = &s.stats;
    let mut extent = vec![(text("o"), int(t.extent_order))];
    if let Some(r) = &t.extent_region {
        let mut region = vec![(text("min"), ints(&r.min)), (text("max"), ints(&r.max))];
        if r.flat {
            region.push((text("f"), Cbor::Bool(true)));
        }
        extent.push((text("r"), Cbor::Map(region)));
    }
    let mut stats = vec![
        (text("count"), int(t.count)),
        (text("scount"), int(t.selected_count)),
        (text("min"), ints(&t.min)),
        (text("max"), ints(&t.max)),
        (text("smin"), ints(&t.selected_min)),
        (text("smax"), ints(&t.selected_max)),
        (text("extent"), Cbor::Map(extent)),
    ];
    if t.extent_min != t.min {
        stats.push((text("emin"), ints(&t.extent_min)));
    }
    if t.extent_max != t.max {
        stats.push((text("emax"), ints(&t.extent_max)));
    }
    if let Some(p) = &t.position_sum {
        stats.push((text("psum"), ints(p)));
    }
    if let Some(c) = t.extent_count {
        stats.push((text("ecnt"), int(c)));
    }
    if let Some(p) = &t.selected_position_sum {
        stats.push((text("spsum"), ints(p)));
    }
    let id = vec![
        (text("s"), int(s.session)),
        (text("c"), int(s.chunk)),
        (text("t"), int(s.snapshot_type)),
    ];
    let mut storage = vec![(text("id"), Cbor::Map(id)), (text("st"), Cbor::Map(stats))];
    if let Voxels::Span { bytes, .. } = &s.voxels {
        storage.push((text("ds"), Cbor::Bytes(bytes.to_vec())));
    }
    if let Voxels::Empty { .. } = &s.voxels {
        storage.push((text("ds"), Cbor::Bytes(Vec::new())));
    }
    if let Some(b) = mask_bytes(&s.occupied) {
        storage.push((text("lc"), b));
    }
    if let Some(b) = mask_bytes(&s.deselected) {
        storage.push((text("dlc"), b));
    }
    Cbor::Map(vec![(text("s"), Cbor::Map(storage))])
}

/// A stored property list value as the reference converts it (`CBOR.from(plist:)`).
fn from_plist(v: &Value) -> Result<Cbor> {
    Ok(match v {
        Value::Int(i) => match *i as i64 {
            w if w < 0 => Cbor::Negative((-1 - w) as u64),
            w => Cbor::Unsigned(w as u64),
        },
        Value::Real32(f) => Cbor::Float(f64::from(*f)),
        Value::Real64(d) => Cbor::Float(*d),
        Value::Bool(b) => Cbor::Bool(*b),
        Value::Date(d) => Cbor::Tagged(1, Box::new(Cbor::Float(d + 978_307_200.0))),
        Value::Data(b) => Cbor::Bytes(b.to_vec()),
        Value::String(s) => Cbor::Text(s.to_string()),
        Value::Array(items) => Cbor::Array(items.iter().map(from_plist).collect::<Result<_>>()?),
        Value::Dict(pairs) => Cbor::Map(
            pairs
                .iter()
                .map(|(k, v)| Ok((text(k), from_plist(v)?)))
                .collect::<Result<_>>()?,
        ),
        Value::Null => Cbor::Null,
        Value::Uid(_) => return Err(bad("unsupported property list value in a snapshot entry")),
    })
}

fn changes(base: &Cbor, value: &Cbor) -> Option<Cbor> {
    if base == value {
        return None;
    }
    let (Cbor::Map(old), Cbor::Map(new)) = (base, value) else {
        return Some(value.clone());
    };
    let mut fields = Vec::new();
    for (k, v) in new {
        match lookup(old, k) {
            Some(before) => {
                if let Some(c) = changes(before, v) {
                    fields.push((k.clone(), c));
                }
            }
            None => fields.push((k.clone(), v.clone())),
        }
    }
    for (k, _) in old {
        if lookup(new, k).is_none() {
            fields.push((k.clone(), Cbor::Null));
        }
    }
    Some(Cbor::Map(fields))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn streams_stop_at_what_the_scene_has_left() {
        let stream = include_bytes!("../../../interop/vectors/contents-many.original.vmaxb");
        let fresh = Budget::default();
        assert!(read_contents_in(stream, &fresh).is_ok() && !fresh.spent());
        let nearly = Budget::default();
        nearly.used.set(codec::LIMIT - 16);
        assert!(read_contents_in(stream, &nearly).is_err());
        assert!(nearly.spent() && nearly.used.get() == codec::LIMIT + 1);
    }

    #[test]
    fn worked_record_stream() {
        let hex = "5658431ae30202096cc393c4c2010000000700000003000404000001000100000000000200000\
                   0f09c96ae000002000a0000000046 5af0dc";
        let bytes: Vec<u8> = hex
            .split_whitespace()
            .collect::<String>()
            .as_bytes()
            .chunks(2)
            .map(|p| u8::from_str_radix(std::str::from_utf8(p).unwrap(), 16).unwrap())
            .collect();
        let s = read_history(&bytes).unwrap();
        assert_eq!(s.len(), 1);
        assert_eq!((s[0].session, s[0].chunk, s[0].snapshot_type), (7, 3, 4));
        assert_eq!(
            s[0].voxels,
            Voxels::Span {
                first: 0,
                bytes: vec![2, 9].into()
            }
        );
        let mut damaged = bytes.clone();
        damaged[10] ^= 1;
        assert!(read_history(&damaged).is_err());
        assert!(read_history(b"VXC\x1a\xc0\x95\x75\xf0\x91")
            .unwrap()
            .is_empty());
    }

    #[test]
    fn plane_and_run_expansion() {
        let pairs = |mode, packed: &[u8], count, occupied| {
            voxel_pairs(mode, packed, count, occupied).map(|p| p.to_vec())
        };
        assert_eq!(pairs(1, &[1, 2, 1, 9], 2, 2), Some(vec![2, 9, 2, 9]));
        assert_eq!(
            pairs(2, &[0b101, 1, 2, 1, 9], 3, 2),
            Some(vec![2, 9, 0, 0, 2, 9])
        );
        assert_eq!(pairs(2, &[0b111, 1, 2, 1, 9], 3, 2), None);
        assert_eq!(pairs(2, &[1, 2, 0b10, 1, 9], 2, 2), None);
        assert_eq!(
            pairs(5, &[2, 3, 4, 9], 4, 4),
            Some(vec![0, 0, 0, 0, 4, 9, 4, 9])
        );
        assert_eq!(pairs(5, &[8], 4, 4), None);
    }

    /// SPEC §8 decoded one voxel at a time.
    fn unpack_each(data: &[u8], count: usize, occupied: usize) -> Option<Vec<u8>> {
        let bitmap = if occupied != count {
            count.div_ceil(8)
        } else {
            0
        };
        if data.len() < bitmap + 2 || data.len() > bitmap + 2 * occupied + 2 {
            return None;
        }
        let mut at = bitmap;
        let mut planes = [Vec::new(), Vec::new()];
        for plane in &mut planes {
            let k = usize::from(*data.get(at)?);
            let table = data.get(at + 1..at + 1 + k).filter(|_| k <= 16)?;
            at += 1 + k;
            let bits = [8, 0, 1, 2, 2, 4][k.min(5)];
            for i in 0..occupied {
                if bits == 0 {
                    plane.push(table[0]);
                    continue;
                }
                let byte = usize::from(*data.get(at + i * bits / 8)?);
                let index = (byte >> (i * bits % 8)) & (255 >> (8 - bits));
                plane.push(if k == 0 {
                    byte as u8
                } else {
                    *table.get(index)?
                });
            }
            at += (occupied * bits).div_ceil(8);
        }
        if at != data.len() {
            return None;
        }
        let mut pairs = vec![0; 2 * count];
        let mut next = 0;
        for index in 0..8 * count.div_ceil(8) {
            let set = if bitmap == 0 {
                index < count
            } else {
                (data[index / 8] >> (index % 8)) & 1 != 0
            };
            if set {
                if next >= occupied || index >= count {
                    return None;
                }
                pairs[2 * index] = planes[0][next];
                pairs[2 * index + 1] = planes[1][next];
                next += 1;
            }
        }
        (next == occupied).then_some(pairs)
    }

    #[test]
    fn unpacking_matches_a_voxel_at_a_time() {
        let mut seed = 0x9e37_79b9_7f4a_7c15u64;
        let mut random = |n: usize| {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            (seed % n as u64) as usize
        };
        let mut sparse_with_full_bytes = [0; 17];
        for _ in 0..40_000 {
            let count = 1 + random(70);
            let mut data: Vec<u8> = (0..count.div_ceil(8))
                .map(|_| [0, 0xff, random(256) as u8][random(3)])
                .collect();
            if random(8) != 0 && count % 8 != 0 {
                *data.last_mut().unwrap() &= (1u8 << (count % 8)) - 1;
            }
            let mut occupied: usize = data.iter().map(|b| b.count_ones() as usize).sum();
            if occupied == count || random(4) == 0 {
                data.clear();
                occupied = count;
            }
            let occupied = match random(16) {
                0 => occupied + 1,
                1 => occupied.saturating_sub(1),
                _ => occupied,
            };
            let full = occupied != count && data.contains(&0xff);
            let ks = [0, 1].map(|_| [0, 1, 2, 3, 4, 5, 9, 16][random(8)]);
            for k in ks {
                data.push(k as u8);
                data.extend((0..k).map(|_| random(256) as u8));
                let bits = [8, 0, 1, 2, 2, 4][k.min(5)];
                let mut packed = vec![0u8; (occupied * bits).div_ceil(8)];
                for i in (0..occupied).filter(|_| bits > 0) {
                    let limit = if k == 0 || random(64) == 0 {
                        1 << bits
                    } else {
                        k
                    };
                    packed[i * bits / 8] |= (random(limit) << (i * bits % 8)) as u8;
                }
                data.extend(packed);
            }
            match random(16) {
                0 => drop(data.pop()),
                1 => data.push(random(256) as u8),
                _ => {}
            }
            let expected = unpack_each(&data, count, occupied);
            assert_eq!(
                voxel_pairs(1, &data, count, occupied).as_deref(),
                expected.as_deref(),
                "{data:?} {count} {occupied}"
            );
            if full && expected.is_some() {
                for k in ks {
                    sparse_with_full_bytes[k] += 1;
                }
            }
        }
        for k in [0, 1, 2, 3, 5, 16] {
            assert!(
                sparse_with_full_bytes[k] > 100,
                "{sparse_with_full_bytes:?}"
            );
        }
    }

    fn varint(mut n: usize, out: &mut Vec<u8>) {
        while n >= 128 {
            out.push(n as u8 | 128);
            n >>= 7;
        }
        out.push(n as u8);
    }

    /// A compact history file from (record type, payload, LZ4 raw length).
    fn history(records: &[(u8, &[u8], Option<usize>)]) -> Vec<u8> {
        let mut out = MAGIC.to_vec();
        for (i, (code, payload, raw)) in records.iter().enumerate() {
            let more = i + 1 < records.len();
            let mut header =
                vec![0xc0 | code | if more { 0x20 } else { 0 } | if raw.is_some() { 8 } else { 0 }];
            if more {
                varint(payload.len(), &mut header);
            }
            if let Some(raw) = raw {
                varint(*raw, &mut header);
            }
            let crc = crc32c(&header, crc32c(payload, 0));
            out.extend(header);
            out.extend_from_slice(payload);
            out.extend(crc.to_le_bytes());
        }
        out
    }

    #[test]
    fn runs_inflate_only_when_a_descriptor_reaches_them() {
        let garbage: &[u8] = &[0xff; 4];
        let mut records = vec![(SDAT, garbage, Some(RUN_LIMIT)); 300];
        records.push((SIDX, &[0, 0, 0, 0], None));
        let error = read_history(&history(&records)).unwrap_err().to_string();
        assert!(error.contains("unreferenced"), "{error}");
        for raw in [0, RUN_LIMIT + 1] {
            let error = read_history(&history(&[
                (SDAT, garbage, Some(raw)),
                (SIDX, &[0; 4], None),
            ]))
            .unwrap_err()
            .to_string();
            assert!(error.contains("SDAT length"), "{error}");
        }
        let error = read_history(&vxc(&[(b"SDAT", 2 * RUN_LIMIT)]))
            .unwrap_err()
            .to_string();
        assert!(error.contains("SDAT length"), "{error}");
    }

    /// A VXC history of LZ4 records holding garbage: name and declared size.
    fn vxc(records: &[(&[u8; 4], usize)]) -> Vec<u8> {
        let mut out = MAGIC.to_vec();
        out.extend([1, 0, 0, 0]);
        out.extend(b"OSNP");
        out.extend([0; 12]);
        out.extend((records.len() as u32).to_le_bytes());
        out.extend(crc32c(&out, 0).to_le_bytes());
        for (name, raw) in records {
            out.extend(*name);
            out.extend((2u32 | 1 << 8).to_le_bytes());
            out.extend(8u64.to_le_bytes());
            out.extend((*raw as u64).to_le_bytes());
            out.extend(crc32c(&[0xff; 8], 0).to_le_bytes());
            out.extend([0; 4]);
            out.extend([0xff; 8]);
        }
        out
    }

    #[test]
    fn descriptors_share_one_blob() {
        let mut sidx = 3u32.to_le_bytes().to_vec();
        for _ in 0..3 {
            sidx.extend(0i32.to_le_bytes());
            sidx.extend([0, 0, 0, 4, 0, 0, 2, 0, 2, 0]);
            sidx.extend(0u32.to_le_bytes());
            sidx.extend(4u32.to_le_bytes());
            sidx.extend(crc32c(&[0; 4], 0).to_le_bytes());
        }
        sidx.extend([0; 27]);
        let s = read_history(&history(&[(SDAT, &[0; 4], None), (SIDX, &sidx, None)])).unwrap();
        let spans: Vec<&plist::Bytes> = s
            .iter()
            .filter_map(|s| match &s.voxels {
                Voxels::Span { bytes, .. } => Some(bytes),
                _ => None,
            })
            .collect();
        assert_eq!(spans.len(), 3);
        assert!(spans.iter().all(|b| b.as_ptr() == spans[0].as_ptr()));
    }

    #[test]
    fn records_pass_the_gate_before_anything_inflates() {
        let garbage: &[u8] = &[0xff; 4];
        let fails = |records: &[(u8, &[u8], Option<usize>)], expected: &str| {
            let error = read_history(&history(records)).unwrap_err().to_string();
            assert!(error.contains(expected), "{error}");
        };
        let large = Some(256 << 20);
        fails(
            &[(MASK, garbage, large), (SMSK, garbage, large)],
            "duplicate",
        );
        fails(&[(SIDX, &[0; 4], None), (SIDX, &[0; 4], None)], "duplicate");
        let gib = Some(codec::LIMIT);
        fails(
            &[(MASK, garbage, gib), (SIDX, garbage, Some(4))],
            "--max-decoded-mib",
        );
        fails(
            &[(MASK, garbage, Some(1025)), (SIDX, &[0; 4], None)],
            "larger",
        );
        fails(&[(MASK, garbage, Some(1024)), (SIDX, &[0; 4], None)], "LZ4");
        let unknown = vxc(&[
            (b"JUNK", 512 << 20),
            (b"JUNK", 512 << 20),
            (b"JUNK", 512 << 20),
        ]);
        assert!(read_history(&unknown).unwrap().is_empty());
    }

    fn dict(pairs: &[(&str, Value)]) -> Value {
        Value::Dict(
            pairs
                .iter()
                .map(|(k, v)| ((*k).into(), v.clone()))
                .collect(),
        )
    }

    #[test]
    fn original_snapshots_need_a_chunk_id() {
        let zero = Value::Array(vec![Value::Int(0); 4]);
        let stats = dict(&[
            ("count", Value::Int(0)),
            ("scount", Value::Int(0)),
            ("min", zero.clone()),
            ("max", zero.clone()),
            ("smin", zero.clone()),
            ("smax", zero),
            ("extent", dict(&[("o", Value::Int(0))])),
        ]);
        let entry = |c: Option<i128>| {
            let mut id = vec![("s", Value::Int(1)), ("t", Value::Int(4))];
            id.extend(c.map(|c| ("c", Value::Int(c))));
            dict(&[("s", dict(&[("id", dict(&id)), ("st", stats.clone())]))])
        };
        assert_eq!(v1_snapshot(&entry(Some(4095))).unwrap().chunk, 4095);
        for c in [None, Some(-1), Some(4096)] {
            assert!(v1_snapshot(&entry(c)).is_err(), "{c:?}");
        }
    }

    #[test]
    fn original_roots_hold_no_uid_or_null() {
        for bad in [Value::Uid(1), Value::Null] {
            let entry = dict(&[("s", dict(&[("x", Value::Array(vec![bad]))]))]);
            let root = dict(&[
                ("v", Value::Int(4)),
                ("snapshots", Value::Array(vec![entry])),
            ]);
            assert!(!foundation_value(&root));
        }
        assert!(foundation_value(&dict(&[("v", Value::Int(4))])));
    }

    #[test]
    fn extras_integers_wrap_to_signed_64_bits() {
        let cases: [(i128, &[u8]); 5] = [
            (5, &[0x05]),
            (-3, &[0x22]),
            (i128::from(u64::MAX), &[0x20]),
            (
                1 << 63,
                &[0x3b, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff],
            ),
            (
                (1 << 63) - 1,
                &[0x1b, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff],
            ),
        ];
        for (value, expected) in cases {
            assert_eq!(
                cbor::encoded(&from_plist(&Value::Int(value)).unwrap()),
                expected
            );
        }
    }

    #[test]
    fn reencoding_merges_equal_reals_in_write_order() {
        let (zero, negative) = (Value::Real64(0.0), Value::Real64(-0.0));
        let mut root = dict(&[
            ("b", negative.clone()),
            (
                "a",
                Value::Array(vec![zero.clone(), Value::Real64(f64::NAN)]),
            ),
            ("c", Value::Real32(-0.0)),
            ("d", Value::Date(-0.0)),
            ("e", Value::Real64(f64::NAN)),
        ]);
        reencode(&mut root, &mut HashMap::new());
        let bits = |k: &str| match root.get(k) {
            Some(Value::Real64(d) | Value::Date(d)) => d.to_bits(),
            Some(Value::Real32(f)) => u64::from(f.to_bits()),
            _ => unreachable!(),
        };
        assert_eq!(bits("b"), 0);
        assert_eq!(bits("c"), u64::from((-0.0f32).to_bits()));
        assert_eq!(bits("d"), (-0.0f64).to_bits());
        assert!(matches!(root.get("e"), Some(Value::Real64(d)) if d.is_nan()));
        let mut later = dict(&[("a", Value::Array(vec![negative])), ("b", zero)]);
        reencode(&mut later, &mut HashMap::new());
        assert!(matches!(later.get("b"), Some(Value::Real64(d)) if d.is_sign_negative()));
    }

    #[test]
    fn extension_and_mask_keys_are_integers() {
        let fields = read_extensions(&[0xa1, 0xf9, 0x3c, 0x00, 0xa0], 2).unwrap();
        assert_eq!(fields, vec![None, Some(4..5)]);
        for tail in [
            &[0xa1, 0xf9, 0x3e, 0x00, 0xa0][..],
            &[0xa1, 0x80, 0xa0],
            &[0xa1, 0xa0, 0xa0],
            &[0xa1, 0x61, 0x31, 0xa0],
            &[0xa2, 0x01, 0xa0, 0xf9, 0x3c, 0x00, 0xa0],
        ] {
            assert!(read_extensions(tail, 2).is_err(), "{tail:?}");
        }
        let smsk = |payload: &[u8]| read_masks(Some((SMSK, payload)), 2);
        assert!(smsk(&[0xa1, 0x01, 0x82, 0xf6, 0x40]).is_ok());
        for key in [&[0xf9, 0x3c, 0x00][..], &[0x80], &[0xa0], &[0x20]] {
            let mut payload = vec![0xa1];
            payload.extend_from_slice(key);
            payload.extend([0x82, 0xf6, 0x40]);
            assert!(smsk(&payload).is_err(), "{key:?}");
        }
    }
}
