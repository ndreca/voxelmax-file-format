//! Scene packages (SPEC §1, docs/): a `.vmax` directory, a `Name.vmax.zip`, or a
//! single-file ZIP `.vmax`, with scene.json, palettes and animations.vmaxa.
//! scene.json must be an object with an integer `v` and an `objects` array,
//! and every object and group an object with a string `id`. Other values
//! missing from scene.json or the animation file, or of the wrong type, read
//! as `None` (interop/vectors/README.md, "Scene summary").
use crate::cbor::MAX_DEPTH;
use crate::hash::{crc32, sha256_hex};
use crate::object::{self, Contents};
use crate::plist::{self, Value};
use crate::summary::{g17, geometry};
use crate::{bad, codec, lzfse};
use miniz_oxide::inflate::TINFLStatus;
use serde_json::{Number, Value as Json};
use std::cell::{Cell, RefCell};
use std::collections::{HashMap, HashSet};
use std::ffi::{OsStr, OsString};
use std::fmt::Write;
use std::fs;
use std::io::Result;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::sync::Arc;

#[derive(Debug, Clone, PartialEq)]
pub enum Rotation {
    /// `t_r`: axis x, y, z and angle in radians.
    AxisAngle(Option<[f64; 4]>),
    /// Obsolete `t_a`, used when `t_r` is absent: Euler angles in radians.
    Euler(Option<[f64; 3]>),
}

