use crate::cbor::{self, Cbor};
use crate::hash::crc32c;
use crate::object::{self, Budget, Kind, Mask, Snapshot, Stats, Voxels, VOXELS_PER_CHUNK};
use crate::plist::{self, Value};
use crate::{bad, codec, lzfse, put_length, LIMIT, MAGIC};
use std::collections::HashMap;
use std::fs;
use std::io::{ErrorKind, Result};
use std::path::Path;
use std::sync::Arc;

const NONE: u8 = 0;
const META: u8 = 1;
const SIDX: u8 = 2;
const SDAT: u8 = 3;
const MASK: u8 = 5;
const CONTENTS: u8 = 0x80;
const HISTORY: u8 = 0xc0;
const RUN_LIMIT: usize = 1 << 20;
const DESCRIPTOR: usize = 26;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Encoding {
    Compact,
    Original,
    Plist,
}

struct Record {
    code: u8,
    codec: u8,
    raw: usize,
    bytes: Vec<u8>,
    stored: bool,
}

fn record(code: u8, codec: u8, payload: Vec<u8>) -> Record {
    Record {
        code,
        codec,
        raw: payload.len(),
        bytes: payload,
        stored: false,
    }
}

fn seal(r: Record, stream: bool) -> Record {
    if r.stored || r.codec == 0 || r.bytes.is_empty() {
        return Record {
            codec: if r.stored { r.codec } else { 0 },
            stored: true,
            ..r
        };
    }
    let stored = if r.codec == 1 {
        codec::lz4_encode(&r.bytes)
    } else {
        lzfse::encode(&r.bytes, stream)
    };
    if stored.len() < r.bytes.len() {
        return Record {
            bytes: stored,
            stored: true,
            ..r
        };
    }
    Record {
        codec: 0,
        stored: true,
        ..r
    }
}

fn run_record(data: Vec<u8>) -> Record {
    record(SDAT, if data.len() < 256 { 1 } else { 2 }, data)
}

fn metadata_record(metadata: &[u8]) -> Record {
    let stored = lzfse::encode(metadata, true);
    if stored.len() <= metadata.len() {
        return Record {
            code: META,
            codec: 2,
            raw: metadata.len(),
            bytes: stored,
            stored: true,
        };
    }
    seal(record(META, 0, metadata.to_vec()), false)
}

fn frame(out: &mut Vec<u8>, inflated: &mut usize, kind: u8, r: &Record, more: bool) -> Result<()> {
    if r.bytes.len() > LIMIT {
        return Err(bad("record exceeds 1 GiB"));
    }
    if r.codec != 0 {
        *inflated += r.raw;
        if *inflated > LIMIT {
            return Err(bad("records inflate past 1 GiB"));
        }
    }
    let start = out.len();
    out.push(kind | r.code | r.codec << 3 | if more { 0x20 } else { 0 });
    if more {
        put_length(out, r.bytes.len());
    }
    if r.codec != 0 && !(r.code == META && !more) {
        put_length(out, r.raw);
    }
    let header = out.len();
    out.extend_from_slice(&r.bytes);
    let crc = crc32c(&out[start..header], crc32c(&r.bytes, 0));
    out.extend_from_slice(&crc.to_le_bytes());
    Ok(())
}

fn signed(out: &mut Vec<u8>, v: i64) {
    let mut u = ((v << 1) ^ (v >> 63)) as u64;
    while u >= 128 {
        out.push(u as u8 | 128);
        u >>= 7;
    }
    out.push(u as u8);
}

fn write_stats(out: &mut Vec<u8>, t: &Stats) {
    let mut vectors = vec![t.min, t.max, t.selected_min, t.selected_max];
    let mut flags = 0u16;
    if t.extent_min != t.min {
        flags |= 1;
        vectors.push(t.extent_min);
    }
    if t.extent_max != t.max {
        flags |= 2;
        vectors.push(t.extent_max);
    }
    if let Some(r) = &t.extent_region {
        flags |= 4 | if r.flat { 64 } else { 0 };
    }
    flags |= if t.position_sum.is_some() { 8 } else { 0 }
        | if t.extent_count.is_some() { 16 } else { 0 }
        | if t.selected_position_sum.is_some() {
            32
        } else {
            0
        };
    for (i, v) in vectors.iter().enumerate() {
        if *v != object::split(v[3]) {
            flags |= 1 << (8 + i);
        }
    }
    out.extend_from_slice(&flags.to_le_bytes());
    for v in [t.count, t.selected_count, t.extent_order] {
        signed(out, v);
    }
    for (i, v) in vectors.iter().enumerate() {
        signed(out, v[3]);
        if flags & (1 << (8 + i)) != 0 {
            v[..3].iter().for_each(|&x| signed(out, x));
        }
    }
    if let Some(r) = &t.extent_region {
        for axis in 0..3 {
            signed(out, r.min[axis]);
            signed(out, r.max[axis]);
        }
    }
    t.position_sum
        .iter()
        .flatten()
        .for_each(|&x| signed(out, x));
    t.extent_count.iter().for_each(|&x| signed(out, x));
    t.selected_position_sum
        .iter()
        .flatten()
        .for_each(|&x| signed(out, x));
}

fn span(s: &Snapshot) -> Option<(u16, &[u8])> {
    match &s.voxels {
        Voxels::Span { first, bytes } if !bytes.is_empty() => Some((*first, bytes)),
        _ => None,
    }
}

