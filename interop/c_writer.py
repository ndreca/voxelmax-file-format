"""Build the C writer (portable/c/vmax.h with portable/c/vmax_convert.c) and check it: every conversion vector byte for
byte, round trips, scenes, special files and a full file system (interop/convert.py), with and without sanitizers,
then the write API's refusals and every allocation of a conversion failing in turn (portable/c/writer_test.c).
interop/c_reader.py fuzzes the converter.

Usage: python3 -I interop/c_writer.py [CC]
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
vectors = root / "interop/vectors"


def run(*args):
    subprocess.run([str(a) for a in args], cwd=root, check=True)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for name, flags in (("vmax_convert", ["-O2"]), ("vmax_convert_sanitized", sanitize)):
        run(cc, *strict, *flags, "portable/c/vmax_convert.c", "-o", tmp / name)
        run(sys.executable, "-I", "interop/convert.py", tmp / name)
    run(cc, *strict, *sanitize, "portable/c/writer_test.c", "-o", tmp / "writer_test")
    scene = tmp / "Scene.vmax"
    shutil.copytree(root / "Samples/Beacon.vmax", scene)
    shutil.copy(vectors / "history-few.original.vmaxhvsb", scene / "history.vmaxhvsb")
    shutil.copy(vectors / "contents-selection.plist.vmaxb", scene / "contents.selection.vmaxb")
    (scene / "QuickLook").mkdir()
    (scene / "QuickLook/note.txt").write_text("copied as it is\n")
    (scene / "link.png").symlink_to("palette.png")
    (tmp / "sweep").mkdir()
    files = sorted(p for p in vectors.iterdir() if p.suffix in (".vmaxb", ".vmaxhvsb"))
    run(tmp / "writer_test", scene, tmp / "sweep", *files)
    print("C writer: conversions, round trips, scenes, special files, refusals and allocation failures pass")
