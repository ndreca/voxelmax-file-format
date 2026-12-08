use std::fs;
use std::path::{Path, PathBuf};
use vmax_records::object::Voxels;
use vmax_records::summary::{object_summary, scene_summary};
use vmax_records::{
    convert, convert_scene, read_contents, read_history, Encoding, Kind, Scene, Snapshot,
};

fn repository() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
}

fn manifest(directory: &str) -> Vec<(PathBuf, String, String)> {
    let root = repository().join(directory);
    fs::read_to_string(root.join("manifest.txt"))
        .unwrap()
        .lines()
        .filter(|l| !l.is_empty() && !l.starts_with('#'))
        .map(|l| {
            let f: Vec<&str> = l.split_whitespace().collect();
            (root.join(f[0]), f[1].to_owned(), f[2].to_owned())
        })
        .collect()
}

fn summary(path: &Path, kind: &str) -> std::io::Result<String> {
    match kind {
        "scene" => scene_summary(path),
        "contents" => object_summary(&fs::read(path)?, Kind::Contents),
        _ => object_summary(&fs::read(path)?, Kind::History),
    }
}

#[test]
fn vectors_match_their_summaries() {
    for (directory, expected_directory) in [
        ("interop/vectors", "interop/vectors/expected"),
        ("interop/vectors/scenes", "interop/vectors/scenes"),
        ("interop/vectors/limits", "interop/vectors/limits"),
    ] {
        for (path, kind, expected) in manifest(directory) {
            let got = summary(&path, &kind);
            if expected == "error" {
                assert!(got.is_err(), "{} decoded", path.display());
            } else {
                let want = fs::read_to_string(repository().join(expected_directory).join(expected))
                    .unwrap();
                assert_eq!(got.unwrap(), want, "{}", path.display());
            }
        }
    }
}

fn mutants(bytes: &[u8], mut each: impl FnMut(&[u8])) {
    let step = (bytes.len() / 128).max(1);
    for n in (0..bytes.len())
        .step_by(step)
        .chain(bytes.len().saturating_sub(16)..bytes.len())
    {
        each(&bytes[..n]);
    }
    let mut seed = bytes.len() as u64 | 1;
    let mut flipped = bytes.to_vec();
    for _ in 0..256.min(8 * bytes.len()) {
        seed = seed
            .wrapping_mul(6364136223846793005)
            .wrapping_add(1442695040888963407);
        let bit = (seed >> 33) as usize % (8 * bytes.len());
        flipped[bit / 8] ^= 1 << (bit % 8);
        each(&flipped);
        flipped[bit / 8] ^= 1 << (bit % 8);
    }
}

#[test]
fn damaged_vectors_never_panic() {
    for (path, _, _) in manifest("interop/vectors") {
        mutants(&fs::read(path).unwrap(), |b| {
            let _ = object_summary(b, Kind::Contents);
            let _ = object_summary(b, Kind::History);
        });
    }
}

#[test]
fn damaged_scene_archives_never_panic() {
    for name in ["Beacon.vmax.zip", "Beacon-compact.vmax.zip"] {
        mutants(
            &fs::read(repository().join("Samples").join(name)).unwrap(),
            |b| {
                let _ = Scene::from_zip(b.to_vec()).map(|s| s.summary());
            },
        );
    }
}

fn snapshots(bytes: &[u8], kind: Kind) -> Vec<Snapshot> {
    let mut list = match kind {
        Kind::Contents => read_contents(bytes).unwrap().snapshots,
        Kind::History => read_history(bytes).unwrap(),
    };
    for s in &mut list {
        s.extras = None;
        if let Voxels::Empty { .. } = s.voxels {
            s.voxels = Voxels::Absent;
        }
    }
    list
}

