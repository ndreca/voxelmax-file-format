//! Text summaries compared across implementations: the object summary of
//! interop/vectors/README.md and the scene summary of the portable reader contract.
use crate::hash::{sha256_hex, Sha256};
use crate::object::{self, Contents, Kind, Mask, Snapshot, Voxels};
use crate::plist::Value;
use crate::{bad, codec::LIMIT, scene};
use std::collections::HashMap;
use std::fmt::Write;
use std::io::Result;
use std::path::Path;

/// C `printf("%.17g", value)`.
pub fn g17(value: f64) -> String {
    if value.is_nan() {
        return "nan".into();
    }
    if value.is_infinite() {
        return if value < 0.0 { "-inf" } else { "inf" }.into();
    }
    let e = format!("{value:.16e}");
    let (mantissa, exponent) = e.split_once('e').unwrap_or((&e, "0"));
    let exponent: i32 = exponent.parse().unwrap_or(0);
    let (sign, mantissa) = mantissa
        .strip_prefix('-')
        .map_or(("", mantissa), |m| ("-", m));
    let digits: String = mantissa.chars().filter(char::is_ascii_digit).collect();
    if !(-4..17).contains(&exponent) {
        let (first, rest) = digits.split_at(1);
        let rest = rest.trim_end_matches('0');
        let point = if rest.is_empty() { "" } else { "." };
        let esign = if exponent < 0 { '-' } else { '+' };
        return format!("{sign}{first}{point}{rest}e{esign}{:02}", exponent.abs());
    }
    let fixed = if exponent >= 0 {
        let (int, frac) = digits.split_at(exponent as usize + 1);
        format!("{int}.{frac}")
    } else {
        format!("0.{}{digits}", "0".repeat((-exponent - 1) as usize))
    };
    let fixed = fixed.trim_end_matches('0').trim_end_matches('.');
    format!("{sign}{fixed}")
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

fn dump(v: &Value, out: &mut Sha256) -> Result<()> {
    match v {
        Value::Dict(pairs) => {
            let mut sorted: Vec<_> = pairs.iter().collect();
            sorted.sort_by(|a, b| a.0.as_bytes().cmp(b.0.as_bytes()));
            out.update(b"{");
            for (k, v) in sorted {
                write_bytes(out, b's', k.as_bytes());
                out.update(b"=");
                dump(v, out)?;
                out.update(b",");
            }
            out.update(b"}");
        }
        Value::Array(items) => {
            out.update(b"[");
            for item in items {
                dump(item, out)?;
                out.update(b",");
            }
            out.update(b"]");
        }
        Value::Int(i) => out.update(format!("i{i}").as_bytes()),
        Value::Real32(f) => out.update(format!("f{:08x}", f.to_bits()).as_bytes()),
        Value::Real64(d) => out.update(format!("r{:016x}", d.to_bits()).as_bytes()),
        Value::Bool(b) => out.update(if *b { b"T" } else { b"F" }),
        Value::String(s) => write_bytes(out, b's', s.as_bytes()),
        Value::Data(d) => write_bytes(out, b'd', d),
        Value::Date(d) => out.update(format!("t{:016x}", d.to_bits()).as_bytes()),
        Value::Null | Value::Uid(_) => {
            return Err(bad("unsupported property list value in metadata"))
        }
    }
    Ok(())
}

fn write_bytes(out: &mut Sha256, marker: u8, bytes: &[u8]) {
    out.update(&[marker]);
    out.update(format!("{}:", bytes.len()).as_bytes());
    out.update(bytes);
}

fn join<T: std::fmt::Display>(v: &[T]) -> String {
    v.iter().map(T::to_string).collect::<Vec<_>>().join(",")
}

fn mask(m: &Mask) -> String {
    match m {
        Mask::Absent => "absent".into(),
        Mask::Empty => "empty".into(),
        Mask::Bytes(b) => sha256_hex(b),
    }
}

/// Hashes of voxel buffers already printed, by address: snapshots that share
/// one buffer hash it once.
type Hashes = HashMap<*const u8, String>;

fn snapshot_lines(out: &mut String, i: usize, s: &Snapshot, hashes: &mut Hashes) {
    let _ = writeln!(
        out,
        "snapshot {i} session {} chunk {} type {}",
        s.session, s.chunk, s.snapshot_type
    );
    let _ = match &s.voxels {
        Voxels::Absent => writeln!(out, "voxels absent"),
        Voxels::Empty { first } => writeln!(out, "voxels empty first {first}"),
        Voxels::Span { first, bytes } => writeln!(
            out,
            "voxels first {first} count {} {}",
            bytes.len() / 2,
            hashes
                .entry(bytes.as_ptr())
                .or_insert_with(|| sha256_hex(bytes))
        ),
    };
    let t = &s.stats;
    let region = t.extent_region.map_or("none".into(), |r| {
        format!("{} {} {}", join(&r.min), join(&r.max), u8::from(r.flat))
    });
    let optional = |v: Option<[i64; 3]>| v.map_or("none".into(), |v| join(&v));
    let _ = writeln!(
        out,
        "stats count {} scount {} order {} min {} max {} smin {} smax {} emin {} emax {} region {region} psum {} ecnt {} spsum {}",
        t.count,
        t.selected_count,
        t.extent_order,
        join(&t.min),
        join(&t.max),
        join(&t.selected_min),
        join(&t.selected_max),
        join(&t.extent_min),
        join(&t.extent_max),
        optional(t.position_sum),
        t.extent_count.map_or("none".into(), |c| c.to_string()),
        optional(t.selected_position_sum),
    );
    let _ = if s.occupied == Mask::Absent && s.deselected == Mask::Absent {
        writeln!(out, "masks absent")
    } else {
        writeln!(
            out,
            "masks occupied {} deselected {}",
            mask(&s.occupied),
            mask(&s.deselected)
        )
    };
    let _ = writeln!(
        out,
        "extras {}",
        s.extras.as_deref().map_or("none".into(), hex)
    );
}

/// The `geometry <count> <sha256>` value: sorted `x y z layer colour` lines.
/// Appends `value` in decimal, then `end`.
fn decimal(out: &mut Vec<u8>, value: i64, end: u8) {
    let mut digits = [0u8; 20];
    let mut n = digits.len();
    let mut u = value.unsigned_abs();
    loop {
        n -= 1;
        digits[n] = b'0' + (u % 10) as u8;
        u /= 10;
        if u == 0 {
            break;
        }
    }
    if value < 0 {
        out.push(b'-');
    }
    out.extend_from_slice(&digits[n..]);
    out.push(end);
}

pub fn geometry(contents: &Contents) -> Result<String> {
    let mut sha = Sha256::default();
    let mut lines = Vec::with_capacity((1 << 16) + 128);
    let mut count = 0usize;
    contents.each_voxel(|v| {
        decimal(&mut lines, v.x, b' ');
        decimal(&mut lines, v.y, b' ');
        decimal(&mut lines, v.z, b' ');
        decimal(&mut lines, i64::from(v.layer), b' ');
        decimal(&mut lines, i64::from(v.colour), b'\n');
        count += 1;
        if lines.len() >= 1 << 16 {
            sha.update(&lines);
            lines.clear();
        }
    })?;
    sha.update(&lines);
    Ok(format!("{count} {}", sha.hex()))
}

/// The object summary of interop/vectors/README.md.
pub fn object_summary(bytes: &[u8], kind: Kind) -> Result<String> {
    object_summary_with_max_decoded(bytes, kind, LIMIT)
}

/// Like [`object_summary`], reading a history with
/// [`object::read_history_with_max_decoded`].
pub fn object_summary_with_max_decoded(
    bytes: &[u8],
    kind: Kind,
    max_decoded: usize,
) -> Result<String> {
    let mut out = String::new();
    match kind {
        Kind::Contents => {
            let contents = object::read_contents(bytes)?;
            let mut dumped = Sha256::default();
            dump(&contents.metadata, &mut dumped)?;
            let hash = dumped.hex();
            let _ = writeln!(
                out,
                "kind contents\nmetadata {hash}\nsnapshots {}",
                contents.snapshots.len()
            );
            let mut hashes = Hashes::new();
            for (i, s) in contents.snapshots.iter().enumerate() {
                snapshot_lines(&mut out, i, s, &mut hashes);
            }
            let _ = writeln!(out, "geometry {}", geometry(&contents)?);
        }
        Kind::History => {
            let snapshots = object::read_history_with_max_decoded(bytes, max_decoded)?;
            let _ = writeln!(out, "kind history\nsnapshots {}", snapshots.len());
            let mut hashes = Hashes::new();
            for (i, s) in snapshots.iter().enumerate() {
                snapshot_lines(&mut out, i, s, &mut hashes);
            }
        }
    }
    Ok(out)
}

/// The scene summary of the portable reader contract.
pub fn scene_summary(path: &Path) -> Result<String> {
    scene::Scene::open(path).map(|s| s.summary())
}

#[cfg(test)]
mod tests {
    use super::{decimal, g17};

    #[test]
    fn decimal_matches_display() {
        let mut out = Vec::new();
        for v in [0, 7, -1, 10, -10, 255, 4096, -4096, i64::MAX, i64::MIN] {
            out.clear();
            decimal(&mut out, v, b'\n');
            assert_eq!(out, format!("{v}\n").into_bytes());
        }
    }

    #[test]
    fn matches_c_printf() {
        let cases = [
            (0.0, "0"),
            (-0.0, "-0"),
            (1.0, "1"),
            (24.0, "24"),
            (0.5, "0.5"),
            (0.1, "0.10000000000000001"),
            (0.72, "0.71999999999999997"),
            (1.0 / 3.0, "0.33333333333333331"),
            (-2.5, "-2.5"),
            (1e16, "10000000000000000"),
            (1e17, "1e+17"),
            (123456789012345678.0, "1.2345678901234568e+17"),
            (0.0001, "0.0001"),
            (0.00001, "1.0000000000000001e-05"),
            (1e-300, "1e-300"),
            (5e-324, "4.9406564584124654e-324"),
            (f64::MAX, "1.7976931348623157e+308"),
            (9007199254740993.0, "9007199254740992"),
            (0.3, "0.29999999999999999"),
            (100.0, "100"),
            (1.5e-5, "1.5e-05"),
            (f64::from(0.1f32), "0.10000000149011612"),
            (2.5e-16, "2.5000000000000002e-16"),
            (9.5, "9.5"),
            (0.000123456789, "0.000123456789"),
            (1e15 + 0.3, "1000000000000000.2"),
            (99999999999999999.0, "1e+17"),
            (5e-5, "5.0000000000000002e-05"),
            (0.00009999999999999999, "9.9999999999999991e-05"),
            (f64::NAN, "nan"),
            (f64::NEG_INFINITY, "-inf"),
        ];
        for (v, want) in cases {
            assert_eq!(g17(v), want, "{v:e}");
        }
    }
}
