use std::io::{self, Write};
use std::path::Path;
use std::{env, fs, process};
use vmax_records::{summary, Kind};

fn run(args: &[String]) -> io::Result<String> {
    let usage = || {
        io::Error::other("usage: vmax_summary (contents|history) FILE | vmax_summary scene PATH")
    };
    match args {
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