#[test]
fn conversions_keep_snapshots_and_round_trip() {
    let encodings = [Encoding::Compact, Encoding::Original, Encoding::Plist];
    let mut refused = 0;
    for (path, kind, expected) in manifest("interop/vectors") {
        let kind = match kind.as_str() {
            "contents" => Kind::Contents,
            "history" => Kind::History,
            _ => continue,
        };
        if expected == "error" {
            continue;
        }
        let source = fs::read(&path).unwrap();
        let before = snapshots(&source, kind);
        for a in encodings {
            let Ok(first) = convert(&source, kind, a) else {
                refused += 1;
                continue;
            };
            assert_eq!(snapshots(&first, kind), before, "{} {a:?}", path.display());
            let input_kept = a == Encoding::Compact && source.starts_with(b"VXC\x1a");
            for b in encodings {
                let Ok(there) = convert(&first, kind, b) else {
                    assert!(input_kept, "{} {a:?} {b:?}", path.display());
                    continue;
                };
                let back = convert(&there, kind, a).unwrap();
                let again = convert(&convert(&back, kind, b).unwrap(), kind, a).unwrap();
                assert_eq!(again, back, "{} {a:?} {b:?}", path.display());
                if !input_kept {
                    assert_eq!(back, first, "{} {a:?} {b:?}", path.display());
                }
            }
        }
    }
    assert_eq!(refused, 8);
}

fn files(directory: &Path) -> Vec<(String, Vec<u8>)> {
    let mut list: Vec<(String, Vec<u8>)> = fs::read_dir(directory)
        .unwrap()
        .map(|e| {
            let e = e.unwrap();
            (
                e.file_name().into_string().unwrap(),
                fs::read(e.path()).unwrap(),
            )
        })
        .collect();
    list.sort();
    list
}

#[test]
fn scenes_convert_both_ways_and_refuse_without_leaving_output() {
    let work = std::env::temp_dir().join(format!("vmax-convert-scene-{}", std::process::id()));
    let _ = fs::remove_dir_all(&work);
    fs::create_dir(&work).unwrap();
    let source = repository().join("Samples/Beacon.vmax");
    let (original, compact) = (work.join("original.vmax"), work.join("compact.vmax"));
    convert_scene(&source, &original, Encoding::Original).unwrap();
    convert_scene(&original, &compact, Encoding::Compact).unwrap();
    let (before, after) = (files(&source), files(&compact));
    assert_eq!(before.len(), after.len());
    for ((name, a), (other, b)) in before.iter().zip(&after) {
        assert_eq!(name, other);
        if name == "scene.json" {
            let text = String::from_utf8(a.clone()).unwrap();
            let lowered = text.replacen("\"v\": 6", "\"v\": 5", 1);
            assert_eq!(fs::read_to_string(original.join(name)).unwrap(), lowered);
            assert_eq!(b, a);
        } else if name.ends_with(".vmaxb") {
            let kept = object_summary(a, Kind::Contents).unwrap();
            assert_eq!(object_summary(b, Kind::Contents).unwrap(), kept);
            assert!(!fs::read(original.join(name))
                .unwrap()
                .starts_with(b"VXC\x1a"));
        } else {
            assert_eq!(a, b, "{name}");
        }
    }
    assert!(convert_scene(&source, &compact, Encoding::Compact).is_err());
    let old = repository().join("interop/vectors/scenes/v2.vmax");
    assert!(convert_scene(&old, &work.join("v2.vmax"), Encoding::Compact).is_err());
    let mixed = repository().join("interop/vectors/scenes/features.vmax");
    assert!(convert_scene(&mixed, &work.join("features.vmax"), Encoding::Original).is_err());
    let left: Vec<_> = fs::read_dir(&work)
        .unwrap()
        .map(|e| e.unwrap().file_name())
        .collect();
    assert_eq!(left.len(), 2, "{left:?}");
    fs::remove_dir_all(&work).unwrap();
}

