#[cfg(all(feature = "apple-codec", target_vendor = "apple"))]
fn main() -> std::io::Result<()> {
    use std::{
        env, fs,
        io::{self, Write},
    };
    use vmax_records::apple::{convert, Encoding, Kind};
    let mut args = env::args_os().skip(1);
    let usage = || io::Error::other("usage: plist (contents|history) OBJECT_FILE");
    let kind = match args.next().ok_or_else(usage)?.to_str() {
        Some("contents") => Kind::Contents,
        Some("history") => Kind::History,
        _ => return Err(usage()),
    };
    let path = args.next().ok_or_else(usage)?;
    io::stdout().write_all(&convert(&fs::read(path)?, kind, Encoding::BinaryPlist)?)
}

#[cfg(not(all(feature = "apple-codec", target_vendor = "apple")))]
fn main() {
    eprintln!(
        "This example requires the apple-codec feature and libVXSceneBridge on an Apple platform."
    );
    std::process::exit(2);
}