fn check(snapshots: &[Snapshot]) -> Result<()> {
    let mut sidx = 4 + DESCRIPTOR * snapshots.len();
    let mut extras = 0usize;
    let mut scratch = Vec::new();
    for s in snapshots {
        if i32::try_from(s.session).is_err()
            || !(0..4096).contains(&s.chunk)
            || !(0..256).contains(&s.snapshot_type)
        {
            return Err(bad("snapshot identifier"));
        }
        match (&s.voxels, span(s)) {
            (_, Some((first, data))) => {
                let n = data.len() / 2;
                if data.len() % 2 != 0
                    || usize::from(first) >= VOXELS_PER_CHUNK
                    || n > VOXELS_PER_CHUNK - usize::from(first)
                {
                    return Err(bad("snapshot voxel bounds"));
                }
            }
            (Voxels::Empty { first } | Voxels::Span { first, .. }, None)
                if usize::from(*first) > VOXELS_PER_CHUNK =>
            {
                return Err(bad("empty snapshot offset"));
            }
            _ => {}
        }
        for m in [&s.occupied, &s.deselected] {
            if matches!(m, Mask::Bytes(b) if b.len() != 256) {
                return Err(bad("a layer mask must be 256 bytes"));
            }
        }
        scratch.clear();
        if let Some(x) = &s.extras {
            if !matches!(cbor::decode(x)?, Cbor::Map(_)) {
                return Err(bad("snapshot extras are not a CBOR map"));
            }
            cbor::head(0, extras as u64, &mut scratch);
            sidx += x.len();
            extras += 1;
        }
        write_stats(&mut scratch, &s.stats);
        sidx += scratch.len();
    }
    if extras > 0 {
        scratch.clear();
        cbor::head(5, extras as u64, &mut scratch);
        sidx += scratch.len();
    }
    if sidx > LIMIT {
        return Err(bad("snapshot index exceeds 1 GiB"));
    }
    Ok(())
}

#[derive(Default)]
struct Scratch {
    layers: Vec<u8>,
    colours: Vec<u8>,
    packed: Vec<u8>,
    runs: Vec<u8>,
}

fn packed_plane(plane: &[u8], out: &mut Vec<u8>) {
    let mut index = [u8::MAX; 256];
    let mut table = [0u8; 16];
    let mut entries = 0;
    for &v in plane {
        if index[usize::from(v)] == u8::MAX {
            if entries == 16 {
                out.push(0);
                out.extend_from_slice(plane);
                return;
            }
            index[usize::from(v)] = entries as u8;
            table[entries] = v;
            entries += 1;
        }
    }
    let bits = match entries {
        0 | 1 => 0,
        2 => 1,
        3 | 4 => 2,
        _ => 4,
    };
    if entries == 0 || entries + (plane.len() * bits).div_ceil(8) >= plane.len() {
        out.push(0);
        out.extend_from_slice(plane);
        return;
    }
    out.push(entries as u8);
    out.extend_from_slice(&table[..entries]);
    if let Some(step) = 8usize.checked_div(bits) {
        for group in plane.chunks(step) {
            let byte = group
                .iter()
                .enumerate()
                .fold(0u8, |b, (j, &v)| b | index[usize::from(v)] << (j * bits));
            out.push(byte);
        }
    }
}

fn pack(data: &[u8], s: &mut Scratch) -> usize {
    let count = data.len() / 2;
    let bitmap = count.div_ceil(8);
    s.packed.clear();
    s.packed.resize(bitmap, 0);
    s.layers.clear();
    s.colours.clear();
    for (i, p) in data.as_chunks::<2>().0.iter().enumerate() {
        if p[0] | p[1] != 0 {
            s.packed[i >> 3] |= 1 << (i & 7);
            s.layers.push(p[0]);
            s.colours.push(p[1]);
        }
    }
    let occupied = s.layers.len();
    if bitmap + 2 * occupied < data.len() {
        packed_plane(&s.layers, &mut s.packed);
        packed_plane(&s.colours, &mut s.packed);
        return occupied;
    }
    s.packed.clear();
    s.layers.clear();
    s.colours.clear();
    for p in data.as_chunks::<2>().0 {
        s.layers.push(p[0]);
        s.colours.push(p[1]);
    }
    packed_plane(&s.layers, &mut s.packed);
    packed_plane(&s.colours, &mut s.packed);
    count
}

fn pair_runs(data: &[u8], capacity: usize, out: &mut Vec<u8>) -> bool {
    out.clear();
    let pairs = data.as_chunks::<2>().0;
    let mut start = 0;
    while start < pairs.len() {
        let pair = pairs[start];
        let stop = start
            + 1
            + pairs[start + 1..]
                .iter()
                .take_while(|&&p| p == pair)
                .count();
        let nonzero = pair != [0, 0];
        let mut token = 2 * (stop - start - 1) + usize::from(nonzero);
        loop {
            if out.len() == capacity {
                return false;
            }
            out.push((token & 127) as u8 | if token >= 128 { 128 } else { 0 });
            token >>= 7;
            if token == 0 {
                break;
            }
        }
        if nonzero {
            if capacity - out.len() < 2 {
                return false;
            }
            out.extend_from_slice(&pair);
        }
        start = stop;
    }
    true
}

fn representation(
    data: &[u8],
    small_batch: bool,
    single: bool,
    s: &mut Scratch,
) -> (u8, usize, Option<Record>) {
    let count = data.len() / 2;
    let samples = pack(data, s);
    let packed = s.packed.len().min(data.len());
    let (mode, occupied) = if s.packed.len() >= data.len() {
        (4, count)
    } else if samples == count {
        (1, count)
    } else {
        (2, samples)
    };
    if small_batch
        && packed >= 64
        && (!single || packed <= 8192)
        && pair_runs(data, 8192.min(packed + packed / 4), &mut s.runs)
    {
        if !single {
            return (5, count, None);
        }
        let standard = if mode == 4 { data } else { &s.packed };
        let primary = seal(run_record(standard.to_vec()), false);
        let alternate = seal(run_record(s.runs.clone()), false);
        if primary.bytes.len() <= alternate.bytes.len() {
            return (mode, occupied, Some(primary));
        }
        return (5, count, Some(alternate));
    }
    (mode, occupied, None)
}

fn mask_mode(value: &Mask, before: &Mask) -> u8 {
    match (value, before) {
        (Mask::Absent, _) => 0,
        (Mask::Empty, _) => 1,
        (Mask::Bytes(v), Mask::Bytes(b)) if v == b => 2,
        _ => 3,
    }
}

