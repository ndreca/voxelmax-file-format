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
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(output)?;
    file.write_all(&bytes).inspect_err(|_| {
        let _ = fs::remove_file(output);
    })
}

fn main() -> ExitCode {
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
            eprintln!("{}: {e}", args[args.len() - 2]);
            ExitCode::FAILURE
        }
    }
}