#[derive(Debug, Clone, PartialEq)]
pub struct Transform {
    pub translation: Option<[f64; 3]>,
    pub rotation: Rotation,
    pub scale: Option<[f64; 3]>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Group {
    pub id: String,
    pub name: Option<String>,
    pub parent: Option<String>,
    pub group_type: Option<String>,
    pub hidden: bool,
}

#[derive(Debug, Clone, PartialEq)]
pub enum ObjectContents {
    Voxels(Box<Contents>),
    /// An imported mesh archive (`.scndata`), opaque.
    Mesh,
    Missing,
    Error(String),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PaletteSource {
    Settings,
    SettingsPng,
    Png,
    Picture,
    Default,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Material {
    pub mi: Option<String>,
    pub sic: Option<f64>,
    pub mc: Option<f64>,
    pub rc: Option<f64>,
    pub shadows: bool,
    /// Transmission, index of refraction and anisotropy.
    pub medium: Option<[f64; 3]>,
    pub name: Option<String>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Palette {
    pub source: PaletteSource,
    pub colors: Vec<[u8; 4]>,
    pub materials: Vec<Material>,
    pub settings: Option<Value>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Object {
    pub id: String,
    pub name: Option<String>,
    pub parent: Option<String>,
    pub data: Option<String>,
    pub pal: Option<String>,
    pub hist: Option<String>,
    pub hidden: bool,
    pub transform: Transform,
    /// Shared by every object that names the same file.
    pub contents: Arc<ObjectContents>,
    /// Shared by every object that names the same palette.
    pub palette: Arc<Palette>,
}

#[derive(Debug, Clone, PartialEq)]
pub enum KeyValue {
    Vector3([Option<f64>; 3]),
    Quaternion([Option<f64>; 4]),
    Scalar(Option<f64>),
    Boolean(bool),
    /// Any other kind, or a known kind without a usable value.
    Other(Option<String>),
}

#[derive(Debug, Clone, PartialEq)]
pub struct Keyframe {
    pub time: Option<f64>,
    pub interpolation: Option<String>,
    pub value: KeyValue,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Track {
    pub id: Option<String>,
    pub target_id: Option<String>,
    pub channel: Option<String>,
    pub keyframes: Vec<Keyframe>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Marker {
    pub time: Option<f64>,
    pub name: Option<String>,
    pub color: Option<Number>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Clip {
    pub id: Option<String>,
    pub name: Option<String>,
    pub duration: Option<f64>,
    pub frame_rate: Option<f64>,
    pub loop_mode: Option<String>,
    pub tracks: Vec<Track>,
    pub markers: Vec<Marker>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Play {
    pub element_id: Option<String>,
    pub clip_id: Option<String>,
    pub start_time: f64,
    pub playback_speed: f64,
    pub repeat_count: Option<Number>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Animation {
    pub format_version: Option<Number>,
    pub clips: Vec<Clip>,
    pub scene_composition: Vec<Play>,
    pub json: Json,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Scene {
    pub version: i64,
    pub groups: Vec<Group>,
    pub objects: Vec<Object>,
    /// `None` without animations.vmaxa; an error when it is not UTF-8 JSON
    /// with an object at its root.
    pub animation: Option<std::result::Result<Animation, String>>,
    pub json: Json,
}

struct ZipEntry {
    method: u16,
    flags: u16,
    crc: u32,
    compressed: u64,
    size: u64,
    offset: u64,
    name: Vec<u8>,
}

enum Source {
    Directory(PathBuf, HashSet<OsString>),
    Zip {
        bytes: Vec<u8>,
        entries: HashMap<String, ZipEntry>,
    },
}

/// The files of a scene package, each read when the scene uses it and at
/// most 1 GiB in total.
struct Package {
    source: Source,
    files: RefCell<HashMap<String, Rc<[u8]>>>,
    used: Cell<u64>,
    limit: u64,
}

fn u16_at(b: &[u8], at: usize) -> Option<u16> {
    b.get(at..at + 2).map(|s| u16::from_le_bytes([s[0], s[1]]))
}

fn u32_at(b: &[u8], at: usize) -> Option<u32> {
    b.get(at..at + 4)
        .map(|s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

fn u64_at(b: &[u8], at: usize) -> Option<u64> {
    b.get(at..at + 8)
        .and_then(|s| s.try_into().ok())
        .map(u64::from_le_bytes)
}

fn index(v: u64) -> Option<usize> {
    usize::try_from(v).ok()
}

/// Code page 437 from 0x80 to 0xFF, the ZIP name encoding without flag bit 11.
const CP437: [char; 128] = [
    'Ç', 'ü', 'é', 'â', 'ä', 'à', 'å', 'ç', 'ê', 'ë', 'è', 'ï', 'î', 'ì', 'Ä', 'Å', 'É', 'æ', 'Æ',
    'ô', 'ö', 'ò', 'û', 'ù', 'ÿ', 'Ö', 'Ü', '¢', '£', '¥', '₧', 'ƒ', 'á', 'í', 'ó', 'ú', 'ñ', 'Ñ',
    'ª', 'º', '¿', '⌐', '¬', '½', '¼', '¡', '«', '»', '░', '▒', '▓', '│', '┤', '╡', '╢', '╖', '╕',
    '╣', '║', '╗', '╝', '╜', '╛', '┐', '└', '┴', '┬', '├', '─', '┼', '╞', '╟', '╚', '╔', '╩', '╦',
    '╠', '═', '╬', '╧', '╨', '╤', '╥', '╙', '╘', '╒', '╓', '╫', '╪', '┘', '┌', '█', '▄', '▌', '▐',
    '▀', 'α', 'ß', 'Γ', 'π', 'Σ', 'σ', 'µ', 'τ', 'Φ', 'Θ', 'Ω', 'δ', '∞', 'φ', 'ε', '∩', '≡', '±',
    '≥', '≤', '⌠', '⌡', '÷', '≈', '°', '∙', '·', '√', 'ⁿ', '²', '■', '\u{a0}',
];

/// A ZIP entry name: UTF-8 when general-purpose flag bit 11 is set, otherwise
/// code page 437.
fn zip_name(name: &[u8], flags: u16) -> Option<String> {
    if flags & 0x800 != 0 {
        return String::from_utf8(name.to_vec()).ok();
    }
    Some(
        name.iter()
            .map(|&b| match b {
                0..=0x7f => char::from(b),
                _ => CP437[usize::from(b - 0x80)],
            })
            .collect(),
    )
}

/// The central directory, ZIP64 included; the last entry of a name wins.
fn zip_entries(bytes: &[u8]) -> Option<HashMap<String, ZipEntry>> {
    let search_from = bytes.len().saturating_sub(22 + 0xffff);
    let eocd = (search_from..bytes.len().saturating_sub(21))
        .rev()
        .find(|&i| bytes[i..].starts_with(b"PK\x05\x06"))?;
    let mut count = u64::from(u16_at(bytes, eocd + 10)?);
    let mut size = u64::from(u32_at(bytes, eocd + 12)?);
    let mut at = u64::from(u32_at(bytes, eocd + 16)?);
    let mut end = eocd;
    if eocd >= 20 && bytes[eocd - 20..].starts_with(b"PK\x06\x07") {
        end = index(u64_at(bytes, eocd - 12)?)?;
        if !bytes.get(end..)?.starts_with(b"PK\x06\x06") {
            return None;
        }
        count = u64_at(bytes, end + 32)?;
        size = u64_at(bytes, end + 40)?;
        at = u64_at(bytes, end + 48)?;
    }
    if index(at.checked_add(size)?)? != end {
        return None;
    }
    let mut at = index(at)?;
    let mut entries = HashMap::new();
    for _ in 0..count {
        let h = bytes.get(at..at.checked_add(46)?)?;
        if !h.starts_with(b"PK\x01\x02") {
            return None;
        }
        let field = |o: usize| u16_at(h, o).map_or(0, usize::from);
        let word = |o: usize| u32_at(h, o).map_or(0, u64::from);
        let name = bytes.get(at + 46..at + 46 + field(28))?.to_vec();
        let mut extra = bytes.get(at + 46 + name.len()..at + 46 + name.len() + field(30))?;
        let mut sizes = [word(24), word(20), word(42)];
        while let (Some(id), Some(len)) = (u16_at(extra, 0), u16_at(extra, 2)) {
            let body = extra.get(4..4 + usize::from(len))?;
            if id == 1 {
                let mut values = body
                    .as_chunks::<8>()
                    .0
                    .iter()
                    .map(|v| u64::from_le_bytes(*v));
                for s in sizes.iter_mut().filter(|s| **s == u64::from(u32::MAX)) {
                    *s = values.next()?;
                }
            }
            extra = &extra[4 + usize::from(len)..];
        }
        let entry = ZipEntry {
            flags: field(8) as u16,
            method: field(10) as u16,
            crc: word(16) as u32,
            size: sizes[0],
            compressed: sizes[1],
            offset: sizes[2],
            name,
        };
        at += 46 + entry.name.len() + field(30) + field(32);
        entries.insert(zip_name(&entry.name, entry.flags)?, entry);
    }
    (at == end).then_some(entries)
}

fn zip_read(bytes: &[u8], e: &ZipEntry) -> Result<Vec<u8>> {
    let invalid = || bad("invalid ZIP entry");
    if e.flags & 1 != 0 {
        return Err(bad("encrypted ZIP entry"));
    }
    let offset = index(e.offset).ok_or_else(invalid)?;
    let local = bytes
        .get(offset..offset.saturating_add(30))
        .filter(|h| h.starts_with(b"PK\x03\x04"))
        .ok_or_else(invalid)?;
    let name_len = usize::from(u16_at(local, 26).unwrap_or(0));
    let start = offset + 30 + name_len + usize::from(u16_at(local, 28).unwrap_or(0));
    if bytes.get(offset + 30..offset + 30 + name_len) != Some(&e.name[..]) {
        return Err(invalid());
    }
    let size = index(e.size)
        .filter(|&n| n <= codec::LIMIT)
        .ok_or_else(invalid)?;
    let data = index(e.compressed)
        .and_then(|n| bytes.get(start..start.checked_add(n)?))
        .ok_or_else(invalid)?;
    let out = match e.method {
        0 if data.len() == size => data.to_vec(),
        8 => {
            miniz_oxide::inflate::decompress_to_vec_with_limit(data, size).map_err(|_| invalid())?
        }
        _ => return Err(bad("unsupported ZIP compression method")),
    };
    if out.len() != size || crc32(&out) != e.crc {
        return Err(invalid());
    }
    Ok(out)
}

impl Package {
    fn new(source: Source, limit: usize) -> Package {
        Package {
            source,
            files: RefCell::default(),
            used: Cell::new(0),
            limit: limit as u64,
        }
    }

    fn open(path: &Path, limit: usize) -> Result<Package> {
        if path.is_dir() {
            let names = fs::read_dir(path)?
                .map(|e| e.map(|e| e.file_name()))
                .collect::<Result<_>>()?;
            Ok(Package::new(
                Source::Directory(path.to_path_buf(), names),
                limit,
            ))
        } else if path.is_file() {
            Package::zip(fs::read(path)?, limit)
        } else {
            Err(bad("not a scene directory or ZIP archive"))
        }
    }

    /// The entries at the root when it holds scene.json, otherwise those under
    /// the first top-level `*.vmax/` folder.
    fn zip(bytes: Vec<u8>, limit: usize) -> Result<Package> {
        if !bytes.starts_with(b"PK\x03\x04") {
            return Err(bad("not a scene directory or ZIP archive"));
        }
        let entries = zip_entries(&bytes).ok_or_else(|| bad("invalid ZIP archive"))?;
        let files = || entries.keys().filter(|n| !n.ends_with('/'));
        let prefix = if files().any(|n| n == "scene.json") {
            String::new()
        } else {
            files()
                .filter_map(|n| n.split_once('/').map(|(root, _)| root))
                .filter(|root| root.ends_with(".vmax"))
                .min()
                .map_or(String::new(), |root| format!("{root}/"))
        };
        let entries = entries
            .into_iter()
            .filter(|(n, _)| {
                !n.ends_with('/') && n.starts_with(&prefix) && !n.starts_with("__MACOSX/")
            })
            .map(|(n, e)| (n[prefix.len()..].to_owned(), e))
            .collect();
        Ok(Package::new(Source::Zip { bytes, entries }, limit))
    }

    /// `None` when the package has no such file.
    fn read(&self, name: &str) -> Result<Option<Rc<[u8]>>> {
        if let Some(data) = self.files.borrow().get(name) {
            return Ok(Some(data.clone()));
        }
        let size = match &self.source {
            Source::Directory(_, names) if !names.contains(OsStr::new(name)) => return Ok(None),
            Source::Directory(dir, _) => match fs::metadata(dir.join(name)) {
                Ok(m) if m.is_file() => m.len(),
                _ => return Ok(None),
            },
            Source::Zip { entries, .. } => match entries.get(name) {
                Some(e) => e.size,
                None => return Ok(None),
            },
        };
        if size > self.limit.saturating_sub(self.used.get()) {
            return Err(object::over("scene files read", self.limit));
        }
        let data: Rc<[u8]> = match &self.source {
            Source::Directory(dir, _) => fs::read(dir.join(name))?,
            Source::Zip { bytes, entries } => zip_read(bytes, &entries[name])?,
        }
        .into();
        self.used
            .set(self.used.get().saturating_add(data.len() as u64));
        self.files
            .borrow_mut()
            .insert(name.to_owned(), data.clone());
        Ok(Some(data))
    }
}

/// Whether a value lies deeper than [`MAX_DEPTH`]; object keys are one level
/// below their object.
pub(crate) fn too_deep(json: &Json) -> bool {
    let mut stack = vec![(json, 0)];
    while let Some((value, depth)) = stack.pop() {
        match value {
            _ if depth > MAX_DEPTH => return true,
            Json::Object(map) if !map.is_empty() && depth >= MAX_DEPTH => return true,
            Json::Object(map) => stack.extend(map.values().map(|v| (v, depth + 1))),
            Json::Array(items) => stack.extend(items.iter().map(|v| (v, depth + 1))),
            _ => {}
        }
    }
    false
}

/// A file name the scene may reference: no folders, not empty, `.` or `..`.
fn plain(name: Option<&String>) -> Option<&str> {
    name.map(String::as_str)
        .filter(|n| !["", ".", ".."].contains(n) && !n.contains(['/', '\\']))
}

fn png_strip(png: &[u8]) -> Option<Vec<[u8; 4]>> {
    if !png.starts_with(b"\x89PNG\r\n\x1a\n") {
        return None;
    }
    let mut at = 8;
    let mut header: Option<&[u8]> = None;
    let mut idat = Vec::new();
    while at + 8 <= png.len() {
        let len = u32::from_be_bytes(png[at..at + 4].try_into().ok()?) as usize;
        let body = png.get(at + 8..(at + 12).checked_add(len)?)?;
        let body = &body[..len];
        match &png[at + 4..at + 8] {
            b"IHDR" if len == 13 => header = Some(body),
            b"IDAT" => idat.extend_from_slice(body),
            b"IEND" => break,
            _ => {}
        }
        at += 12 + len;
    }
    let h = header?;
    let width = u32::from_be_bytes(h[0..4].try_into().ok()?) as usize;
    let height = u32::from_be_bytes(h[4..8].try_into().ok()?);
    let channels = match h[9] {
        6 => 4,
        2 => 3,
        _ => return None,
    };
    if height != 1 || !(1..=256).contains(&width) || h[8] != 8 || h[10..13] != [0, 0, 0] {
        return None;
    }
    let need = 1 + width * channels;
    let mut row = match miniz_oxide::inflate::decompress_to_vec_zlib_with_limit(&idat, need + 1) {
        Ok(out) => out,
        Err(e)
            if matches!(
                e.status,
                TINFLStatus::HasMoreOutput | TINFLStatus::FailedCannotMakeProgress
            ) =>
        {
            e.output
        }
        Err(_) => return None,
    };
    if row.len() < need {
        return None;
    }
    row.truncate(need);
    let filter = row.remove(0);
    if filter > 4 {
        return None;
    }
    for i in channels..row.len() {
        let left = row[i - channels];
        row[i] = match filter {
            0 | 2 => row[i],
            1 | 4 => row[i].wrapping_add(left),
            _ => row[i].wrapping_add(left / 2),
        };
    }
    Some(
        row.chunks_exact(channels)
            .map(|p| [p[0], p[1], p[2], if channels == 4 { p[3] } else { 255 }])
            .collect(),
    )
}

fn settings_counts(v: &Value) -> bool {
    const MIX: [&str; 23] = [
        "n", "r", "v", "w", "p", "ng", "rg", "vg", "wg", "pg", "nd", "rd", "vd", "wd", "pd", "ndg",
        "rdg", "vdg", "wdg", "pdg", "u", "dg", "dr",
    ];
    v.as_dict().is_some()
        && v.get("indices").and_then(Value::as_array).is_some()
        && matches!(v.get("current"), Some(Value::Int(_)))
        && v.get("name").and_then(Value::as_str).is_some()
        && matches!(v.get("type"), Some(Value::Int(_)))
        && plist_number(v.get("transparency")).is_some()
        && v.get("cmt")
            .is_none_or(|c| c.as_str().is_some_and(|c| MIX.contains(&c)))
}

fn plist_number(v: Option<&Value>) -> Option<f64> {
    match v? {
        Value::Int(i) => Some(*i as f64),
        Value::Real32(f) => Some(f64::from(*f)),
        Value::Real64(d) => Some(*d),
        _ => None,
    }
}

fn material(m: &Value) -> Material {
    let md = |k: &str| plist_number(m.get("md").and_then(|d| d.get(k)));
    let medium = match (md("t"), md("i"), md("a")) {
        (Some(t), Some(i), Some(a)) => Some([t, i, a]),
        _ => None,
    };
    Material {
        mi: m.get("mi").and_then(Value::as_str).map(str::to_owned),
        sic: plist_number(m.get("sic")),
        mc: plist_number(m.get("mc")),
        rc: plist_number(m.get("rc")),
        shadows: !matches!(m.get("sh"), Some(Value::Bool(false))),
        medium,
        name: m.get("nm").and_then(Value::as_str).map(str::to_owned),
    }
}

fn palette(package: &Package, pal: Option<&str>) -> Result<Palette> {
    let settings_name = pal.map(|p| {
        p.strip_suffix(".png")
            .map_or(p.to_owned(), |base| format!("{base}.settings.vmaxpsb"))
    });
    let settings = match settings_name {
        Some(name) => package.read(&name)?,
        None => None,
    };
    let settings = settings
        .and_then(|b| plist::parse(&b).ok())
        .filter(settings_counts);
    let png = match pal {
        Some(p) => package.read(p)?,
        None => None,
    };
    let strip = png.as_deref().and_then(png_strip);
    let Some(settings) = settings else {
        let (source, colors) = match (strip, png) {
            (Some(c), _) => (PaletteSource::Png, c),
            (None, Some(_)) => (PaletteSource::Picture, Vec::new()),
            (None, None) => (PaletteSource::Default, Vec::new()),
        };
        return Ok(Palette {
            source,
            colors: colors.into_iter().take(255).collect(),
            materials: Vec::new(),
            settings: None,
        });
    };
    let (source, colors) = match settings.get("colors").and_then(Value::as_data) {
        Some(c) if !c.starts_with(plist::MAGIC) && c.len() % 4 == 0 => {
            (PaletteSource::Settings, c.as_chunks::<4>().0.to_vec())
        }
        _ => match strip {
            Some(c) => (PaletteSource::SettingsPng, c),
            None => (PaletteSource::Settings, Vec::new()),
        },
    };
    let materials = settings
        .get("materials")
        .and_then(Value::as_array)
        .unwrap_or(&[])
        .iter()
        .filter(|m| m.as_dict().is_some())
        .map(material)
        .collect();
    Ok(Palette {
        source,
        colors: colors.into_iter().take(255).collect(),
        materials,
        settings: Some(settings),
    })
}

/// The inflated property list of an LZFSE `.scndata` file, or `None` for a
/// mesh. It inflates once, for both the mesh check and the read.
pub(crate) fn scndata_plist(bytes: &[u8], budget: &object::Budget) -> Option<Result<Vec<u8>>> {
    if !bytes.starts_with(b"bvx") {
        return None;
    }
    let (plist, _) = budget
        .within(codec::LIMIT, |cap| lzfse::decode(bytes, cap))
        .ok()?;
    if let Err(e) = budget.take(plist.len()) {
        return Some(Err(e));
    }
    if plist.windows(15).any(|w| w == b"NSKeyedArchiver") {
        return None;
    }
    if !plist.starts_with(plist::MAGIC) {
        return Some(Err(bad(
            "expected an LZFSE-compressed binary property list",
        )));
    }
    Some(Ok(plist))
}

fn contents(
    package: &Package,
    data: Option<&str>,
    budget: &object::Budget,
) -> Result<ObjectContents> {
    let Some(name) = data else {
        return Ok(ObjectContents::Error(
            "the data file name names no file in the package".into(),
        ));
    };
    let Some(bytes) = package.read(name)? else {
        return Ok(ObjectContents::Missing);
    };
    let compact = bytes.starts_with(b"VXC\x1a") && bytes.get(4).is_some_and(|t| t & 0xc0 == 0x80);
    let read = if name.ends_with(".scndata") && !compact {
        match scndata_plist(&bytes, budget) {
            Some(plist) => {
                plist.and_then(|p| object::plist_contents(plist::parse_shared(&Arc::new(p))?))
            }
            None => return Ok(ObjectContents::Mesh),
        }
    } else {
        object::read_contents_in(&bytes, budget)
    };
    Ok(match read {
        Ok(c) => ObjectContents::Voxels(Box::new(c)),
        Err(e) => ObjectContents::Error(e.to_string()),
    })
}

fn string(v: Option<&Json>) -> Option<String> {
    v.and_then(Json::as_str).map(str::to_owned)
}

fn num(v: Option<&Json>) -> Option<f64> {
    v.and_then(Json::as_f64)
}

/// A number equal to an integer, kept as written.
fn int(v: Option<&Json>) -> Option<Number> {
    match v? {
        Json::Number(n) if n.as_f64().is_some_and(|d| d.fract() == 0.0) => Some(n.clone()),
        _ => None,
    }
}

fn vector<const N: usize>(v: Option<&Json>) -> Option<[f64; N]> {
    let items = v?.as_array().filter(|a| a.len() == N)?;
    let mut out = [0.0; N];
    for (o, x) in out.iter_mut().zip(items) {
        *o = x.as_f64()?;
    }
    Some(out)
}

fn array<'a>(v: &'a Json, key: &str) -> &'a [Json] {
    v.get(key)
        .and_then(Json::as_array)
        .map_or(&[], Vec::as_slice)
}

fn key_value(v: Option<&Json>) -> KeyValue {
    let kind = string(v.and_then(|v| v.get("kind")));
    let body = kind.as_deref().and_then(|k| v?.get(k));
    let part = |axis: &str| num(body.and_then(|b| b.get(axis)));
    match (kind.as_deref(), body) {
        (Some("vector3"), Some(b)) if b.is_object() => {
            KeyValue::Vector3([part("x"), part("y"), part("z")])
        }
        (Some("quaternion"), Some(b)) if b.is_object() => {
            KeyValue::Quaternion([part("x"), part("y"), part("z"), part("w")])
        }
        (Some("scalar"), b) => KeyValue::Scalar(num(b)),
        (Some("boolean"), Some(Json::Bool(b))) => KeyValue::Boolean(*b),
        _ => KeyValue::Other(kind),
    }
}

fn animation(json: Json) -> Animation {
    let clips = array(&json, "clips")
        .iter()
        .map(|c| Clip {
            id: string(c.get("id")),
            name: string(c.get("name")),
            duration: num(c.get("duration")),
            frame_rate: num(c.get("frameRate")),
            loop_mode: string(c.get("loopMode")),
            tracks: array(c, "tracks")
                .iter()
                .map(|t| Track {
                    id: string(t.get("id")),
                    target_id: string(t.get("targetID")),
                    channel: string(t.get("channel")),
                    keyframes: array(t, "keyframes")
                        .iter()
                        .map(|k| Keyframe {
                            time: num(k.get("time")),
                            interpolation: string(k.get("interpolation")),
                            value: key_value(k.get("value").filter(|v| v.is_object())),
                        })
                        .collect(),
                })
                .collect(),
            markers: array(c, "markers")
                .iter()
                .map(|m| Marker {
                    time: num(m.get("time")),
                    name: string(m.get("name")),
                    color: int(m.get("color")),
                })
                .collect(),
        })
        .collect();
    let scene_composition = array(&json, "scene_composition")
        .iter()
        .map(|p| Play {
            element_id: string(p.get("element_id")),
            clip_id: string(p.get("clip_id")),
            start_time: num(p.get("start_time")).unwrap_or(0.0),
            playback_speed: num(p.get("playback_speed")).unwrap_or(1.0),
            repeat_count: int(p.get("repeat_count")),
        })
        .collect();
    Animation {
        format_version: int(json.get("format_version")),
        clips,
        scene_composition,
        json,
    }
}

impl Scene {
    /// Reads a scene directory, a `.vmax.zip` or a single-file ZIP `.vmax`.
    pub fn open(path: &Path) -> Result<Scene> {
        Scene::open_with_max_decoded(path, codec::LIMIT)
    }

    /// Reads a zipped scene held in memory.
    pub fn from_zip(bytes: Vec<u8>) -> Result<Scene> {
        Scene::from_zip_with_max_decoded(bytes, codec::LIMIT)
    }

    /// Like [`Scene::open`], with `max_decoded` bytes in place of the 1 GiB
    /// bound on the package files read and on the bytes inflated from object
    /// data files. The app can write scenes past 1 GiB (about 31 solid 256³
    /// objects). Each object file stays limited to 1 GiB inflated.
    pub fn open_with_max_decoded(path: &Path, max_decoded: usize) -> Result<Scene> {
        Scene::read(&Package::open(path, max_decoded)?, max_decoded)
    }

    /// Like [`Scene::from_zip`], with `max_decoded` as in
    /// [`Scene::open_with_max_decoded`].
    pub fn from_zip_with_max_decoded(bytes: Vec<u8>, max_decoded: usize) -> Result<Scene> {
        Scene::read(&Package::zip(bytes, max_decoded)?, max_decoded)
    }

    fn read(package: &Package, max_decoded: usize) -> Result<Scene> {
        let text = package
            .read("scene.json")?
            .ok_or_else(|| bad("missing scene.json"))?;
        let json: Json =
            serde_json::from_slice(&text).map_err(|e| bad(format!("scene.json: {e}")))?;
        if too_deep(&json) {
            return Err(bad("scene.json is nested too deeply"));
        }
        let shape = || bad("scene.json needs an object with an integer v and an objects array");
        let version = json.get("v").and_then(Json::as_i64).ok_or_else(shape)?;
        let raw = json
            .get("objects")
            .and_then(Json::as_array)
            .ok_or_else(shape)?;
        let id = |node: &Json| {
            string(node.get("id")).ok_or_else(|| bad("scene node without a string id"))
        };
        let nodes: Vec<(String, &Json)> =
            if version == 2 && raw.first().is_some_and(Json::is_string) {
                raw.chunks(2)
                    .map(|pair| match pair {
                        [Json::String(id), node] if node.is_object() => Ok((id.clone(), node)),
                        _ => Err(bad(
                            "version 2 objects must alternate an ID string and an object",
                        )),
                    })
                    .collect::<Result<_>>()?
            } else {
                raw.iter().map(|o| Ok((id(o)?, o))).collect::<Result<_>>()?
            };
        let groups = match json.get("groups") {
            None => &[][..],
            Some(g) => g
                .as_array()
                .ok_or_else(|| bad("scene.json groups is not an array"))?,
        };
        let groups = groups
            .iter()
            .map(|g| {
                Ok(Group {
                    id: id(g)?,
                    name: string(g.get("name")),
                    parent: string(g.get("pid")),
                    group_type: string(g.get("groupType")),
                    hidden: g.get("h") == Some(&Json::Bool(true)),
                })
            })
            .collect::<Result<_>>()?;
        let budget = object::Budget::new(max_decoded);
        let mut decoded: HashMap<Option<String>, Arc<ObjectContents>> = HashMap::new();
        let mut palettes: HashMap<Option<String>, Arc<Palette>> = HashMap::new();
        let objects = nodes
            .into_iter()
            .map(|(id, o)| {
                let data = string(o.get("data"));
                let pal = string(o.get("pal"));
                let key = plain(data.as_ref()).map(str::to_owned);
                let contents = match decoded.get(&key) {
                    Some(c) => c.clone(),
                    None => {
                        let c = Arc::new(contents(package, key.as_deref(), &budget)?);
                        if budget.spent() {
                            return Err(object::over("scene data inflates", max_decoded as u64));
                        }
                        decoded.entry(key).or_insert(c).clone()
                    }
                };
                let key = plain(pal.as_ref()).map(str::to_owned);
                let palette = match palettes.get(&key) {
                    Some(p) => p.clone(),
                    None => {
                        let p = Arc::new(palette(package, key.as_deref())?);
                        palettes.entry(key).or_insert(p).clone()
                    }
                };
                Ok(Object {
                    id,
                    name: string(o.get("n")),
                    parent: string(o.get("pid")),
                    hist: string(o.get("hist")),
                    hidden: o.get("h") == Some(&Json::Bool(true)),
                    transform: Transform {
                        translation: vector(o.get("t_p")),
                        rotation: match o.get("t_r") {
                            Some(r) => Rotation::AxisAngle(vector(Some(r))),
                            None => Rotation::Euler(vector(o.get("t_a"))),
                        },
                        scale: vector(o.get("t_s")),
                    },
                    contents,
                    palette,
                    data,
                    pal,
                })
            })
            .collect::<Result<_>>()?;
        let animation =
            package.read("animations.vmaxa")?.map(|bytes| {
                match serde_json::from_slice::<Json>(&bytes) {
                    Ok(json) if too_deep(&json) => {
                        Err("animations.vmaxa is nested too deeply".to_owned())
                    }
                    Ok(json) if json.is_object() => Ok(animation(json)),
                    Ok(_) => Err("animations.vmaxa: the root is not an object".to_owned()),
                    Err(e) => Err(format!("animations.vmaxa: {e}")),
                }
            });
        Ok(Scene {
            version,
            groups,
            objects,
            animation,
            json,
        })
    }

    pub fn summary(&self) -> String {
        let mut out = String::new();
        let _ = writeln!(
            out,
            "scene {} objects {} groups {}",
            self.version,
            self.objects.len(),
            self.groups.len()
        );
        for (i, g) in self.groups.iter().enumerate() {
            let kind = g
                .group_type
                .as_deref()
                .filter(|k| ["geometry", "bone"].contains(k))
                .unwrap_or("group");
            let _ = writeln!(
                out,
                "group {i} id {} name {} parent {} type {kind}",
                text(&Some(g.id.clone())),
                text(&g.name),
                text(&g.parent),
            );
        }
        let mut geometries = HashMap::new();
        for (i, o) in self.objects.iter().enumerate() {
            object_lines(&mut out, i, o, &mut geometries);
        }
        match &self.animation {
            None => out.push_str("animation none\n"),
            Some(Err(_)) => out.push_str("animation error\n"),
            Some(Ok(a)) => animation_lines(&mut out, a),
        }
        out
    }
}

fn text(s: &Option<String>) -> String {
    s.as_deref().map_or("-".into(), |s| {
        s.chars().map(|c| if c < ' ' { '?' } else { c }).collect()
    })
}

fn number(v: Option<f64>) -> String {
    v.map_or("-".into(), g17)
}

/// The exact integer value: `{:.0}` expands an integral double in full.
fn integral(v: &Option<Number>) -> String {
    let Some(n) = v else { return "-".into() };
    match (n.as_i64(), n.as_u64()) {
        (Some(i), _) => i.to_string(),
        (_, Some(u)) => u.to_string(),
        _ => format!("{:.0}", n.as_f64().unwrap_or(0.0) + 0.0),
    }
}

fn nums(v: Option<&[f64]>) -> String {
    v.map_or("-".into(), |v| {
        v.iter().map(|&x| g17(x)).collect::<Vec<_>>().join(",")
    })
}

/// The `contents` line of each shared contents, by address, so that objects
/// naming one file compute it once.
type Geometries = HashMap<*const ObjectContents, String>;

fn object_lines(out: &mut String, i: usize, o: &Object, geometries: &mut Geometries) {
    let _ = writeln!(
        out,
        "object {i} id {} name {} parent {} data {} pal {} hist {} hidden {}",
        text(&Some(o.id.clone())),
        text(&o.name),
        text(&o.parent),
        text(&o.data),
        text(&o.pal),
        text(&o.hist),
        u8::from(o.hidden)
    );
    let t = &o.transform;
    let rotation = match &t.rotation {
        Rotation::AxisAngle(r) => nums(r.as_ref().map(|r| &r[..])),
        Rotation::Euler(e) => format!("euler {}", nums(e.as_ref().map(|e| &e[..]))),
    };
    let _ = writeln!(
        out,
        "object {i} transform {} {rotation} {}",
        nums(t.translation.as_ref().map(|v| &v[..])),
        nums(t.scale.as_ref().map(|v| &v[..]))
    );
    let contents = geometries
        .entry(Arc::as_ptr(&o.contents))
        .or_insert_with(|| match &*o.contents {
            ObjectContents::Voxels(c) => geometry(c).unwrap_or_else(|_| "error".into()),
            ObjectContents::Mesh => "mesh".into(),
            ObjectContents::Missing => "missing".into(),
            ObjectContents::Error(_) => "error".into(),
        });
    let _ = writeln!(out, "object {i} contents {contents}");
    let p = &o.palette;
    let source = match p.source {
        PaletteSource::Settings => "settings",
        PaletteSource::SettingsPng => "settings+png",
        PaletteSource::Png => "png",
        PaletteSource::Picture => "picture",
        PaletteSource::Default => "default",
    };
    let rgba: Vec<u8> = p.colors.iter().flatten().copied().collect();
    let _ = writeln!(
        out,
        "object {i} palette {source} colors {} {}",
        p.colors.len(),
        sha256_hex(&rgba)
    );
    for m in &p.materials {
        let _ = writeln!(
            out,
            "object {i} material {} sic {} mc {} rc {} shadows {} medium {} name {}",
            text(&m.mi),
            number(m.sic),
            number(m.mc),
            number(m.rc),
            u8::from(m.shadows),
            m.medium.map_or("none".into(), |md| nums(Some(&md))),
            text(&m.name)
        );
    }
}

fn animation_lines(out: &mut String, a: &Animation) {
    let _ = writeln!(
        out,
        "animation {} clips {} plays {}",
        integral(&a.format_version),
        a.clips.len(),
        a.scene_composition.len()
    );
    for (c, clip) in a.clips.iter().enumerate() {
        let _ = writeln!(
            out,
            "clip {c} id {} name {} duration {} fps {} loop {} tracks {} markers {}",
            text(&clip.id),
            text(&clip.name),
            number(clip.duration),
            number(clip.frame_rate),
            text(&clip.loop_mode),
            clip.tracks.len(),
            clip.markers.len()
        );
        for (t, track) in clip.tracks.iter().enumerate() {
            let _ = writeln!(
                out,
                "track {c} {t} id {} target {} channel {} keys {}",
                text(&track.id),
                text(&track.target_id),
                text(&track.channel),
                track.keyframes.len()
            );
            for (k, key) in track.keyframes.iter().enumerate() {
                let parts =
                    |v: &[Option<f64>]| v.iter().map(|&x| number(x)).collect::<Vec<_>>().join(",");
                let value = match &key.value {
                    KeyValue::Vector3(v) => format!("vector3 {}", parts(v)),
                    KeyValue::Quaternion(q) => format!("quaternion {}", parts(q)),
                    KeyValue::Scalar(s) => format!("scalar {}", number(*s)),
                    KeyValue::Boolean(b) => format!("boolean {b}"),
                    KeyValue::Other(kind) => format!("{} -", text(kind)),
                };
                let _ = writeln!(
                    out,
                    "key {c} {t} {k} time {} interpolation {} value {value}",
                    number(key.time),
                    text(&key.interpolation)
                );
            }
        }
        for (m, marker) in clip.markers.iter().enumerate() {
            let _ = writeln!(
                out,
                "marker {c} {m} time {} name {} color {}",
                number(marker.time),
                text(&marker.name),
                integral(&marker.color)
            );
        }
    }
    for (p, play) in a.scene_composition.iter().enumerate() {
        let _ = writeln!(
            out,
            "play {p} element {} clip {} start {} speed {} repeat {}",
            text(&play.element_id),
            text(&play.clip_id),
            g17(play.start_time),
            g17(play.playback_speed),
            integral(&play.repeat_count)
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn png(filter: u8, row: &[u8], colour_type: u8) -> Vec<u8> {
        let chunk = |kind: &[u8], body: &[u8]| {
            let mut c = (body.len() as u32).to_be_bytes().to_vec();
            let mut typed = kind.to_vec();
            typed.extend_from_slice(body);
            c.extend_from_slice(&typed);
            c.extend_from_slice(&crc32(&typed).to_be_bytes());
            c
        };
        let channels = if colour_type == 6 { 4 } else { 3 };
        let mut ihdr = ((row.len() / channels) as u32).to_be_bytes().to_vec();
        ihdr.extend_from_slice(&[0, 0, 0, 1, 8, colour_type, 0, 0, 0]);
        let mut raw = vec![filter];
        raw.extend_from_slice(row);
        let mut out = b"\x89PNG\r\n\x1a\n".to_vec();
        out.extend(chunk(b"IHDR", &ihdr));
        out.extend(chunk(
            b"IDAT",
            &miniz_oxide::deflate::compress_to_vec_zlib(&raw, 6),
        ));
        out.extend(chunk(b"IEND", &[]));
        out
    }

    #[test]
    fn strip_filters() {
        assert_eq!(
            png_strip(&png(0, &[1, 2, 3, 4, 5, 6, 7, 8], 6)),
            Some(vec![[1, 2, 3, 4], [5, 6, 7, 8]])
        );
        assert_eq!(
            png_strip(&png(1, &[1, 2, 3, 4, 1, 1, 1, 1], 6)),
            Some(vec![[1, 2, 3, 4], [2, 3, 4, 5]])
        );
        assert_eq!(
            png_strip(&png(3, &[10, 2, 3, 4, 1, 1, 1, 1], 6)),
            Some(vec![[10, 2, 3, 4], [6, 2, 2, 3]])
        );
        assert_eq!(
            png_strip(&png(4, &[9, 9, 9, 1, 1, 1], 2)),
            Some(vec![[9, 9, 9, 255], [10, 10, 10, 255]])
        );
        assert_eq!(png_strip(&png(5, &[1, 2, 3, 4], 6)), None);
        let mut damaged = png(0, &[1, 2, 3, 4], 6);
        damaged[20] ^= 1;
        assert_eq!(png_strip(&damaged), None);
    }

    /// A stored ZIP entry: name, bytes, declared size, CRC-32.
    type Entry = (String, Vec<u8>, u64, u32);

    /// A ZIP64 archive of stored entries.
    fn zip64(files: &[Entry]) -> Vec<u8> {
        let mut out = Vec::new();
        let mut central = Vec::new();
        for (name, data, size, crc) in files {
            let offset = out.len() as u64;
            out.extend_from_slice(b"PK\x03\x04\x2d\0\0\0\0\0\0\0\0\0");
            out.extend_from_slice(&crc.to_le_bytes());
            out.extend_from_slice(&(data.len() as u32).to_le_bytes().repeat(2));
            out.extend_from_slice(&(name.len() as u16).to_le_bytes());
            out.extend_from_slice(&[0, 0]);
            out.extend_from_slice(name.as_bytes());
            out.extend_from_slice(data);
            central.extend_from_slice(b"PK\x01\x02\x2d\0\x2d\0\0\0\0\0\0\0\0\0");
            central.extend_from_slice(&crc.to_le_bytes());
            central.extend_from_slice(&[0xff; 8]);
            central.extend_from_slice(&(name.len() as u16).to_le_bytes());
            central.extend_from_slice(&28u16.to_le_bytes());
            central.extend_from_slice(&[0; 10]);
            central.extend_from_slice(&[0xff; 4]);
            central.extend_from_slice(name.as_bytes());
            central.extend_from_slice(&1u16.to_le_bytes());
            central.extend_from_slice(&24u16.to_le_bytes());
            for v in [*size, data.len() as u64, offset] {
                central.extend_from_slice(&v.to_le_bytes());
            }
        }
        let start = out.len() as u64;
        out.extend_from_slice(&central);
        let record = out.len() as u64;
        out.extend_from_slice(b"PK\x06\x06");
        out.extend_from_slice(&44u64.to_le_bytes());
        out.extend_from_slice(&[0x2d, 0, 0x2d, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
        let count = files.len() as u64;
        for v in [count, count, central.len() as u64, start] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(b"PK\x06\x07\0\0\0\0");
        out.extend_from_slice(&record.to_le_bytes());
        out.extend_from_slice(&1u32.to_le_bytes());
        out.extend_from_slice(b"PK\x05\x06\0\0\0\0");
        out.extend_from_slice(&[0xff; 12]);
        out.extend_from_slice(&[0, 0]);
        out
    }

    fn entry(name: &str, data: &[u8]) -> Entry {
        (
            name.to_owned(),
            data.to_vec(),
            data.len() as u64,
            crc32(data),
        )
    }

    fn beacon() -> (PathBuf, Vec<Entry>) {
        let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../Samples/Beacon.vmax");
        let files = [
            "scene.json",
            "contents.vmaxb",
            "palette.png",
            "animations.vmaxa",
        ]
        .iter()
        .map(|n| entry(&format!("Beacon.vmax/{n}"), &fs::read(dir.join(n)).unwrap()))
        .collect();
        (dir, files)
    }

    #[test]
    fn reads_zip64_archives() {
        let (dir, files) = beacon();
        let zipped = Scene::from_zip(zip64(&files)).unwrap().summary();
        assert_eq!(zipped, Scene::open(&dir).unwrap().summary());
    }

    #[test]
    fn reads_only_the_files_the_scene_uses() {
        let (dir, mut files) = beacon();
        let expected = Scene::open(&dir).unwrap().summary();
        files.push((
            "Beacon.vmax/history.vmaxhb".into(),
            vec![1, 2, 3],
            1 << 31,
            0,
        ));
        files.push(("Beacon.vmax/junk".into(), vec![1, 2, 3], 3, 0));
        assert_eq!(Scene::from_zip(zip64(&files)).unwrap().summary(), expected);
        let mut damaged = files.clone();
        damaged[2].3 ^= 1;
        assert!(Scene::from_zip(zip64(&damaged)).is_err());
        let mut large = files.clone();
        large[2].2 = 1 << 31;
        let error = Scene::from_zip(zip64(&large)).unwrap_err().to_string();
        assert!(error.contains("--max-decoded-mib"), "{error}");
    }

    #[test]
    fn objects_naming_one_file_share_it() {
        let (_, mut files) = beacon();
        let json = r#"{"v": 6, "objects": [
            {"id": "A", "data": "contents.vmaxb", "pal": "palette.png"},
            {"id": "B", "data": "contents.vmaxb", "pal": "palette.png"}]}"#;
        files[0] = entry("Beacon.vmax/scene.json", json.as_bytes());
        let scene = Scene::from_zip(zip64(&files)).unwrap();
        let [a, b] = &scene.objects[..] else { panic!() };
        assert!(Arc::ptr_eq(&a.contents, &b.contents) && Arc::ptr_eq(&a.palette, &b.palette));
        assert!(matches!(*a.contents, ObjectContents::Voxels(_)));
    }

    #[test]
    fn zip_names_are_utf8_only_with_flag_bit_11() {
        assert_eq!(zip_name(b"Caf\x82.vmaxb", 0).unwrap(), "Café.vmaxb");
        assert_eq!(zip_name("Café.vmaxb".as_bytes(), 0).unwrap(), "Caf├⌐.vmaxb");
        assert_eq!(
            zip_name("Café.vmaxb".as_bytes(), 0x800).unwrap(),
            "Café.vmaxb"
        );
        assert_eq!(zip_name(b"\xff", 0).unwrap(), "\u{a0}");
        assert!(zip_name(b"Caf\x82", 0x800).is_none());
    }

    fn scene(json: &str, animation: Option<&str>) -> Result<Scene> {
        let mut files = vec![entry("scene.json", json.as_bytes())];
        files.extend(animation.map(|a| entry("animations.vmaxa", a.as_bytes())));
        Scene::from_zip(zip64(&files))
    }

    #[test]
    fn json_nesting_stops_at_depth_100() {
        let nested = |levels: usize| format!("{}0{}", "[".repeat(levels), "]".repeat(levels));
        let with = |levels: usize| format!(r#"{{"v": 6, "objects": [], "x": {}}}"#, nested(levels));
        assert!(scene(&with(99), None).is_ok());
        assert!(scene(&with(100), None).is_err());
        let keyed = format!(
            r#"{{"v": 6, "objects": [], "x": {}{{}}{}}}"#,
            "[".repeat(99),
            "]".repeat(99)
        );
        assert!(scene(&keyed, None).is_ok());
        let keyed = keyed.replace("{}", r#"{"k": 0}"#);
        assert!(scene(&keyed, None).is_err());
        let base = r#"{"v": 6, "objects": []}"#;
        let animation = |levels: usize| {
            let text = format!(r#"{{"format_version": 1, "x": {}}}"#, nested(levels));
            scene(base, Some(&text)).unwrap().summary()
        };
        assert!(animation(99).ends_with("animation 1 clips 0 plays 0\n"));
        assert!(animation(100).ends_with("animation error\n"));
    }

    #[test]
    fn scene_structure_is_strict() {
        for json in [
            "[]",
            r#"{"objects": []}"#,
            r#"{"v": 6.0, "objects": []}"#,
            r#"{"v": 6}"#,
            r#"{"v": 6, "objects": [], "groups": null}"#,
            r#"{"v": 6, "objects": [{"n": "no id"}]}"#,
            r#"{"v": 6, "objects": [], "groups": [7]}"#,
            r#"{"v": 2, "objects": ["A", {}, "B"]}"#,
            r#"{"v": 2, "objects": ["A", "B"]}"#,
        ] {
            assert!(scene(json, None).is_err(), "{json}");
        }
        let lenient = r#"{"v": 2, "objects": ["A", {"id": "X", "n": 7, "data": 1}]}"#;
        let summary = scene(lenient, None).unwrap().summary();
        assert!(summary.contains("object 0 id A name - parent - data - pal - hist - hidden 0\n"));
        assert!(summary.contains("object 0 contents error\n"));
    }
}