fn write_mask(out: &mut Vec<u8>, mask: &Mask) {
    let Mask::Bytes(bytes) = mask else { return };
    let set = bytes.iter().filter(|&&b| b != 0).count();
    if set >= 128 {
        out.push(255);
        out.extend_from_slice(bytes);
        return;
    }
    out.push(set as u8);
    for (i, &b) in bytes.iter().enumerate().filter(|(_, &b)| b != 0) {
        out.extend_from_slice(&[i as u8, b]);
    }
}

fn mask_record(snapshots: &[Snapshot]) -> Option<Record> {
    let has = |s: &Snapshot| s.occupied != Mask::Absent || s.deselected != Mask::Absent;
    if !snapshots.iter().any(has) {
        return None;
    }
    let mut out = Vec::new();
    let mut previous = (&Mask::Absent, &Mask::Absent);
    for s in snapshots {
        let (a, b) = (
            mask_mode(&s.occupied, previous.0),
            mask_mode(&s.deselected, previous.1),
        );
        out.push(a | b << 2);
        if a == 3 {
            write_mask(&mut out, &s.occupied);
        }
        if b == 3 {
            write_mask(&mut out, &s.deselected);
        }
        previous = (&s.occupied, &s.deselected);
    }
    Some(record(MASK, 1, out))
}

#[derive(Clone, Copy)]
struct Piece {
    mode: u8,
    occupied: usize,
    offset: usize,
    length: usize,
    crc: u32,
}

fn descriptor(table: &mut Vec<u8>, mode: u8, first: u16, count: usize, p: &Piece) {
    table.push(mode);
    table.extend_from_slice(&first.to_le_bytes());
    table.extend_from_slice(&(count as u16).to_le_bytes());
    table.extend_from_slice(&(p.occupied as u16).to_le_bytes());
    table.extend_from_slice(&(p.offset as u32).to_le_bytes());
    table.extend_from_slice(&(p.length as u32).to_le_bytes());
    table.extend_from_slice(&p.crc.to_le_bytes());
}

fn encode_runs(
    snapshots: &[Snapshot],
    limit: usize,
    emit: &mut dyn FnMut(Record) -> Result<()>,
) -> Result<(Record, Option<Record>)> {
    check(snapshots)?;
    let n = snapshots.len();
    let mut table = Vec::with_capacity(4 + (DESCRIPTOR + 8) * n);
    table.extend_from_slice(&(n as u32).to_le_bytes());
    let voxel_size: usize = if n <= 8 {
        snapshots
            .iter()
            .filter_map(span)
            .map(|(_, d)| d.len())
            .sum()
    } else {
        0
    };
    let small_batch = (4096..=65536).contains(&voxel_size);
    let mut scratch = Scratch::default();
    let mut offsets: HashMap<u32, (&[u8], Piece)> = HashMap::new();
    let mut collided: HashMap<&[u8], Piece> = HashMap::new();
    let mut previous: Option<(&[u8], Piece)> = None;
    let mut data_bytes = Vec::new();
    let mut single_run = None;
    let mut total = 0usize;
    let empty = Piece {
        mode: 0,
        occupied: 0,
        offset: 0,
        length: 0,
        crc: 0,
    };
    for s in snapshots {
        table.extend_from_slice(&(s.session as i32).to_le_bytes());
        table.extend_from_slice(&(s.chunk as u16).to_le_bytes());
        table.push(s.snapshot_type as u8);
        let Some((first, data)) = span(s) else {
            match &s.voxels {
                Voxels::Absent => descriptor(&mut table, 0, 0, 0, &empty),
                Voxels::Empty { first } | Voxels::Span { first, .. } => {
                    descriptor(&mut table, 3, *first, 0, &empty)
                }
            }
            continue;
        };
        let piece = match previous.filter(|(d, _)| *d == data) {
            Some((_, p)) => p,
            None => {
                let crc = crc32c(data, 0);
                let first = offsets.get(&crc).copied();
                let known = match first {
                    Some((d, p)) if d == data => Some(p),
                    Some(_) => collided.get(data).copied(),
                    None => None,
                };
                match known {
                    Some(p) => p,
                    None => {
                        let (mode, occupied, sealed) =
                            representation(data, small_batch, n == 1, &mut scratch);
                        if sealed.is_some() {
                            single_run = sealed;
                        }
                        let packed: &[u8] = match mode {
                            4 => data,
                            5 => &scratch.runs,
                            _ => &scratch.packed,
                        };
                        if !data_bytes.is_empty() && data_bytes.len() + packed.len() > limit {
                            emit(run_record(std::mem::take(&mut data_bytes)))?;
                        }
                        if total + packed.len() > 0xffff_ffff {
                            return Err(bad("snapshot data exceeds 4 GiB"));
                        }
                        let p = Piece {
                            mode,
                            occupied,
                            offset: total,
                            length: packed.len(),
                            crc,
                        };
                        if first.is_some() {
                            collided.insert(data, p);
                        } else {
                            offsets.insert(crc, (data, p));
                        }
                        data_bytes.extend_from_slice(packed);
                        total += packed.len();
                        p
                    }
                }
            }
        };
        previous = Some((data, piece));
        descriptor(&mut table, piece.mode, first, data.len() / 2, &piece);
    }
    if !data_bytes.is_empty() {
        emit(single_run.unwrap_or_else(|| run_record(data_bytes)))?;
    }
    for s in snapshots {
        write_stats(&mut table, &s.stats);
    }
    let extras: Vec<(usize, &[u8])> = snapshots
        .iter()
        .enumerate()
        .filter_map(|(i, s)| s.extras.as_deref().map(|x| (i, x)))
        .collect();
    if !extras.is_empty() {
        cbor::head(5, extras.len() as u64, &mut table);
        for (i, x) in &extras {
            cbor::head(0, *i as u64, &mut table);
            table.extend_from_slice(x);
        }
    }
    let codec = if extras.is_empty() { 1 } else { 2 };
    Ok((record(SIDX, codec, table), mask_record(snapshots)))
}

