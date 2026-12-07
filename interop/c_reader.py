"""Build the C reader (portable/c/vmax.h) and check it against every vector, the Beacon scenes and hostile inputs.

Usage: python3 -I interop/c_reader.py [CC]
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
cc = sys.argv[1] if len(sys.argv) > 1 else "cc"
strict = ["-std=c99", "-Wall", "-Wextra", "-Werror", "-pedantic"]
sanitize = ["-g", "-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]

def run(*args):
    subprocess.run([str(a) for a in args], cwd=root, check=True)

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    header = tmp / "header.c"
    header.write_text('#include "vmax.h"\n#define VMAX_IMPLEMENTATION\n#include "vmax.h"\n')
    run(cc, *strict, "-I", "portable/c", "-c", header, "-o", tmp / "header.o")
    for name, flags in (("vmax_summary", ["-O2"]), ("vmax_summary_sanitized", sanitize)):
        run(cc, *strict, *flags, "portable/c/vmax_summary.c", "-o", tmp / name)
        run(sys.executable, "-I", "interop/vectors.py", tmp / name)
        run(sys.executable, "-I", "interop/hostile.py", tmp / name)
    run(cc, *strict, *sanitize, "portable/c/reader_test.c", "-o", tmp / "reader_test")
    run(tmp / "reader_test")
    run(cc, *strict, *sanitize, "portable/c/fuzz.c", "-o", tmp / "fuzz")
    seeds = [p for p in sorted((root / "interop/vectors").rglob("*")) if p.suffix in (".vmaxb", ".vmaxhvsb")]
    seeds += sorted((root / "Samples").glob("*.zip")) + sorted((root / "Samples/Beacon.vmax").iterdir())
    run(tmp / "fuzz", 10, 1, tmp, *seeds)
    scene = tmp / "Exact.vmax"
    shutil.copytree(root / "interop/vectors/scenes/features.vmax", scene)
    manifest = scene / "scene.json"
    manifest.write_text(manifest.read_text().replace('"data": "contents.vmaxb"', '"data": "Contents.vmaxb"', 1))
    for command in ([tmp / "vmax_summary"], [sys.executable, "-I", "portable/python/vmax.py"]):
        out = subprocess.run([str(a) for a in command] + ["scene", str(scene)], cwd=root, check=True,
                             capture_output=True, text=True).stdout
        if "object 0 contents missing\n" not in out:
            sys.exit("%s finds Contents.vmaxb as contents.vmaxb" % command[-1])
    print("C reader: header, vectors, scenes, limits, a short fuzz run and exact scene file names pass")
