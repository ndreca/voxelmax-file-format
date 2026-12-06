import os
from pathlib import Path
import subprocess
import sys
import tempfile
from zipfile import ZipFile

root = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(root / "portable/python"), str(root / "examples"), str(root / "interop")]
import vmax_records as vx
from beacon_summary import summarize_files
from make_beacon import make

expected = (root / "interop/vectors/beacon-summary.txt").read_text()
manifest = root / "portable/rust/Cargo.toml"
bridge = Path(sys.argv[1]).resolve(strict=True) if sys.argv[1:] else None
rust_env = dict(os.environ)
if bridge:
    rust_env.update(RUSTFLAGS=f"-L native={bridge.parent}", DYLD_LIBRARY_PATH=str(bridge.parent))


def run(*args, env=None):
    return subprocess.run([str(a) for a in args], cwd=root, check=True, capture_output=True, env=env).stdout


def cargo(example, *args, features=()):
    flags = ["--features", ",".join(features)] if features else []
    return run("cargo", "run", "--quiet", "--locked", "--manifest-path", manifest, *flags,
               "--example", example, "--", *args, env=rust_env)


def portable_metadata(data):
    kind, records = vx.read(data)
    meta, = [r for r in records if r.record_type == vx.META]
    if kind != vx.CONTENTS or meta.codec != vx.RAW:
        raise ValueError("compressed metadata needs the Apple codec")
    return meta.stored


def framing(data):
    kind, records = vx.read(data)
    return "".join(f"kind={kind} record={r.record_type} codec={r.codec} stored={len(r.stored)}\n" for r in records)


def check(label, read, metadata):
    actual = summarize_files(read, metadata)
    if actual != expected:
        raise AssertionError(f"{label}: summary differs\n{actual}")
    print(f"{label}: matches beacon-summary.txt")


def directory(path):
    return lambda name: (path / name).read_bytes()


def archive(path):
    with ZipFile(path) as z:
        files = {n.split("/", 1)[1]: z.read(n) for n in z.namelist() if not n.endswith("/")}
    return files.__getitem__


compact_dir = root / "Samples/Beacon.vmax"
compact_zip = archive(root / "Samples/Beacon-compact.vmax.zip")
original_zip = archive(root / "Samples/Beacon.vmax.zip")
check("Python, Beacon compact directory", directory(compact_dir), portable_metadata)
check("Python, Beacon-compact.vmax.zip", compact_zip, portable_metadata)
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    inspect, rewrite = tmp / "inspect", tmp / "rewrite"
    for source, exe in (("portable/c/inspect.c", inspect), ("interop/rewrite.c", rewrite)):
        run("cc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-pedantic", source, "-o", exe)
    original = tmp / "original.vmaxb"
    original.write_bytes(original_zip("contents.vmaxb"))
    truncated = tmp / "truncated.vmaxb"
    truncated.write_bytes((compact_dir / "contents.vmaxb").read_bytes()[:6])
    lone_index = tmp / "lone-index.vmaxb"
    lone_index.write_bytes(bytes.fromhex("5658431a82616263c3455957"))
    for path, hinted in ((original, True), (truncated, False), (lone_index, False)):
        for reader, cmd in (("C", [inspect]), ("Rust", ["cargo", "run", "--quiet", "--locked", "--manifest-path",
                                                        manifest, "--example", "inspect", "--"])):
            result = subprocess.run([str(a) for a in cmd + [path]], cwd=root, capture_output=True, text=True)
            if result.returncode == 0 or result.stdout or ("codec" in result.stderr.lower()) != hinted:
                raise AssertionError(f"{reader} on {path.name}: {result.returncode} {result.stderr!r}")
        try:
            vx.read(path.read_bytes())
        except ValueError as error:
            if ("Codec" in str(error)) != hinted:
                raise AssertionError(f"Python on {path.name}: {error}")
        else:
            raise AssertionError(f"Python accepted {path.name}")
    print("C, Rust and Python decline original Beacon contents with a pointer to the Apple codec, and reject truncated files and a lone index")
    generated = tmp / "Generated.vmax"
    make(generated)
    check("Python generator output", directory(generated), portable_metadata)
    source = compact_dir / "contents.vmaxb"
    outputs = {"Python": vx.write(*vx.read(source.read_bytes())),
               "C": run(rewrite, source),
               "Rust": cargo("rewrite", source)}
    for writer, data in outputs.items():
        if data != source.read_bytes():
            raise AssertionError(f"{writer} rewrite changed the bytes")
        written = tmp / f"{writer}.vmaxb"
        written.write_bytes(data)
        readers = {"Python": framing(data), "C": run(inspect, written).decode(),
                   "Rust": cargo("inspect", written).decode()}
        if len(set(readers.values())) != 1:
            raise AssertionError(f"{writer} output read differently: {readers}")
        files = {"contents.vmaxb": data}
        check(f"{writer} writer, read back by C, Rust and Python",
              lambda name: files.get(name) or directory(compact_dir)(name), portable_metadata)

    if bridge:
        from vmax_object import ObjectCodec
        codec = ObjectCodec(bridge)
        run("cc", "-std=c99", "-Wall", "-Wextra", "-Werror", "interop/object_plist.c", f"-L{bridge.parent}",
            "-lVXSceneBridge", f"-Wl,-rpath,{bridge.parent}", "-o", tmp / "object_plist")
        to_plist = lambda data: codec.convert(data, "contents", "plist")
        check("Swift codec, Beacon.vmax.zip (original)", original_zip, to_plist)
        check("Swift codec, Beacon-compact.vmax.zip", compact_zip, to_plist)
        swift_compact = codec.convert(original_zip("contents.vmaxb"), "contents", "compact")
        swift_original = codec.convert(compact_zip("contents.vmaxb"), "contents", "original")
        for label, data in (("original", original_zip("contents.vmaxb")), ("compact", compact_zip("contents.vmaxb")),
                            ("Swift-written compact", swift_compact), ("Swift-written original", swift_original)):
            path = tmp / "object.vmaxb"
            path.write_bytes(data)
            plists = {"Python": to_plist(data), "C": run(tmp / "object_plist", "contents", path),
                      "Rust": cargo("plist", "contents", path, features=["apple-codec"])}
            if len(set(plists.values())) != 1:
                raise AssertionError(f"{label}: bridge callers disagree")
            check(f"C, Rust and Python through the Swift codec, {label}", lambda n: data if n == "contents.vmaxb"
                  else compact_zip(n), lambda d, p=plists["C"]: p)
        written = tmp / "swift.vmaxb"
        written.write_bytes(swift_compact)
        readers = {"Python": framing(swift_compact), "C": run(inspect, written).decode(),
                   "Rust": cargo("inspect", written).decode()}
        if len(set(readers.values())) != 1:
            raise AssertionError(f"Swift-written compact file read differently: {readers}")
        print("Swift-written compact Beacon: identical framing in C, Rust and Python:", readers["C"].strip())
    else:
        print("Original encoding skipped: pass the VXSceneBridge library path to decode it")