fn compact(kind: u8, metadata: Option<Record>, snapshots: &[Snapshot]) -> Result<Vec<u8>> {
    let mut out = MAGIC.to_vec();
    let mut inflated = 0;
    if snapshots.len() > 8 {
        let stream = metadata.as_ref().is_some_and(|m| m.raw >= 4096);
        if let Some(m) = &metadata {
            frame(&mut out, &mut inflated, kind, m, true)?;
        }
        let voxels: usize = snapshots
            .iter()
            .filter_map(span)
            .map(|(_, d)| d.len())
            .sum();
        let limit = if kind == HISTORY || voxels >= 128 << 20 {
            RUN_LIMIT
        } else {
            64 << 10
        };
        let mut append = |r: Record, more: bool| {
            let stream = stream && r.raw <= limit;
            frame(&mut out, &mut inflated, kind, &seal(r, stream), more)
        };
        let (index, mask) = encode_runs(snapshots, limit, &mut |r| append(r, true))?;
        if let Some(m) = mask {
            append(m, true)?;
        }
        append(index, false)?;
        return Ok(out);
    }
    let mut records: Vec<Record> = metadata.into_iter().collect();
    if !snapshots.is_empty() {
        let mut runs = Vec::new();
        let (index, mask) = encode_runs(snapshots, RUN_LIMIT, &mut |r| {
            runs.push(seal(r, false));
            Ok(())
        })?;
        records.push(seal(index, false));
        records.extend(runs);
        records.extend(mask.map(|m| seal(m, false)));
    }
    if records.is_empty() {
        records.push(seal(record(NONE, 0, Vec::new()), false));
    }
    for (i, r) in records.iter().enumerate() {
        frame(&mut out, &mut inflated, kind, r, i + 1 < records.len())?;
    }
    Ok(out)
}

fn check_metadata(metadata: &[u8]) -> Result<Value> {
    if !metadata.starts_with(plist::MAGIC) {
        return Err(bad("expected binary object metadata"));
    }
    if metadata.len() > LIMIT {
        return Err(bad("metadata size"));
    }
    let root = plist::parse(metadata)?;
    if root.as_dict().is_none() {
        return Err(bad("object metadata is not a dictionary"));
    }
    Ok(root)
}

pub fn write_contents(metadata: &[u8], snapshots: &[Snapshot]) -> Result<Vec<u8>> {
    check_metadata(metadata)?;
    compact(CONTENTS, Some(metadata_record(metadata)), snapshots)
}

pub fn write_history(snapshots: &[Snapshot]) -> Result<Vec<u8>> {
    compact(HISTORY, None, snapshots)
}

const APP_FLOAT_KEYS: [&str; 15] = [
    "aq", "o", "t_p", "t_r", "t_s", "t_po", "t_prp", "e_c", "e_mi", "e_ma", "e_cm", "ikb", "sic",
    "mc", "rc",
];

fn sort(pairs: &mut [(Arc<str>, Value)]) {
    pairs.sort_by(|a, b| a.0.cmp(&b.0));
}

fn ordered(v: &Value) -> Result<Value> {
    Ok(match v {
        Value::Null | Value::Uid(_) => return Err(bad("unsupported property list value")),
        Value::Array(items) => Value::Array(items.iter().map(ordered).collect::<Result<_>>()?),
        Value::Dict(pairs) => {
            let mut pairs = pairs
                .iter()
                .map(|(k, v)| Ok((k.clone(), ordered(v)?)))
                .collect::<Result<Vec<_>>>()?;
            sort(&mut pairs);
            Value::Dict(pairs)
        }
        _ => v.clone(),
    })
}

fn diagnostic(c: &Cbor) -> String {
    let list = |items: Vec<String>, n: usize, open: &str, close: &str| {
        let more = if n > 8 {
            format!(", … ({n})")
        } else {
            String::new()
        };
        format!("{open}{}{more}{close}", items.join(", "))
    };
    match c {
        Cbor::Unsigned(u) => u.to_string(),
        Cbor::Negative(n) => (-1 - i128::from(*n)).to_string(),
        Cbor::Bytes(b) => format!("h'{} bytes'", b.len()),
        Cbor::Text(s) if s.chars().count() > 80 => {
            format!("\"{}…\"", s.chars().take(80).collect::<String>())
        }
        Cbor::Text(s) => format!("\"{s}\""),
        Cbor::Array(items) => list(
            items.iter().take(8).map(diagnostic).collect(),
            items.len(),
            "[",
            "]",
        ),
        Cbor::Map(pairs) => {
            let mut keys: Vec<(Vec<u8>, &Cbor, &Cbor)> = pairs
                .iter()
                .map(|(k, v)| (cbor::encoded(k), k, v))
                .collect();
            keys.sort_by(|a, b| a.0.cmp(&b.0));
            let items: Vec<String> = keys
                .iter()
                .take(32)
                .map(|(_, k, v)| format!("{}: {}", diagnostic(k), diagnostic(v)))
                .collect();
            let more = if pairs.len() > 32 {
                format!(", … ({})", pairs.len())
            } else {
                String::new()
            };
            format!("{{{}{more}}}", items.join(", "))
        }
        Cbor::Tagged(t, v) => format!("{t}({})", diagnostic(v)),
        Cbor::Simple(s) => format!("simple({s})"),
        Cbor::Bool(b) => b.to_string(),
        Cbor::Null => "null".into(),
        Cbor::Undefined => "undefined".into(),
        Cbor::Float(d) => format!("{d:?}"),
    }
}

fn key_name(k: &Cbor) -> Arc<str> {
    match k {
        Cbor::Text(s) => s.as_str().into(),
        _ => diagnostic(k).into(),
    }
}

