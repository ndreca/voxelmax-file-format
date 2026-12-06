#[cfg(all(feature = "apple-codec", target_vendor = "apple"))]
fn main() -> std::io::Result<()> {
    use std::{
        env, fs,
        io::{self, Write},
    };
    use vmax_records::apple::{convert, Encoding, Kind};
    let path = env::args_os()
        .nth(1)
        .ok_or_else(|| io::Error::other("usage: decode HISTORY_FILE"))?;
    io::stdout().write_all(&convert(
        &fs::read(path)?,
        Kind::History,
        Encoding::BinaryPlist,
    )?)
}

#[cfg(not(all(feature = "apple-codec", target_vendor = "apple")))]
fn main() {
    eprintln!(
        "This example requires the apple-codec feature and libVXSceneBridge on an Apple platform."
    );
    std::process::exit(2);
}
