"""Verify the Apple shared codec from a non-Swift caller and its C/Rust bindings."""
from zipfile import ZipFile
import json
import ctypes
import os
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "portable/python"))
from vmax_object import ObjectCodec

lib = Path(sys.argv[1]).resolve(strict=True)
codec = ObjectCodec(lib)
# Synthetic snapshot: one occupied voxel and the two distinct mask states.
origin = [0, 0, 0, 0]
snapshots = [{"s": {"id": {"c": 0, "s": 1, "t": 4}, "ds": bytes([3, 7]),
             "lc": bytes(256), "dlc": b"", "st": {"count": 1, "scount": 0,
             "min": origin, "max": origin, "smin": origin, "smax": origin,
             "extent": {"o": 5}}}}]
original = codec.dump(snapshots, "history", "original")
compact = codec.convert(original, "history", "compact")
assert codec.load(compact, "history") == snapshots
fixture = root / "interop/vectors/one-voxel.vmaxhvsb"
if sys.argv[2:] == ["--refresh-vector"]:
    fixture.write_bytes(compact)
assert codec.load(fixture.read_bytes(), "history") == snapshots
empty = bytes.fromhex("5658431ac09575f091")
assert codec.load(empty, "history") == []
beacon = (root/"Samples/Beacon.vmax/contents.vmaxb").read_bytes()
meta = codec.load(beacon)
assert meta == codec.load(codec.dump(meta, output="original"))
with ZipFile(root / "Samples/Beacon.vmax.zip") as compatible:
    scene_dir = root / "Samples/Beacon.vmax"
    assert set(compatible.namelist()) == {scene_dir.name + "/" + p.name for p in scene_dir.iterdir()}
    encoded = compatible.read("Beacon.vmax/contents.vmaxb")
    assert not encoded.startswith(b"VXC") and codec.load(encoded) == meta
    manifest = json.loads((scene_dir / "scene.json").read_bytes())
    manifest["v"] = 4
    assert json.loads(compatible.read("Beacon.vmax/scene.json")) == manifest
    for name in ("palette.png", "animations.vmaxa"):
        assert compatible.read("Beacon.vmax/" + name) == (scene_dir / name).read_bytes()
try:
    codec.load(compact, "contents")
except ValueError:
    pass
else:
    raise AssertionError("accepted history as contents")
# The C ABI must clear the output slots on failure.
p, n = ctypes.c_void_p(1), ctypes.c_size_t(1)
assert codec._lib.vmax_convert(2, 42, b"x", 1, ctypes.byref(p), ctypes.byref(n)) == 1
assert not p.value and not n.value
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "bridge"
    subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror", str(root/"portable/c/convert.c"),
                    "-L"+str(lib.parent), "-lVXSceneBridge", "-Wl,-rpath,"+str(lib.parent), "-o", exe], check=True)
    output = subprocess.check_output([exe, fixture])
    assert plistlib.loads(output) == snapshots
    env = dict(os.environ, RUSTFLAGS=f"-L native={lib.parent}", DYLD_LIBRARY_PATH=str(lib.parent))
    rust = subprocess.check_output(["cargo","run","--quiet","--locked","--manifest-path",
            str(root/"portable/rust/Cargo.toml"),"--features","apple-codec","--example","decode","--",fixture], env=env)
    assert plistlib.loads(rust) == snapshots
print("Swift, C, Rust and Python decode the same snapshot, including voxel bytes and optional masks.")