fn number(c: &Cbor) -> f64 {
    match *c {
        Cbor::Unsigned(u) => u as f64,
        Cbor::Negative(n) => -1.0 - n as f64,
        Cbor::Float(d) => d,
        _ => 0.0,
    }
}

fn plist_value(c: &Cbor, key: Option<&str>) -> Value {
    match c {
        Cbor::Bool(b) => Value::Bool(*b),
        Cbor::Unsigned(u) => Value::Int(i128::from(*u)),
        Cbor::Negative(n) if *n <= i64::MAX as u64 => Value::Int(-1 - i128::from(*n)),
        Cbor::Negative(n) => Value::Real64(-1.0 - *n as f64),
        Cbor::Float(d) => {
            let app = key.is_some_and(|k| APP_FLOAT_KEYS.contains(&k));
            if app && (d.is_nan() || f64::from(*d as f32) == *d) {
                Value::Real32(*d as f32)
            } else {
                Value::Real64(*d)
            }
        }
        Cbor::Bytes(b) => Value::Data(b.clone().into()),
        Cbor::Text(s) => Value::String(s.as_str().into()),
        Cbor::Null | Cbor::Undefined => Value::String("".into()),
        Cbor::Simple(s) => Value::Int(i128::from(*s)),
        Cbor::Tagged(1, v) => Value::Date(number(v) - 978_307_200.0),
        Cbor::Tagged(_, v) => plist_value(v, key),
        Cbor::Array(items) => Value::Array(items.iter().map(|x| plist_value(x, key)).collect()),
        Cbor::Map(pairs) => {
            let mut pairs: Vec<(Arc<str>, Value)> = pairs
                .iter()
                .map(|(k, v)| {
                    let name = key_name(k);
                    let value = plist_value(v, Some(&name));
                    (name, value)
                })
                .collect();
            sort(&mut pairs);
            Value::Dict(pairs)
        }
    }
}

fn restore(value: Value, fields: &Cbor, key: Option<&str>) -> Value {
    let (Value::Dict(mut pairs), Cbor::Map(updates)) = (value, fields) else {
        return plist_value(fields, key);
    };
    let mut added = Vec::new();
    for (k, v) in updates {
        let at = match k {
            Cbor::Text(t) => pairs.iter().position(|(n, _)| **n == **t),
            _ => None,
        };
        match (at, v) {
            (Some(i), Cbor::Null) => drop(pairs.remove(i)),
            (Some(i), _) => {
                let old = std::mem::replace(&mut pairs[i].1, Value::Null);
                let name = pairs[i].0.clone();
                pairs[i].1 = restore(old, v, Some(&name));
            }
            (None, Cbor::Null) => {}
            (None, _) => {
                let name = key_name(k);
                let value = plist_value(v, Some(&name));
                added.push((name, value));
            }
        }
    }
    pairs.extend(added);
    sort(&mut pairs);
    Value::Dict(pairs)
}

fn dict(pairs: Vec<(&str, Value)>) -> Value {
    let mut pairs: Vec<(Arc<str>, Value)> = pairs.into_iter().map(|(k, v)| (k.into(), v)).collect();
    sort(&mut pairs);
    Value::Dict(pairs)
}

fn ints(v: &[i64]) -> Value {
    Value::Array(v.iter().map(|&x| Value::Int(i128::from(x))).collect())
}

fn mask_value(m: &Mask) -> Option<Value> {
    match m {
        Mask::Absent => None,
        Mask::Empty => Some(Value::Data(Vec::new().into())),
        Mask::Bytes(b) => Some(Value::Data(b.clone().into())),
    }
}

fn generated(s: &Snapshot) -> Value {
    let t = &s.stats;
    let int = |v: i64| Value::Int(i128::from(v));
    let mut extent = vec![("o", int(t.extent_order))];
    if let Some(r) = &t.extent_region {
        let mut region = vec![("min", ints(&r.min)), ("max", ints(&r.max))];
        if r.flat {
            region.push(("f", Value::Bool(true)));
        }
        extent.push(("r", dict(region)));
    }
    let mut stats = vec![
        ("count", int(t.count)),
        ("scount", int(t.selected_count)),
        ("min", ints(&t.min)),
        ("max", ints(&t.max)),
        ("smin", ints(&t.selected_min)),
        ("smax", ints(&t.selected_max)),
        ("extent", dict(extent)),
    ];
    if t.extent_min != t.min {
        stats.push(("emin", ints(&t.extent_min)));
    }
    if t.extent_max != t.max {
        stats.push(("emax", ints(&t.extent_max)));
    }
    if let Some(p) = &t.position_sum {
        stats.push(("psum", ints(p)));
    }
    if let Some(c) = t.extent_count {
        stats.push(("ecnt", int(c)));
    }
    if let Some(p) = &t.selected_position_sum {
        stats.push(("spsum", ints(p)));
    }
    let id = dict(vec![
        ("s", int(s.session)),
        ("c", int(s.chunk)),
        ("t", int(s.snapshot_type)),
    ]);
    let mut storage = vec![("id", id), ("st", dict(stats))];
    match &s.voxels {
        Voxels::Span { bytes, .. } => storage.push(("ds", Value::Data(bytes.clone()))),
        Voxels::Empty { .. } => storage.push(("ds", Value::Data(Vec::new().into()))),
        Voxels::Absent => {}
    }
    storage.extend(mask_value(&s.occupied).map(|m| ("lc", m)));
    storage.extend(mask_value(&s.deselected).map(|m| ("dlc", m)));
    dict(vec![("s", dict(storage))])
}

