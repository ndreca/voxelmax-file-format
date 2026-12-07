//! Scene packages (SPEC §1, docs/): a `.vmax` directory, a `Name.vmax.zip`, or a
//! single-file ZIP `.vmax`, with scene.json, palettes and animations.vmaxa.
use crate::hash::{crc32, sha256_hex};
use crate::object::{self, Contents};
use crate::plist::{self, Value};
use crate::summary::{g17, geometry, metadata_hash};
use crate::{bad, codec, lzfse};
use serde_json::Value as Json;
use std::collections::HashMap;
use std::fmt::Write;
use std::fs;
use std::io::{ErrorKind, Result};
use std::path::{Path, PathBuf};

#[derive(Debug, Clone, PartialEq)]
pub enum Rotation {
    /// `t_r`: axis x, y, z and angle in radians.
    AxisAngle([f64; 4]),
    /// Obsolete `t_a`: Euler angles in radians.
    Euler([f64; 3]),
}

#[derive(Debug, Clone, PartialEq)]
pub struct Transform {
    pub translation: [f64; 3],
    pub rotation: Rotation,
    pub scale: [f64; 3],
}

#[derive(Debug, Clone, PartialEq)]
pub struct Group {
    pub id: String,
    pub name: Option<String>,
    pub parent: Option<String>,
    pub group_type: Option<String>,
    pub hidden: bool,
    pub transform: Transform,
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
    pub data: String,
    pub pal: String,
    pub hist: String,
    pub hidden: bool,
    pub transform: Transform,
    pub contents: ObjectContents,
    pub palette: Palette,
}

#[derive(Debug, Clone, PartialEq)]
pub enum KeyValue {
    Vector3([f64; 3]),
    Quaternion([f64; 4]),
    Scalar(f64),
    Boolean(bool),
    Other(String),
}

