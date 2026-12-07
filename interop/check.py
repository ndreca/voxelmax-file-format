"""Exercise each portable implementation on files under Samples/ and Swift vectors."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "portable/python"))
from vmax_records import read, write

def run(*args, **kwargs):
    return subprocess.run(args, cwd=root, check=True, **kwargs)

with tempfile.TemporaryDirectory() as tmp:
    inspect = Path(tmp) / "inspect"
    ctest = Path(tmp) / "test"
    run("cc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-pedantic", "portable/c/inspect.c", "-o", inspect)
    run("cc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-pedantic", "portable/c/test.c", "-o", ctest)
    run(ctest)
    run(sys.executable, "interop/test_portable.py")
    manifest = root / "portable/rust/Cargo.toml"
    run("cargo", "test", "--locked", "--manifest-path", manifest)
    summary = ["cargo", "run", "--quiet", "--locked", "--manifest-path", manifest, "--example", "vmax_summary", "--"]
    run(sys.executable, "-I", "interop/vectors.py", *summary)
    run(sys.executable, "-I", "interop/hostile.py", *summary)
    run("cargo", "build", "--locked", "--manifest-path", manifest, "--example", "inspect")
    for file in [root / "Samples/Beacon.vmax/contents.vmaxb", *sorted((root/"interop/vectors").glob("*.compact*.vmax*")), root / "interop/vectors/one-voxel.vmaxhvsb"]:
        data = file.read_bytes()
        kind, records = read(data)
        if write(kind, records) != data:
            raise ValueError(f"{file.name}: noncanonical round trip")
        expected = "".join(f"kind={kind} record={r.record_type} codec={r.codec} stored={len(r.stored)}\n" for r in records)
        for cmd in ([inspect], ["cargo","run","--quiet","--locked","--manifest-path",manifest,"--example","inspect","--"]):
            if run(*cmd, file, capture_output=True, text=True).stdout != expected:
                raise ValueError(f"{file.name}: {cmd[0]} disagrees with Python")
        print(file.name, "matches in all three languages")