fn older_entry(s: &Snapshot) -> Result<Value> {
    let mut entry = generated(s);
    if let Some(x) = &s.extras {
        entry = restore(entry, &cbor::decode(x)?, None);
    }
    let back = object::v1_entry(&entry).map_err(|e| {
        bad(format!(
            "snapshot of chunk {} cannot be written in the original encoding ({e}): its statistics must cover its voxels",
            s.chunk
        ))
    })?;
    if span(&back).is_none() && span(s).is_some_and(|(_, d)| d.iter().any(|&b| b != 0)) {
        return Err(bad(format!(
            "snapshot of chunk {} holds voxels but its statistics count none, so the original encoding would drop them",
            s.chunk
        )));
    }
    Ok(entry)
}

fn stored(s: &str) -> usize {
    if s.is_ascii() {
        s.len()
    } else {
        2 * s.encode_utf16().count()
    }
}

fn payload(v: &Value) -> usize {
    match v {
        Value::String(s) => stored(s),
        Value::Data(d) => d.len(),
        Value::Array(items) => items.iter().map(payload).sum(),
        Value::Dict(pairs) => pairs.iter().map(|(k, v)| stored(k) + payload(v)).sum(),
        _ => 0,
    }
}

fn readable(root: &Value) -> Result<Vec<u8>> {
    let plist = plist::write(root)?;
    if payload(root) > plist.len().saturating_mul(64).saturating_add(64 << 20) {
        return Err(bad(
            "the property list's strings and data would expand past 64 times its size plus 64 MiB, which readers refuse",
        ));
    }
    Ok(plist)
}

pub fn history_plist(snapshots: &[Snapshot]) -> Result<Vec<u8>> {
    check(snapshots)?;
    let entries = snapshots.iter().map(older_entry).collect::<Result<_>>()?;
    readable(&Value::Array(entries))
}

pub fn contents_plist(metadata: &[u8], snapshots: &[Snapshot]) -> Result<Vec<u8>> {
    let root = check_metadata(metadata)?;
    check(snapshots)?;
    if root.get("v").and_then(Value::int_value).unwrap_or(0) < 4 {
        let legacy = root.get("chunks").and_then(Value::as_data).is_some()
            && root
                .get("voxels")
                .and_then(Value::as_array)
                .is_some_and(|a| a.iter().all(|v| v.as_data().is_some()));
        if !snapshots.is_empty() || !legacy {
            return Err(bad("legacy object"));
        }
        return Ok(metadata.to_vec());
    }
    if snapshots.is_empty()
        && matches!(root.get("snapshots"), Some(Value::Array(a)) if a.is_empty())
    {
        return Ok(metadata.to_vec());
    }
    let Value::Dict(mut pairs) = ordered(&root)? else {
        return Err(bad("object metadata is not a dictionary"));
    };
    let entries = Value::Array(snapshots.iter().map(older_entry).collect::<Result<_>>()?);
    pairs.retain(|(k, _)| &**k != "snapshots");
    pairs.push(("snapshots".into(), entries));
    sort(&mut pairs);
    readable(&Value::Dict(pairs))
}

fn encoded(plist: Vec<u8>, encoding: Encoding) -> Vec<u8> {
    match encoding {
        Encoding::Original => lzfse::encode(&plist, true),
        _ => plist,
    }
}

pub fn convert(bytes: &[u8], kind: Kind, encoding: Encoding) -> Result<Vec<u8>> {
    let compact_input = bytes.starts_with(MAGIC);
    match (kind, compact_input) {
        (Kind::Contents, true) => {
            let (metadata, contents) = object::compact_contents(bytes, &Budget::default())?;
            if encoding == Encoding::Compact {
                return Ok(bytes.to_vec());
            }
            Ok(encoded(
                contents_plist(&metadata, &contents.snapshots)?,
                encoding,
            ))
        }
        (Kind::History, true) => {
            let snapshots = object::read_history(bytes)?;
            if encoding == Encoding::Compact {
                return Ok(bytes.to_vec());
            }
            Ok(encoded(history_plist(&snapshots)?, encoding))
        }
        (Kind::Contents, false) => {
            let source = Arc::new(object::v1_plist(bytes)?);
            let contents = object::plist_contents(plist::parse_shared(&source)?)?;
            let rewritten;
            let metadata: &[u8] = if contents.version() < 4 || contents.snapshots.is_empty() {
                &source
            } else {
                rewritten = plist::write(&ordered(&contents.metadata)?)?;
                &rewritten
            };
            match encoding {
                Encoding::Compact => write_contents(metadata, &contents.snapshots),
                _ => Ok(encoded(
                    contents_plist(metadata, &contents.snapshots)?,
                    encoding,
                )),
            }
        }
        (Kind::History, false) => {
            let snapshots = object::read_history(bytes)?;
            match encoding {
                Encoding::Compact => write_history(&snapshots),
                _ => Ok(encoded(history_plist(&snapshots)?, encoding)),
            }
        }
    }
}

fn scene_version(manifest: &[u8], encoding: Encoding) -> Result<Vec<u8>> {
    let json: serde_json::Value = serde_json::from_slice(manifest)
        .map_err(|e| bad(format!("scene.json is not valid JSON: {e}")))?;
    if crate::scene::too_deep(&json) {
        return Err(bad("scene.json is nested too deeply"));
    }
    let v = json
        .get("v")
        .and_then(serde_json::Value::as_i64)
        .filter(|v| (0..=6).contains(v))
        .ok_or_else(|| bad("scene version is not 0 to 6"))?;
    if encoding == Encoding::Compact && v < 3 {
        return Err(bad(format!(
            "a version {v} scene does not convert to the compact encoding"
        )));
    }
    let target = match (encoding, v) {
        (Encoding::Compact, _) => 6,
        (_, 6) => 5,
        _ => v,
    };
    if target == v {
        return Ok(manifest.to_vec());
    }
    let (mut depth, mut at, mut quoted) = (0, 0, false);
    while at < manifest.len() {
        let byte = manifest[at];
        if quoted {
            if byte == b'\\' {
                at += 1;
            } else if byte == b'"' {
                quoted = false;
            }
        } else if byte == b'"' {
            if depth == 1 && manifest[at..].starts_with(b"\"v\"") {
                let space = |i: &mut usize| {
                    while manifest.get(*i).is_some_and(|b| b" \t\r\n".contains(b)) {
                        *i += 1;
                    }
                };
                let mut i = at + 3;
                space(&mut i);
                if manifest.get(i) == Some(&b':') {
                    i += 1;
                    space(&mut i);
                    let digits = manifest[i..]
                        .iter()
                        .take_while(|b| b.is_ascii_digit())
                        .count();
                    if digits > 0 {
                        let mut out = manifest[..i].to_vec();
                        out.extend_from_slice(target.to_string().as_bytes());
                        out.extend_from_slice(&manifest[i + digits..]);
                        return Ok(out);
                    }
                }
            }
            quoted = true;
        } else if byte == b'{' || byte == b'[' {
            depth += 1;
        } else if byte == b'}' || byte == b']' {
            depth -= 1;
        }
        at += 1;
    }
    Err(bad("scene.json has no version digits"))
}

