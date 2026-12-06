use std::{env, fs, io};
fn main() -> io::Result<()> {
    let path = env::args_os()
        .nth(1)
        .ok_or_else(|| io::Error::other("usage: inspect OBJECT_FILE"))?;
    let bytes = fs::read(path)?;
    let file = vmax_records::read(&bytes)?;
    for r in &file.records {
        println!(
            "kind={} record={} codec={} stored={}",
            file.kind,
            r.record_type,
            r.codec,
            r.stored.len()
        );
    }
    Ok(())
}
