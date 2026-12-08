"""Build the C writer (portable/c/vmax.h with portable/c/vmax_convert.c) and check it: every conversion vector byte for
byte, round trips and scenes (interop/convert.py), with and without sanitizers; scenes with a FIFO or a link to
/dev/zero, and a file size limit of 0, each refused quickly with nothing left; then the write API's refusals and every
allocation of a conversion failing in turn (portable/c/writer_test.c). interop/c_reader.py fuzzes the converter.

Usage: python3 -I interop/c_writer.py [CC]
"""
from pathlib import Path
import os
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


def refused(command, out):
    """Whether the command exits 1 within 20 seconds and leaves neither out nor a temporary file beside it."""
    status = subprocess.run(command, cwd=root, capture_output=True, timeout=20).returncode
    left = [p.name for p in out.parent.iterdir() if p.name == out.name or p.name.startswith("." + out.name + ".")]
    return status == 1 and not left


def check_unreadable(convert, tmp):
    """Each of scene.json, an object file and a copied file as a FIFO and as a link to /dev/zero."""
    failures = []
    for name in ("scene.json", "contents.vmaxb", "palette.png"):
        for how, make in (("FIFO", os.mkfifo), ("link to /dev/zero", lambda path: path.symlink_to("/dev/zero"))):
            scene = tmp / "Unreadable.vmax"
            shutil.copytree(root / "Samples/Beacon.vmax", scene)
            (scene / name).unlink()
            make(scene / name)
            out = tmp / "out.vmax"
            if not refused([str(convert), "convert-scene", "compact", str(scene), str(out)], out):
                failures.append("%s as a %s" % (name, how))
            shutil.rmtree(scene)
    limited = ["sh", "-c", 'ulimit -f 0; exec "$@"', "sh", str(convert)]
    if not refused(limited + ["convert", "history", "compact", str(vectors / "history-few.original.vmaxhvsb"),
                              str(tmp / "out")], tmp / "out"):
        failures.append("convert with a file size limit of 0")
    if not refused(limited + ["convert-scene", "compact", str(root / "Samples/Beacon.vmax"), str(tmp / "out.vmax")],
                   tmp / "out.vmax"):
        failures.append("convert-scene with a file size limit of 0")
    if failures:
        sys.exit("vmax_convert does not refuse cleanly: " + ", ".join(failures))


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for name, flags in (("vmax_convert", ["-O2"]), ("vmax_convert_sanitized", sanitize)):
        run(cc, *strict, *flags, "portable/c/vmax_convert.c", "-o", tmp / name)
        run(sys.executable, "-I", "interop/convert.py", tmp / name)
        if hasattr(os, "mkfifo"):
            check_unreadable(tmp / name, tmp)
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
    print("C writer: conversions, round trips, scenes, unreadable scene files, refusals and allocation failures pass")