fn object_kind(name: &str) -> Option<&'static str> {
    let digits = |rest: &str| {
        rest.trim_start_matches(|c: char| c.is_ascii_digit())
            .to_owned()
    };
    if let Some(rest) = name.strip_prefix("contents") {
        return match digits(rest).as_str() {
            ".vmaxb" | ".selection.vmaxb" => Some("contents"),
            ".scndata" => Some("scndata"),
            _ => None,
        };
    }
    let rest = name.strip_prefix("history")?;
    (digits(rest) == ".vmaxhvsb").then_some("history")
}

fn scene_file(data: &[u8], kind: &str, encoding: Encoding) -> Result<Option<Vec<u8>>> {
    if data.is_empty() || (encoding == Encoding::Original && !data.starts_with(MAGIC)) {
        return Ok(None);
    }
    if kind == "scndata" && !data.starts_with(MAGIC) {
        match crate::scene::scndata_plist(data, &Budget::default()) {
            None => return Ok(None),
            Some(plist) => drop(plist?),
        }
    }
    let kind = if kind == "history" {
        Kind::History
    } else {
        Kind::Contents
    };
    convert(data, kind, encoding).map(Some)
}

fn not_regular(name: &std::ffi::OsStr) -> std::io::Error {
    bad(format!("{} is not a regular file", name.to_string_lossy()))
}

fn copy_tree(from: &Path, to: &Path) -> Result<()> {
    fs::create_dir(to)?;
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        let (source, target) = (entry.path(), to.join(entry.file_name()));
        if entry.file_type()?.is_dir() {
            copy_tree(&source, &target)?;
        } else if fs::metadata(&source).is_ok_and(|m| m.is_file()) {
            fs::copy(&source, &target)?;
        } else {
            return Err(not_regular(&entry.file_name()));
        }
    }
    Ok(())
}

fn staging_dir(target: &Path) -> Result<std::path::PathBuf> {
    let parent = match target.parent() {
        Some(p) if !p.as_os_str().is_empty() => p,
        _ => Path::new("."),
    };
    let name = target
        .file_name()
        .ok_or_else(|| bad("target has no name"))?
        .to_string_lossy();
    for attempt in 0u32.. {
        let dir = parent.join(format!(".{name}.{}.{attempt}", std::process::id()));
        match fs::create_dir(&dir) {
            Ok(()) => return Ok(dir),
            Err(e) if e.kind() == ErrorKind::AlreadyExists => continue,
            Err(e) => return Err(e),
        }
    }
    Err(bad("no staging directory"))
}

fn convert_staged(
    source: &Path,
    staged: &Path,
    target: &Path,
    manifest: &[u8],
    encoding: Encoding,
) -> Result<()> {
    copy_tree(source, staged)?;
    let mut names: Vec<_> = fs::read_dir(staged)?
        .map(|e| e.map(|e| e.file_name()))
        .collect::<Result<_>>()?;
    names.sort();
    for name in names {
        let Some(kind) = name.to_str().and_then(object_kind) else {
            continue;
        };
        let path = staged.join(&name);
        if !fs::symlink_metadata(&path)?.is_file() {
            return Err(not_regular(&name));
        }
        let converted = scene_file(&fs::read(&path)?, kind, encoding)
            .map_err(|e| bad(format!("{}: {e}", name.to_string_lossy())))?;
        if let Some(bytes) = converted {
            fs::write(&path, bytes)?;
        }
    }
    let scene = staged.join("scene.json");
    fs::remove_file(&scene)?;
    fs::write(&scene, manifest)?;
    if fs::symlink_metadata(target).is_ok() {
        return Err(bad(format!("{} already exists", target.display())));
    }
    fs::rename(staged, target)
}

