use std::fs::{self, OpenOptions};
use std::io::{self, Write};
use std::path::Path;
use std::process::ExitCode;
use vmax_records::{convert, convert_scene, Encoding, Kind};

const USAGE: &str = "usage: vmax_convert convert (contents|history) (compact|original|plist) IN NEW_OUT\n       vmax_convert convert-scene (compact|original) IN_DIR NEW_OUT_DIR\n";

fn encoding(name: &str) -> Option<Encoding> {
    match name {
        "compact" => Some(Encoding::Compact),
        "original" => Some(Encoding::Original),
        "plist" => Some(Encoding::Plist),
        _ => None,
    }
}

fn convert_file(kind: Kind, encoding: Encoding, input: &str, output: &str) -> io::Result<()> {
    let bytes = convert(&fs::read(input)?, kind, encoding)?;
    let output = Path::new(output);
    let name = output
        .file_name()
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "output has no name"))?;
    let temp = output.with_file_name(format!(
        ".{}.{}.tmp",
        name.to_string_lossy(),
        std::process::id()
    ));
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&temp)?;
    let written = file
        .write_all(&bytes)
        .and_then(|()| file.sync_all())
        .and_then(|()| fs::hard_link(&temp, output));
    drop(file);
    let _ = fs::remove_file(&temp);
    written
}

#[cfg(any(target_os = "linux", target_os = "macos"))]
fn ignore_file_size_signal() {
    extern "C" {
        fn signal(signum: i32, handler: usize) -> usize;
    }
    unsafe {
        signal(25, 1);
    }
}

#[cfg(not(any(target_os = "linux", target_os = "macos")))]
fn ignore_file_size_signal() {}

fn main() -> ExitCode {
    ignore_file_size_signal();
    let args: Vec<String> = std::env::args().skip(1).collect();
    let args: Vec<&str> = args.iter().map(String::as_str).collect();
    let result = match args[..] {
        ["convert", kind, target, input, output] => {
            let kind = match kind {
                "contents" => Some(Kind::Contents),
                "history" => Some(Kind::History),
                _ => None,
            };
            match (kind, encoding(target)) {
                (Some(kind), Some(e)) => convert_file(kind, e, input, output),
                _ => {
                    eprint!("{USAGE}");
                    return ExitCode::from(2);
                }
            }
        }
        ["convert-scene", target @ ("compact" | "original"), input, output] => convert_scene(
            Path::new(input),
            Path::new(output),
            encoding(target).unwrap_or(Encoding::Compact),
        ),
        _ => {
            eprint!("{USAGE}");
            return ExitCode::from(2);
        }
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            let _ = writeln!(io::stderr(), "{}: {e}", args[args.len() - 2]);
            ExitCode::FAILURE
        }
    }
}
