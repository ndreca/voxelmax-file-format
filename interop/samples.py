import json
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
    objects = json.loads(read("scene.json"))["objects"]
    if any("n" not in o or "name" in o for o in objects):
        raise AssertionError(f"{label}: an object name must use the key n, as Voxel Max reads it")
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
    inspect, rewrite, ctest = tmp / "inspect", tmp / "rewrite", tmp / "test"
    sanitize = ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    for source, exe in (("portable/c/inspect.c", inspect), ("interop/rewrite.c", rewrite), ("portable/c/test.c", ctest)):
        run("cc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-pedantic", *sanitize, source, "-o", exe)
    run(ctest)
    run("cargo", "build", "--quiet", "--locked", "--manifest-path", manifest, "--examples", "--target-dir", tmp / "rust")
    rust_inspect, rust_rewrite = tmp / "rust/debug/examples/inspect", tmp / "rust/debug/examples/rewrite"

    def declines(label, cmd, path, hinted):
        result = subprocess.run([str(a) for a in cmd + [path]], cwd=root, capture_output=True)
        stderr = result.stderr.decode(errors="replace")
        if (result.returncode != 1 or result.stdout or "Sanitizer" in stderr
                or (hinted is not None and ("codec" in stderr.lower()) != hinted)):
            raise AssertionError(f"{label} on {path.name}: {result.returncode} {stderr!r}")

    def python_declines(label, action, path, hinted):
        try:
            action(path.read_bytes())
        except ValueError as error:
            if hinted is not None and ("Codec" in str(error)) != hinted:
                raise AssertionError(f"{label} on {path.name}: {error}")
        else:
            raise AssertionError(f"{label} accepted {path.name}")

    beacon = (compact_dir / "contents.vmaxb").read_bytes()
    bad = {"original.vmaxb": (original_zip("contents.vmaxb"), True), "empty.vmaxb": (b"", None),
           "two-bytes.vmaxb": (beacon[:2], None), "six-bytes.vmaxb": (beacon[:6], False),
           "eight-bytes.vmaxb": (beacon[:8], False),
           "lone-index.vmaxb": (bytes.fromhex("5658431a82616263c3455957"), False)}
    for name, (data, hinted) in bad.items():
        path = tmp / name
        path.write_bytes(data)
        for label, cmd in (("C inspect", [inspect]), ("Rust inspect", [rust_inspect]),
                           ("C rewrite", [rewrite]), ("Rust rewrite", [rust_rewrite])):
            declines(label, cmd, path, hinted)
        python_declines("Python read", vx.read, path, hinted)
        python_declines("Python rewrite", lambda d: vx.write(*vx.read(d)), path, hinted)
    print("Readers and rewriters in C, Rust and Python reject the original encoding, short files and a lone index;"
          " C runs under AddressSanitizer and UndefinedBehaviorSanitizer")

    generated = tmp / "Generated.vmax"
    make(generated)
    check("Python generator output", directory(generated), portable_metadata)
    source = compact_dir / "contents.vmaxb"
    outputs = {"Python": vx.write(*vx.read(beacon)), "C": run(rewrite, source), "Rust": run(rust_rewrite, source)}
    for writer, data in outputs.items():
        if data != beacon:
            raise AssertionError(f"{writer} rewrite changed the bytes")
        written = tmp / f"{writer}.vmaxb"
        written.write_bytes(data)
        readers = {"Python": framing(data), "C": run(inspect, written).decode(), "Rust": run(rust_inspect, written).decode()}
        if len(set(readers.values())) != 1:
            raise AssertionError(f"{writer} output read differently: {readers}")
        files = {"contents.vmaxb": data}
        check(f"{writer} rewrite is byte-identical, C, Rust and Python list the same records, and Python decodes it",
              lambda name: files.get(name) or directory(compact_dir)(name), portable_metadata)

    if bridge:
        from vmax_object import ObjectCodec
        codec = ObjectCodec(bridge)
        run("cc", "-std=c99", "-Wall", "-Wextra", "-Werror", "interop/object_plist.c", f"-L{bridge.parent}",
            "-lVXSceneBridge", f"-Wl,-rpath,{bridge.parent}", "-o", tmp / "object_plist")
        to_plist = lambda data: codec.convert(data, "contents", "plist")
        check("Swift codec expands Beacon.vmax.zip (original) and Python decodes the plist", original_zip, to_plist)
        check("Swift codec expands Beacon-compact.vmax.zip and Python decodes the plist", compact_zip, to_plist)
        swift_compact = codec.convert(original_zip("contents.vmaxb"), "contents", "compact")
        swift_original = codec.convert(compact_zip("contents.vmaxb"), "contents", "original")
        for label, data in (("original", original_zip("contents.vmaxb")), ("compact", compact_zip("contents.vmaxb")),
                            ("Swift-written compact", swift_compact), ("Swift-written original", swift_original)):
            path = tmp / "object.vmaxb"
            path.write_bytes(data)
            plists = {"Python": to_plist(data), "C": run(tmp / "object_plist", "contents", path),
                      "Rust": cargo("plist", "contents", path, features=["apple-codec"])}
            if len(set(plists.values())) != 1:
                raise AssertionError(f"{label}: bridge wrappers disagree")
            check(f"C, Rust and Python wrappers return the same Swift codec plist and Python decodes it, {label}",
                  lambda n: data if n == "contents.vmaxb" else compact_zip(n), lambda d, p=plists["C"]: p)
        written = tmp / "swift.vmaxb"
        written.write_bytes(swift_compact)
        readers = {"Python": framing(swift_compact), "C": run(inspect, written).decode(),
                   "Rust": run(rust_inspect, written).decode()}
        if len(set(readers.values())) != 1:
            raise AssertionError(f"Swift-written compact file read differently: {readers}")
        print("Swift-written compact Beacon: C, Rust and Python list the same records:", readers["C"].strip())
    else:
        print("Original encoding skipped: pass the VXSceneBridge library path to decode it")
