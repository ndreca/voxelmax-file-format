use std::{
    env, fs,
    io::{self, Write},
};
fn main() -> io::Result<()> {
    let path = env::args_os()
        .nth(1)
        .ok_or_else(|| io::Error::other("usage: rewrite OBJECT_FILE"))?;
    let bytes = fs::read(path)?;
    io::stdout().write_all(&vmax_records::write(&vmax_records::read(&bytes)?)?)
}