pub fn convert_scene(source: &Path, target: &Path, encoding: Encoding) -> Result<()> {
    if encoding == Encoding::Plist {
        return Err(bad("a scene converts to the compact or original encoding"));
    }
    if !source.is_dir() {
        return Err(bad(format!(
            "{} is not a scene directory",
            source.display()
        )));
    }
    if fs::symlink_metadata(target).is_ok() {
        return Err(bad(format!("{} already exists", target.display())));
    }
    let scene = source.join("scene.json");
    if !fs::metadata(&scene).is_ok_and(|m| m.is_file()) {
        return Err(not_regular("scene.json".as_ref()));
    }
    let manifest = scene_version(&fs::read(scene)?, encoding)?;
    let staging = staging_dir(target)?;
    let name = target
        .file_name()
        .ok_or_else(|| bad("target has no name"))?;
    let result = convert_staged(source, &staging.join(name), target, &manifest, encoding);
    let _ = fs::remove_dir_all(&staging);
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::object::Region;

    fn snapshot(first: u16, voxels: Vec<u8>) -> Snapshot {
        let w = i64::from(first);
        Snapshot {
            session: 1,
            chunk: 2,
            snapshot_type: 4,
            voxels: Voxels::Span {
                first,
                bytes: voxels.into(),
            },
            stats: Stats {
                count: 1,
                selected_count: 0,
                extent_order: 5,
                min: object::split(w),
                max: object::split(w),
                selected_min: [0; 4],
                selected_max: [0; 4],
                extent_min: [1, 2, 3, 4],
                extent_max: object::split(w),
                extent_region: Some(Region {
                    min: [0; 3],
                    max: [31; 3],
                    flat: true,
                }),
                position_sum: Some([-1, 0, 1]),
                extent_count: None,
                selected_position_sum: None,
            },
            occupied: Mask::Bytes(vec![1; 256]),
            deselected: Mask::Empty,
            extras: None,
        }
    }

    #[test]
    fn written_snapshots_read_back() {
        let s = snapshot(9, vec![0, 3]);
        let history = write_history(std::slice::from_ref(&s)).unwrap();
        assert_eq!(object::read_history(&history).unwrap(), vec![s.clone()]);
        let metadata = plist::write(&dict(vec![
            ("v", Value::Int(4)),
            ("snapshots", Value::Array(Vec::new())),
        ]))
        .unwrap();
        let many = vec![s; 9];
        let contents = write_contents(&metadata, &many).unwrap();
        assert_eq!(object::read_contents(&contents).unwrap().snapshots, many);
        let plist = contents_plist(&metadata, &many).unwrap();
        assert_eq!(
            convert(&plist, Kind::Contents, Encoding::Compact).unwrap(),
            contents
        );
        assert_eq!(write_history(&[]).unwrap(), b"VXC\x1a\xc0\x95\x75\xf0\x91");
    }

    #[test]
    fn distinct_snapshots_with_one_crc_are_all_kept() {
        let mut pattern = [0u8; 5];
        for d in 0..=32 {
            let bit = d == 0 || (0x1edc_6f41u32 >> (32 - d)) & 1 != 0;
            pattern[d / 8] |= u8::from(bit) << (d % 8);
        }
        let snapshots: Vec<Snapshot> = (0..32_000usize)
            .map(|i| {
                let mut data = vec![0u8; 128];
                for k in (0..15).filter(|k| i >> k & 1 != 0) {
                    for (j, p) in pattern.iter().enumerate() {
                        data[5 * k + 6 + j] ^= p;
                    }
                }
                let mut s = snapshot(0, data);
                s.chunk = (i % 4096) as i64;
                s
            })
            .collect();
        let crc = |s: &Snapshot| crc32c(span(s).map(|(_, d)| d).unwrap_or_default(), 0);
        assert!(snapshots.iter().all(|s| crc(s) == crc(&snapshots[0])));
        let written = write_history(&snapshots).unwrap();
        let read = object::read_history(&written).unwrap();
        assert_eq!(read.len(), snapshots.len());
        for (a, b) in read.iter().zip(&snapshots) {
            assert_eq!(span(a), span(b));
        }
    }

    #[test]
    fn original_keeps_voxels_or_refuses() {
        let lost = |s: &Snapshot| {
            let one = std::slice::from_ref(s);
            assert!(write_history(one).is_ok());
            history_plist(one).is_err()
        };
        let mut s = snapshot(3, vec![1, 5]);
        s.stats.count = 0;
        assert!(lost(&s));
        s.voxels = Voxels::Span {
            first: 3,
            bytes: vec![0, 0].into(),
        };
        assert!(!lost(&s));
        let mut s = snapshot(3, vec![0, 5]);
        s.stats.count = 7;
        assert!(!lost(&s));
        let back = object::read_history(&history_plist(&[s.clone()]).unwrap()).unwrap();
        assert_eq!(span(&back[0]), span(&s));
        s.snapshot_type = 5;
        s.stats.selected_count = 0;
        assert!(lost(&s));
    }

    #[test]
    fn plists_stay_within_what_readers_expand() {
        let full: Vec<Snapshot> = (0..4096)
            .map(|chunk| {
                let mut s = snapshot(0, vec![1; 2 * VOXELS_PER_CHUNK]);
                s.chunk = chunk;
                s.stats.max = object::split(VOXELS_PER_CHUNK as i64 - 1);
                s.stats.extent_max = s.stats.max;
                s
            })
            .collect();
        assert!(write_history(&full).is_ok());
        let error = history_plist(&full).unwrap_err().to_string();
        assert!(error.contains("64 MiB"), "{error}");
        assert!(history_plist(&full[..64]).is_ok());
    }

    #[test]
    fn writers_refuse_what_readers_refuse() {
        let good = snapshot(0, vec![0, 3]);
        let mut cases = Vec::new();
        for (session, chunk, kind) in [(1 << 31, 0, 0), (0, 4096, 0), (0, 0, 256), (0, -1, 0)] {
            let mut s = good.clone();
            (s.session, s.chunk, s.snapshot_type) = (session, chunk, kind);
            cases.push(s);
        }
        for (first, bytes) in [(0, vec![1]), (32767, vec![1, 1, 1, 1]), (32768, vec![1, 1])] {
            let mut s = good.clone();
            s.voxels = Voxels::Span {
                first,
                bytes: bytes.into(),
            };
            cases.push(s);
        }
        let mut s = good.clone();
        s.occupied = Mask::Bytes(vec![1; 8]);
        cases.push(s);
        let mut s = good.clone();
        s.extras = Some(vec![0x01].into());
        cases.push(s);
        for s in cases {
            let one = std::slice::from_ref(&s);
            assert!(write_history(one).is_err(), "{s:?}");
            assert!(history_plist(one).is_err(), "{s:?}");
        }
        let (mut a, mut b) = (good.clone(), good.clone());
        a.extras = Some(vec![0xa0, 0x01, 0xa1].into());
        b.extras = Some(vec![0xa0].into());
        assert!(write_history(&[a.clone(), b.clone()]).is_err());
        assert!(history_plist(&[a, b]).is_err());
        assert!(write_contents(b"<plist/>", &[]).is_err());
    }
}
