use std::collections::HashSet;
use std::io::{self, Write};
use std::path::Path;
use std::sync::Arc;
use std::{env, fs, process};
use vmax_records::object::Voxels;
use vmax_records::scene::{ObjectContents, Scene};
use vmax_records::{read_contents, read_history, summary, Kind, Snapshot};

/// x, y and z of each Morton index: axis bit b sits at bit 3b + axis.
fn axes() -> Vec<[u64; 3]> {
    (0..32768u64)
        .map(|m| {
            let mut a = [0; 3];
            for b in 0..5 {
                for (k, v) in a.iter_mut().enumerate() {
                    *v |= ((m >> (3 * b + k)) & 1) << b;
                }
            }
            a
        })
        .collect()
}

/// The `read` mode's line, as vmax-object prints it: the snapshots, the voxel pairs they decode to, and a walk of
/// every pair with a colour, summing x << 36 | y << 26 | z << 16 | layer << 8 | colour modulo 2^64.
fn read_line<'a>(snapshots: impl Iterator<Item = &'a Snapshot>) -> String {
    let axes = axes();
    let (mut count, mut voxels, mut occupied, mut sum) = (0u64, 0u64, 0u64, 0u64);
    for s in snapshots {
        count += 1;
        if let Voxels::Span { first, bytes } = &s.voxels {
            voxels += bytes.len() as u64 / 2;
            let c = axes[s.chunk as usize];
            for (i, pair) in bytes.as_chunks::<2>().0.iter().enumerate() {
                if pair[1] != 0 {
                    let p = axes[usize::from(*first) + i];
                    let (x, y, z) = (32 * c[0] + p[0], 32 * c[1] + p[1], 32 * c[2] + p[2]);
                    let key =
                        x << 36 | y << 26 | z << 16 | u64::from(pair[0]) << 8 | u64::from(pair[1]);
                    sum = sum.wrapping_add(key);
                    occupied += 1;
                }
            }
        }
    }
    format!("snapshots {count} voxels {voxels} occupied {occupied} sum {sum}\n")
}

fn read(command: &str, path: &str) -> io::Result<String> {
    match command {
        "contents" => Ok(read_line(read_contents(&fs::read(path)?)?.snapshots.iter())),
        "history" => Ok(read_line(read_history(&fs::read(path)?)?.iter())),
        "scene" => {
            let scene = Scene::open(Path::new(path))?;
            let mut seen = HashSet::new();
            let files: Vec<_> = scene
                .objects
                .iter()
                .filter(|o| seen.insert(Arc::as_ptr(&o.contents)))
                .filter_map(|o| match &*o.contents {
                    ObjectContents::Voxels(c) => Some(c),
                    _ => None,
                })
                .collect();
            Ok(read_line(files.iter().flat_map(|c| c.snapshots.iter())))
        }
        _ => Err(io::Error::other("unknown command")),
    }
}

fn run(args: &[String]) -> io::Result<String> {
    let usage = || {
        io::Error::other(
            "usage: vmax_summary [read] (contents|history) FILE | vmax_summary [read] scene PATH",
        )
    };
    match args {
        [mode, command, path] if mode == "read" => read(command, path),
        [command, path] => match command.as_str() {
            "contents" => summary::object_summary(&fs::read(path)?, Kind::Contents),
            "history" => summary::object_summary(&fs::read(path)?, Kind::History),
            "scene" => summary::scene_summary(Path::new(path)),
            _ => Err(usage()),
        },
        _ => Err(usage()),
    }
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    match run(&args) {
        Ok(text) if io::stdout().write_all(text.as_bytes()).is_ok() => {}
        Ok(_) => process::exit(1),
        Err(e) => {
            eprintln!("vmax_summary: {e}");
            process::exit(1);
        }
    }
}