#[derive(Debug, Clone, PartialEq)]
pub struct Keyframe {
    pub time: f64,
    pub interpolation: String,
    pub value: KeyValue,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Track {
    pub id: String,
    pub target_id: String,
    pub channel: String,
    pub keyframes: Vec<Keyframe>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Marker {
    pub time: f64,
    pub name: String,
    pub color: i64,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Clip {
    pub id: String,
    pub name: String,
    pub duration: f64,
    pub frame_rate: f64,
    pub loop_mode: String,
    pub tracks: Vec<Track>,
    pub markers: Vec<Marker>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Play {
    pub element_id: String,
    pub clip_id: Option<String>,
    pub start_time: f64,
    pub playback_speed: f64,
    pub repeat_count: Option<i64>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Animation {
    pub format_version: i64,
    pub clips: Vec<Clip>,
    pub scene_composition: Vec<Play>,
    pub json: Json,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Scene {
    pub version: i64,
    pub groups: Vec<Group>,
    pub objects: Vec<Object>,
    pub animation: Option<Animation>,
    pub json: Json,
}

struct ZipEntry {
    method: u16,
    flags: u16,
    crc: u32,
    compressed: usize,
    size: usize,
    offset: usize,
}

enum Package {
    Directory(PathBuf),
    Zip {
        bytes: Vec<u8>,
        entries: HashMap<String, ZipEntry>,
        prefix: String,
    },
}

fn u16_at(b: &[u8], at: usize) -> Option<u16> {
    b.get(at..at + 2).map(|s| u16::from_le_bytes([s[0], s[1]]))
}

fn u32_at(b: &[u8], at: usize) -> Option<u32> {
    b.get(at..at + 4)
        .map(|s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

fn zip_entries(bytes: &[u8]) -> Result<HashMap<String, ZipEntry>> {
    let invalid = || bad("invalid ZIP archive");
    let search_from = bytes.len().saturating_sub(22 + 0xffff);
    let eocd = (search_from..bytes.len().saturating_sub(21))
        .rev()
        .find(|&i| bytes[i..].starts_with(b"PK\x05\x06"))
        .ok_or_else(invalid)?;
    let count = usize::from(u16_at(bytes, eocd + 10).ok_or_else(invalid)?);
    let mut at = u32_at(bytes, eocd + 16).ok_or_else(invalid)? as usize;
    let mut entries = HashMap::new();
    for _ in 0..count {
        let h = bytes.get(at..at + 46).ok_or_else(invalid)?;
        if !h.starts_with(b"PK\x01\x02") {
            return Err(invalid());
        }
        let field = |o: usize| u16_at(h, o).map_or(0, usize::from);
        let word = |o: usize| u32_at(h, o).unwrap_or(0);
        let name_len = field(28);
        let name = bytes.get(at + 46..at + 46 + name_len).ok_or_else(invalid)?;
        let entry = ZipEntry {
            flags: field(8) as u16,
            method: field(10) as u16,
            crc: word(16),
            compressed: word(20) as usize,
            size: word(24) as usize,
            offset: word(42) as usize,
        };
        if [word(20), word(24), word(42)].contains(&u32::MAX) {
            return Err(bad("ZIP64 archives are not supported"));
        }
        entries.insert(String::from_utf8_lossy(name).into_owned(), entry);
        at += 46 + name_len + field(30) + field(32);
    }
    Ok(entries)
}

fn zip_read(bytes: &[u8], e: &ZipEntry) -> Result<Vec<u8>> {
    let invalid = || bad("invalid ZIP entry");
    if e.flags & 1 != 0 {
        return Err(bad("encrypted ZIP entry"));
    }
    let local = bytes
        .get(e.offset..e.offset + 30)
        .filter(|h| h.starts_with(b"PK\x03\x04"))
        .ok_or_else(invalid)?;
    let start = e.offset
        + 30
        + usize::from(u16_at(local, 26).unwrap_or(0))
        + usize::from(u16_at(local, 28).unwrap_or(0));
    let data = bytes
        .get(start..start.saturating_add(e.compressed))
        .ok_or_else(invalid)?;
    let out = match e.method {
        0 if e.compressed == e.size => data.to_vec(),
        8 => miniz_oxide::inflate::decompress_to_vec_with_limit(data, e.size)
            .map_err(|_| invalid())?,
        _ => return Err(bad("unsupported ZIP compression method")),
    };
    if out.len() != e.size || crc32(&out) != e.crc {
        return Err(invalid());
    }
    Ok(out)
}

impl Package {
    fn open(path: &Path) -> Result<Package> {
        if path.is_dir() {
            return Ok(Package::Directory(path.to_path_buf()));
        }
        Package::zip(fs::read(path)?)
    }

    fn zip(bytes: Vec<u8>) -> Result<Package> {
        if !bytes.starts_with(b"PK\x03\x04") {
            return Err(bad("not a scene directory or ZIP archive"));
        }
        let entries = zip_entries(&bytes)?;
        let prefix = if entries.contains_key("scene.json") {
            String::new()
        } else {
            let mut folders: Vec<&str> = entries
                .keys()
                .filter_map(|n| n.strip_suffix("/scene.json"))
                .filter(|f| f.ends_with(".vmax") && !f.contains('/'))
                .collect();
            folders.sort_unstable();
            folders.dedup();
            match folders[..] {
                [folder] => format!("{folder}/"),
                [] => return Err(bad("the archive holds no scene.json")),
                _ => return Err(bad("the archive holds more than one scene")),
            }
        };
        Ok(Package::Zip {
            bytes,
            entries,
            prefix,
        })
    }

    /// `None` when the file does not exist.
    fn read(&self, name: &str) -> Option<Result<Vec<u8>>> {
        if name.is_empty() || name == "." || name == ".." || name.contains(['/', '\\']) {
            return Some(Err(bad(
                "file names in scene.json must name files at the package root",
            )));
        }
        match self {
            Package::Directory(dir) => match fs::read(dir.join(name)) {
                Err(e) if e.kind() == ErrorKind::NotFound => None,
                other => Some(other),
            },
            Package::Zip {
                bytes,
                entries,
                prefix,
            } => entries
                .get(&format!("{prefix}{name}"))
                .map(|e| zip_read(bytes, e)),
        }
    }
}

fn png_strip(png: &[u8]) -> Option<Vec<[u8; 4]>> {
    let rest = png.strip_prefix(b"\x89PNG\r\n\x1a\n")?;
    let mut at = 0;
    let mut header: Option<&[u8]> = None;
    let mut idat = Vec::new();
    loop {
        let len = u32::from_be_bytes(rest.get(at..at + 4)?.try_into().ok()?) as usize;
        let chunk = rest.get(at + 4..(at + 8).checked_add(len)?)?;
        let crc = u32::from_be_bytes(rest.get(at + 8 + len..at + 12 + len)?.try_into().ok()?);
        if crc32(chunk) != crc {
            return None;
        }
        let (kind, body) = chunk.split_at(4);
        match (kind, header) {
            (b"IHDR", None) if len == 13 => header = Some(body),
            (_, None) => return None,
            (b"IDAT", _) => idat.extend_from_slice(body),
            (b"IEND", _) => break,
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
    if height != 1
        || !(1..=256).contains(&width)
        || h[8] != 8
        || h[10] != 0
        || h[11] != 0
        || h[12] != 0
    {
        return None;
    }
    let mut row =
        miniz_oxide::inflate::decompress_to_vec_zlib_with_limit(&idat, 1 + width * channels)
            .ok()?;
    if row.len() != 1 + width * channels {
        return None;
    }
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
        && matches!(
            v.get("transparency"),
            Some(Value::Int(_) | Value::Real32(_) | Value::Real64(_))
        )
        && v.get("cmt")
            .is_none_or(|c| c.as_str().is_some_and(|c| MIX.contains(&c)))
}

fn number(v: Option<&Value>) -> Option<f64> {
    match v? {
        Value::Int(i) => Some(*i as f64),
        Value::Real32(f) => Some(f64::from(*f)),
        Value::Real64(d) => Some(*d),
        _ => None,
    }
}

fn material(m: &Value) -> Material {
    let md = m.get("md");
    let medium = match (
        number(md.and_then(|d| d.get("t"))),
        number(md.and_then(|d| d.get("i"))),
        number(md.and_then(|d| d.get("a"))),
    ) {
        (Some(t), Some(i), Some(a)) => Some([t, i, a]),
        _ => None,
    };
    Material {
        mi: m.get("mi").and_then(Value::as_str).map(str::to_owned),
        sic: number(m.get("sic")),
        mc: number(m.get("mc")),
        rc: number(m.get("rc")),
        shadows: !matches!(m.get("sh"), Some(Value::Bool(false))),
        medium,
        name: m.get("nm").and_then(Value::as_str).map(str::to_owned),
    }
}

fn palette(package: &Package, pal: &str) -> Palette {
    let file = |name: &str| package.read(name).and_then(Result::ok);
    let settings_name = pal
        .strip_suffix(".png")
        .map_or(pal.to_owned(), |base| format!("{base}.settings.vmaxpsb"));
    let png = file(pal);
    let strip = png.as_deref().and_then(png_strip);
    let settings = file(&settings_name)
        .and_then(|b| plist::parse(&b).ok())
        .filter(settings_counts);
    let Some(settings) = settings else {
        let (source, colors) = match (strip, png) {
            (Some(c), _) => (PaletteSource::Png, c),
            (None, Some(_)) => (PaletteSource::Picture, Vec::new()),
            (None, None) => (PaletteSource::Default, Vec::new()),
        };
        return Palette {
            source,
            colors: colors.into_iter().take(255).collect(),
            materials: Vec::new(),
            settings: None,
        };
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
        .map(material)
        .collect();
    Palette {
        source,
        colors: colors.into_iter().take(255).collect(),
        materials,
        settings: Some(settings),
    }
}

fn contents(package: &Package, data: &str) -> ObjectContents {
    let bytes = match package.read(data) {
        None => return ObjectContents::Missing,
        Some(Err(e)) => return ObjectContents::Error(e.to_string()),
        Some(Ok(b)) => b,
    };
    if data.ends_with(".scndata") {
        let compact =
            bytes.starts_with(b"VXC\x1a") && bytes.get(4).is_some_and(|t| t & 0xc0 == 0x80);
        if !compact {
            if !bytes.starts_with(b"bvx") {
                return ObjectContents::Mesh;
            }
            match lzfse::decode(&bytes, codec::LIMIT) {
                Ok((inflated, _)) if inflated.windows(15).any(|w| w == b"NSKeyedArchiver") => {
                    return ObjectContents::Mesh
                }
                Ok(_) => {}
                Err(e) => return ObjectContents::Error(e.to_string()),
            }
        }
    }
    match object::read_contents(&bytes) {
        Ok(c) => ObjectContents::Voxels(Box::new(c)),
        Err(e) => ObjectContents::Error(e.to_string()),
    }
}

fn string(v: &Json, key: &str) -> Option<String> {
    v.get(key).and_then(Json::as_str).map(str::to_owned)
}

fn required(v: &Json, key: &str) -> Result<String> {
    string(v, key).ok_or_else(|| bad(format!("missing string {key}")))
}

fn num(v: Option<&Json>, what: &str) -> Result<f64> {
    v.and_then(Json::as_f64)
        .ok_or_else(|| bad(format!("{what} is not a number")))
}

fn vector<const N: usize>(v: Option<&Json>, what: &str) -> Option<Result<[f64; N]>> {
    let items = v?.as_array().filter(|a| a.len() == N);
    Some(
        items
            .ok_or_else(|| bad(format!("{what} needs {N} numbers")))
            .and_then(|a| {
                let mut out = [0.0; N];
                for (o, x) in out.iter_mut().zip(a) {
                    *o = num(Some(x), what)?;
                }
                Ok(out)
            }),
    )
}

fn transform(v: &Json, euler: bool) -> Result<Transform> {
    let missing = |k: &str| bad(format!("missing {k}"));
    let rotation = match vector::<4>(v.get("t_r"), "t_r") {
        Some(r) => Rotation::AxisAngle(r?),
        None if euler => {
            Rotation::Euler(vector::<3>(v.get("t_a"), "t_a").ok_or_else(|| missing("t_r or t_a"))??)
        }
        None => return Err(missing("t_r")),
    };
    Ok(Transform {
        translation: vector(v.get("t_p"), "t_p").ok_or_else(|| missing("t_p"))??,
        rotation,
        scale: vector(v.get("t_s"), "t_s").ok_or_else(|| missing("t_s"))??,
    })
}

fn array<'a>(v: &'a Json, key: &str) -> Result<&'a [Json]> {
    v.get(key)
        .and_then(Json::as_array)
        .map(Vec::as_slice)
        .ok_or_else(|| bad(format!("missing array {key}")))
}

fn integer(v: Option<&Json>, what: &str) -> Result<i64> {
    v.and_then(Json::as_i64)
        .ok_or_else(|| bad(format!("{what} is not an integer")))
}

fn key_value(v: &Json) -> Result<KeyValue> {
    let kind = required(v, "kind")?;
    let payload = v.get(kind.as_str());
    let component = |p: &Json, axis: &str| num(p.get(axis), "keyframe value");
    Ok(match (kind.as_str(), payload) {
        ("vector3", Some(p)) => {
            KeyValue::Vector3([component(p, "x")?, component(p, "y")?, component(p, "z")?])
        }
        ("quaternion", Some(p)) => KeyValue::Quaternion([
            component(p, "x")?,
            component(p, "y")?,
            component(p, "z")?,
            component(p, "w")?,
        ]),
        ("scalar", p) => KeyValue::Scalar(num(p, "scalar keyframe value")?),
        ("boolean", p) => KeyValue::Boolean(
            p.and_then(Json::as_bool)
                .ok_or_else(|| bad("boolean keyframe value"))?,
        ),
        ("vector3" | "quaternion", None) => {
            return Err(bad("keyframe value without its components"))
        }
        _ => KeyValue::Other(kind),
    })
}

fn animation(json: Json) -> Result<Animation> {
    let clips = match json.get("clips") {
        None => Vec::new(),
        Some(_) => array(&json, "clips")?
            .iter()
            .map(|c| {
                let tracks = array(c, "tracks")?
                    .iter()
                    .map(|t| {
                        let keyframes = array(t, "keyframes")?
                            .iter()
                            .map(|k| {
                                Ok(Keyframe {
                                    time: num(k.get("time"), "time")?,
                                    interpolation: required(k, "interpolation")?,
                                    value: key_value(
                                        k.get("value")
                                            .ok_or_else(|| bad("keyframe without value"))?,
                                    )?,
                                })
                            })
                            .collect::<Result<_>>()?;
                        Ok(Track {
                            id: required(t, "id")?,
                            target_id: required(t, "targetID")?,
                            channel: required(t, "channel")?,
                            keyframes,
                        })
                    })
                    .collect::<Result<_>>()?;
                let markers = array(c, "markers")?
                    .iter()
                    .map(|m| {
                        Ok(Marker {
                            time: num(m.get("time"), "time")?,
                            name: required(m, "name")?,
                            color: integer(m.get("color"), "color")?,
                        })
                    })
                    .collect::<Result<_>>()?;
                Ok(Clip {
                    id: required(c, "id")?,
                    name: required(c, "name")?,
                    duration: num(c.get("duration"), "duration")?,
                    frame_rate: num(c.get("frameRate"), "frameRate")?,
                    loop_mode: required(c, "loopMode")?,
                    tracks,
                    markers,
                })
            })
            .collect::<Result<_>>()?,
    };
    let scene_composition = match json.get("scene_composition") {
        None => Vec::new(),
        Some(_) => array(&json, "scene_composition")?
            .iter()
            .map(|p| {
                Ok(Play {
                    element_id: required(p, "element_id")?,
                    clip_id: string(p, "clip_id"),
                    start_time: p
                        .get("start_time")
                        .map_or(Ok(0.0), |v| num(Some(v), "start_time"))?,
                    playback_speed: p
                        .get("playback_speed")
                        .map_or(Ok(1.0), |v| num(Some(v), "playback_speed"))?,
                    repeat_count: p
                        .get("repeat_count")
                        .map(|v| integer(Some(v), "repeat_count"))
                        .transpose()?,
                })
            })
            .collect::<Result<_>>()?,
    };
    Ok(Animation {
        format_version: integer(json.get("format_version"), "format_version")?,
        clips,
        scene_composition,
        json,
    })
}

impl Scene {
    /// Reads a scene directory, a `.vmax.zip` or a single-file ZIP `.vmax`.
    pub fn open(path: &Path) -> Result<Scene> {
        Scene::read(&Package::open(path)?)
    }

    /// Reads a zipped scene held in memory.
    pub fn from_zip(bytes: Vec<u8>) -> Result<Scene> {
        Scene::read(&Package::zip(bytes)?)
    }

    fn read(package: &Package) -> Result<Scene> {
        let text = package
            .read("scene.json")
            .ok_or_else(|| bad("missing scene.json"))??;
        let json: Json =
            serde_json::from_slice(&text).map_err(|e| bad(format!("scene.json: {e}")))?;
        let version = integer(json.get("v"), "v")?;
        let groups = match json.get("groups") {
            None => Vec::new(),
            Some(_) => array(&json, "groups")?
                .iter()
                .map(|g| {
                    Ok(Group {
                        id: required(g, "id")?,
                        name: string(g, "name"),
                        parent: string(g, "pid"),
                        group_type: string(g, "groupType"),
                        hidden: g.get("h") == Some(&Json::Bool(true)),
                        transform: transform(g, false)?,
                    })
                })
                .collect::<Result<_>>()?,
        };
        let objects = array(&json, "objects")?
            .iter()
            .map(|o| {
                let data = required(o, "data")?;
                let pal = required(o, "pal")?;
                Ok(Object {
                    id: required(o, "id")?,
                    name: string(o, "n"),
                    parent: string(o, "pid"),
                    hist: required(o, "hist")?,
                    hidden: o.get("h") == Some(&Json::Bool(true)),
                    transform: transform(o, true)?,
                    contents: contents(package, &data),
                    palette: palette(package, &pal),
                    data,
                    pal,
                })
            })
            .collect::<Result<_>>()?;
        let animation = match package.read("animations.vmaxa") {
            None => None,
            Some(bytes) => {
                let json = serde_json::from_slice(&bytes?)
                    .map_err(|e| bad(format!("animations.vmaxa: {e}")))?;
                Some(animation(json)?)
            }
        };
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
            let _ = writeln!(
                out,
                "group {i} id {} name {} parent {} type {}",
                text(&g.id),
                optional(&g.name),
                optional(&g.parent),
                text(g.group_type.as_deref().unwrap_or("group"))
            );
        }
        for (i, o) in self.objects.iter().enumerate() {
            object_lines(&mut out, i, o);
        }
        match &self.animation {
            None => out.push_str("animation none\n"),
            Some(a) => animation_lines(&mut out, a),
        }
        out
    }
}

fn text(s: &str) -> String {
    s.chars().map(|c| if c < ' ' { '?' } else { c }).collect()
}

fn optional(s: &Option<String>) -> String {
    s.as_deref().map_or("-".into(), text)
}

fn nums(v: &[f64]) -> String {
    v.iter().map(|&x| g17(x)).collect::<Vec<_>>().join(",")
}

fn object_lines(out: &mut String, i: usize, o: &Object) {
    let _ = writeln!(
        out,
        "object {i} id {} name {} parent {} data {} pal {} hist {} hidden {}",
        text(&o.id),
        optional(&o.name),
        optional(&o.parent),
        text(&o.data),
        text(&o.pal),
        text(&o.hist),
        u8::from(o.hidden)
    );
    let t = &o.transform;
    let rotation = match &t.rotation {
        Rotation::AxisAngle(r) => nums(r),
        Rotation::Euler(e) => format!("euler {}", nums(e)),
    };
    let _ = writeln!(
        out,
        "object {i} transform {} {rotation} {}",
        nums(&t.translation),
        nums(&t.scale)
    );
    let contents = match &o.contents {
        ObjectContents::Voxels(c) => match (metadata_hash(&c.metadata), c.voxels()) {
            (Ok(_), Ok(mut v)) => geometry(&mut v),
            _ => "error".into(),
        },
        ObjectContents::Mesh => "mesh".into(),
        ObjectContents::Missing => "missing".into(),
        ObjectContents::Error(_) => "error".into(),
    };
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
    if matches!(
        p.source,
        PaletteSource::Settings | PaletteSource::SettingsPng
    ) {
        for m in &p.materials {
            let n = |v: Option<f64>| v.map_or("-".into(), g17);
            let _ = writeln!(
                out,
                "object {i} material {} sic {} mc {} rc {} shadows {} medium {} name {}",
                optional(&m.mi),
                n(m.sic),
                n(m.mc),
                n(m.rc),
                u8::from(m.shadows),
                m.medium.map_or("none".into(), |md| nums(&md)),
                optional(&m.name)
            );
        }
    }
}

fn animation_lines(out: &mut String, a: &Animation) {
    let _ = writeln!(
        out,
        "animation {} clips {} plays {}",
        a.format_version,
        a.clips.len(),
        a.scene_composition.len()
    );
    for (c, clip) in a.clips.iter().enumerate() {
        let _ = writeln!(
            out,
            "clip {c} id {} name {} duration {} fps {} loop {} tracks {} markers {}",
            text(&clip.id),
            text(&clip.name),
            g17(clip.duration),
            g17(clip.frame_rate),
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
                let value = match &key.value {
                    KeyValue::Vector3(v) => format!("vector3 {}", nums(v)),
                    KeyValue::Quaternion(q) => format!("quaternion {}", nums(q)),
                    KeyValue::Scalar(s) => format!("scalar {}", g17(*s)),
                    KeyValue::Boolean(b) => format!("boolean {b}"),
                    KeyValue::Other(kind) => format!("{} -", text(kind)),
                };
                let _ = writeln!(
                    out,
                    "key {c} {t} {k} time {} interpolation {} value {value}",
                    g17(key.time),
                    text(&key.interpolation)
                );
            }
        }
        for (m, marker) in clip.markers.iter().enumerate() {
            let _ = writeln!(
                out,
                "marker {c} {m} time {} name {} color {}",
                g17(marker.time),
                text(&marker.name),
                marker.color
            );
        }
    }
    for (p, play) in a.scene_composition.iter().enumerate() {
        let _ = writeln!(
            out,
            "play {p} element {} clip {} start {} speed {} repeat {}",
            text(&play.element_id),
            optional(&play.clip_id),
            g17(play.start_time),
            g17(play.playback_speed),
            play.repeat_count.map_or("-".into(), |r| r.to_string())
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
}
