"""Build the C writer (portable/c/vmax.h with portable/c/vmax_convert.c) and check it: every conversion vector byte for
byte, round trips, scenes, special files and a full file system (interop/convert.py), and scene links, with and
without sanitizers, then the write API's refusals and every allocation of a conversion failing in turn
(portable/c/writer_test.c).
interop/c_reader.py fuzzes the converter.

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


def check_links(convert, tmp):
    """A link to a regular file converts, its target copied; a dangling link, a link to a directory, a directory named
    as an object file and, unless run as root, a folder it cannot read are refused, leaving no output."""
    cases = {"a link to a regular file": lambda scene: (scene / "copy.png").symlink_to("palette.png"),
             "a dangling link": lambda scene: (scene / "copy.png").symlink_to("missing.png"),
             "a link to a directory": lambda scene: (scene / "linked").symlink_to("."),
             "a directory named contents1.vmaxb": lambda scene: (scene / "contents1.vmaxb").mkdir()}
    if os.geteuid():
        cases["a folder it cannot read"] = lambda scene: (scene / "Locked").mkdir(mode=0)
    failures = []
    for case, make in cases.items():
        scene, out = tmp / "Links.vmax", tmp / "links-out.vmax"
        shutil.copytree(root / "Samples/Beacon.vmax", scene)
        make(scene)
        status = subprocess.run([str(convert), "convert-scene", "compact", str(scene), str(out)], capture_output=True,
                                timeout=20).returncode
        if case == "a link to a regular file":
            copied = out / "copy.png"
            ok = not status and not copied.is_symlink() and copied.read_bytes() == (scene / "palette.png").read_bytes()
        else:
            ok = status == 1 and not out.exists()
        if not ok:
            failures.append(case)
        if (scene / "Locked").exists():
            (scene / "Locked").chmod(0o700)
        shutil.rmtree(scene)
        shutil.rmtree(out, ignore_errors=True)
    if failures:
        sys.exit("convert-scene mishandles " + ", ".join(failures))


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for name, flags in (("vmax_convert", ["-O2"]), ("vmax_convert_sanitized", sanitize)):
        run(cc, *strict, *flags, "portable/c/vmax_convert.c", "-o", tmp / name)
        run(sys.executable, "-I", "interop/convert.py", tmp / name)
        check_links(tmp / name, tmp)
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
    print("C writer: conversions, round trips, scenes, special files, links, refusals and allocation failures pass")