#[cfg(unix)]
#[test]
fn scenes_follow_links_to_files_and_refuse_other_special_files() {
    let work = std::env::temp_dir().join(format!("vmax-special-scene-{}", std::process::id()));
    let _ = fs::remove_dir_all(&work);
    fs::create_dir(&work).unwrap();
    let source = repository().join("Samples/Beacon.vmax");
    let plain = work.join("plain.vmax");
    convert_scene(&source, &plain, Encoding::Original).unwrap();
    let outside = work.join("outside");
    fs::create_dir(&outside).unwrap();
    for (name, bytes) in files(&source) {
        fs::write(outside.join(name), bytes).unwrap();
    }
    let link = |to: &Path, at: &Path| std::os::unix::fs::symlink(to, at).unwrap();
    for name in ["scene.json", "contents.vmaxb", "palette.png"] {
        for case in [
            "pipe",
            "device",
            "dangling",
            "folder link",
            "folder",
            "file link",
        ] {
            if case == "folder" && name == "palette.png" {
                continue;
            }
            let scene = work.join("in.vmax");
            fs::create_dir(&scene).unwrap();
            for (file, bytes) in files(&source) {
                fs::write(scene.join(file), bytes).unwrap();
            }
            fs::remove_file(scene.join(name)).unwrap();
            let at = scene.join(name);
            match case {
                "pipe" => {
                    let made = std::process::Command::new("mkfifo").arg(&at).status();
                    assert!(made.unwrap().success());
                }
                "device" => link(Path::new("/dev/zero"), &at),
                "dangling" => link(&work.join("nowhere"), &at),
                "folder link" => link(&outside, &at),
                "folder" => fs::create_dir(&at).unwrap(),
                _ => link(&outside.join(name), &at),
            }
            let out = work.join("out.vmax");
            let started = std::time::Instant::now();
            let result = convert_scene(&scene, &out, Encoding::Original);
            assert!(started.elapsed().as_secs() < 5, "{name} {case}");
            fs::remove_dir_all(&scene).unwrap();
            if case == "file link" {
                result.unwrap();
                assert_eq!(files(&out), files(&plain), "{name}");
                assert!(fs::symlink_metadata(out.join(name)).unwrap().is_file());
                fs::remove_dir_all(&out).unwrap();
            } else {
                let error = result.unwrap_err().to_string();
                assert_eq!(error, format!("{name} is not a regular file"), "{case}");
            }
            let mut left: Vec<_> = fs::read_dir(&work)
                .unwrap()
                .map(|e| e.unwrap().file_name())
                .collect();
            left.sort();
            assert_eq!(left, ["outside", "plain.vmax"], "{name} {case}");
        }
    }
    fs::remove_dir_all(&work).unwrap();
}

#[test]
fn scene_file_names_match_exactly() {
    let work = std::env::temp_dir().join(format!("vmax-names-{}", std::process::id()));
    let _ = fs::remove_dir_all(&work);
    fs::create_dir(&work).unwrap();
    for entry in fs::read_dir(repository().join("Samples/Beacon.vmax")).unwrap() {
        let entry = entry.unwrap();
        let name = entry.file_name().into_string().unwrap();
        let name = if name == "contents.vmaxb" {
            "Contents.vmaxb".to_owned()
        } else {
            name
        };
        fs::copy(entry.path(), work.join(name)).unwrap();
    }
    let summary = Scene::open(&work).unwrap().summary();
    fs::remove_dir_all(&work).unwrap();
    assert!(summary.contains("object 0 contents missing\n"), "{summary}");
}

#[cfg(unix)]
#[test]
fn scenes_with_an_unreadable_folder_are_refused() {
    use std::os::unix::fs::PermissionsExt;
    let work = std::env::temp_dir().join(format!("vmax-unreadable-{}", std::process::id()));
    let _ = fs::remove_dir_all(&work);
    fs::create_dir(&work).unwrap();
    let scene = work.join("in.vmax");
    fs::create_dir(&scene).unwrap();
    for (file, bytes) in files(&repository().join("Samples/Beacon.vmax")) {
        fs::write(scene.join(file), bytes).unwrap();
    }
    let folder = scene.join("extra");
    fs::create_dir(&folder).unwrap();
    fs::write(folder.join("notes.txt"), b"kept").unwrap();
    fs::set_permissions(&folder, fs::Permissions::from_mode(0o000)).unwrap();
    let readable = fs::read_dir(&folder).is_ok();
    let result = convert_scene(&scene, &work.join("out.vmax"), Encoding::Original);
    fs::set_permissions(&folder, fs::Permissions::from_mode(0o755)).unwrap();
    let left: Vec<_> = fs::read_dir(&work)
        .unwrap()
        .map(|e| e.unwrap().file_name())
        .collect();
    fs::remove_dir_all(&work).unwrap();
    if !readable {
        assert!(result.is_err());
        assert_eq!(left, ["in.vmax"]);
    }
}
