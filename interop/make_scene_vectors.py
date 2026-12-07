"""Write the synthetic scene vectors in interop/vectors/scenes/ (no artwork: object files are copied from the vectors).

usage: python3 -I interop/make_scene_vectors.py
Then regenerate the expected summaries with a reader that already passes and check them against the other readers:
    python3 -I portable/python/vmax.py scene interop/vectors/scenes/features.vmax > interop/vectors/scenes/features.txt
"""
import json
from pathlib import Path
import plistlib
import shutil
import struct
import zlib

vectors = Path(__file__).resolve().parent / "vectors"
scenes = vectors / "scenes"


def png(width, height, colour_type, rows):
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))
    header = struct.pack(">IIBBBBB", width, height, 8, colour_type, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b"")


def filtered(kind, pixels, channels):
    """Encode one row with PNG filter `kind`; the previous row is all zero."""
    out = bytearray()
    for i, b in enumerate(pixels):
        left = pixels[i - channels] if i >= channels else 0
        out.append((b - (left if kind in (1, 4) else left // 2 if kind == 3 else 0)) & 255)
    return bytes([kind]) + bytes(out)


def obj(ident, name, data, pal, hist, ind, **extra):
    o = {"id": ident, "n": name, "data": data, "pal": pal, "hist": hist, "ind": ind, "t_p": [1, 2.5, -3], "t_s": [1, 1, 1]}
    o.update(extra)
    if "t_a" not in o:
        o.setdefault("t_r", [0, 0, 1, 0.5])
    return o


def settings(colors, materials=None, **extra):
    s = {"indices": [0, 1], "current": 1, "name": "Synthetic", "type": 0, "transparency": 1.0, "colors": colors}
    if materials is not None:
        s["materials"] = materials
    s.update(extra)
    return plistlib.dumps(s, fmt=plistlib.FMT_BINARY)


def write(directory, files):
    if directory.exists():
        shutil.rmtree(directory)
    directory.mkdir(parents=True)
    for name, data in files.items():
        (directory / name).write_bytes(data if isinstance(data, bytes) else json.dumps(data, indent=2).encode())


def main():
    rgba = bytes([255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 255, 10, 20, 30, 40])
    rgb = bytes([200, 100, 50, 10, 20, 30, 250, 251, 252])
    groups = [
        {"id": "G-ROOT", "name": "Root", "ind": [0, 1, 0], "t_p": [0, 0, 0], "t_r": [0, 0, 0, 0], "t_s": [2, 2, 2]},
        {"id": "G-GEO", "name": "Tab\there", "pid": "G-ROOT", "groupType": "geometry", "ind": [0, 1, 1],
         "t_p": [0, 0, 0], "t_r": [0, 1, 0, 1.5707963267948966], "t_s": [1, 1, 1]},
        {"id": "G-ODD", "groupType": "unknown", "ind": [0, 1, 2], "t_p": [0, 0, 0], "t_r": [0, 0, 0, 0], "t_s": [1, 1, 1]},
    ]
    objects = [
        obj("O-SETTINGS", "Settings palette", "contents.vmaxb", "palette.png", "history.vmaxhb", [0, 0, 0], pid="G-GEO"),
        obj("O-STRIP", None, "contents1.vmaxb", "palette1.png", "history1.vmaxhb", [0, 0, 1], h=True,
            t_a=[0.1, 0.2, 0.3]),
        obj("O-MESH", "Mesh", "mesh2.scndata", "palette2.png", "history2.vmaxhb", [0, 0, 2]),
        obj("O-MISSING", "Missing", "contents3.vmaxb", "palette3.png", "history3.vmaxhb", [0, 0, 3]),
        obj("O-ESCAPE", "Escape", "../contents.vmaxb", "../palette.png", "history4.vmaxhb", [0, 0, 4]),
        obj("O-BROKEN", "Broken", "contents5.vmaxb", "palette5.png", "history5.vmaxhb", [0, 0, 5]),
        obj("O-PICTURE", "Picture", "contents6.vmaxb", "palette6.png", "history6.vmaxhb", [0, 0, 6]),
    ]
    materials = [
        {"mi": "1", "sic": 0, "mc": 0.25, "rc": 0.75, "sh": False, "md": {"t": 1, "i": 0.5, "a": 2}, "nm": "Glow"},
        {"mi": "2", "sic": 1.5, "mc": 0, "rc": 1},
    ]
    animation = {
        "format_version": 1,
        "clips": [
            {"id": "C-1", "name": "All kinds", "duration": 2, "frameRate": 30, "loopMode": "pingPong",
             "tracks": [
                 {"id": "T-1", "targetID": "O-SETTINGS", "channel": "position", "keyframes": [
                     {"time": 0, "interpolation": "linear", "value": {"kind": "vector3", "vector3": {"x": 1, "y": -2, "z": 0.1}}},
                     {"time": 1.25, "interpolation": "step", "value": {"kind": "quaternion",
                                                                       "quaternion": {"x": 0, "y": 0, "z": 0, "w": 1}}}]},
                 {"id": "T-2", "targetID": "G-GEO", "channel": "visibility", "keyframes": [
                     {"time": 0.5, "interpolation": "step", "value": {"kind": "boolean", "boolean": False}},
                     {"time": 1, "interpolation": "easeIn", "value": {"kind": "scalar", "scalar": 0.3333333333333333}},
                     {"time": 2, "value": {"kind": "colour", "colour": [1, 2, 3]}}]}],
             "markers": [{"time": 1, "name": "Middle", "color": 5}]},
            {"id": "C-2", "duration": 1, "frameRate": 24, "loopMode": "once", "tracks": [], "markers": []},
        ],
        "scene_composition": [
            {"element_id": "O-SETTINGS", "clip_id": "C-1", "start_time": 0.5, "playback_speed": 2, "repeat_count": 3},
            {"element_id": "G-GEO", "clip_id": "C-2"},
        ],
    }
    write(scenes / "features.vmax", {
        "scene.json": {"v": 6, "objects": objects, "groups": groups},
        "contents.vmaxb": (vectors / "contents-modes.compact.vmaxb").read_bytes(),
        "palette.png": png(2, 1, 6, [filtered(0, rgba[:8], 4)]),
        "palette.settings.vmaxpsb": settings(rgba, materials, cmt="ng"),
        "contents1.vmaxb": (vectors / "contents-legacy-v3.original.vmaxb").read_bytes(),
        "palette1.png": png(3, 1, 2, [filtered(4, rgb, 3)]),
        "mesh2.scndata": b"bvx-" + struct.pack("<I", 15) + b"NSKeyedArchiver" + b"bvx$",
        "contents5.vmaxb": (vectors / "reject" / sorted(p.name for p in (vectors / "reject").iterdir())[0]).read_bytes(),
        "palette5.png": png(1, 2, 6, [filtered(0, rgba[:4], 4), filtered(0, rgba[4:8], 4)]),
        "palette5.settings.vmaxpsb": settings(b"bplist00" + bytes(8), materials[1:]),
        "contents6.vmaxb": (vectors / "contents-many.compact.vmaxb").read_bytes(),
        "palette6.png": png(1, 2, 6, [filtered(3, rgba[8:12], 4), filtered(0, rgba[12:], 4)]),
        "animations.vmaxa": animation,
    })
    write(scenes / "v2.vmax", {
        "scene.json": {"v": 2, "objects": ["O-B", obj("ignored", "Second", "contents1.vmaxb", "palette1.png", "history1.vmaxhb",
                                                    [0, 0, 1]),
                                           "O-A", {k: v for k, v in obj("x", "First", "contents.vmaxb", "palette.png",
                                                                        "history.vmaxhb", [0, 0, 0]).items() if k != "id"}],
                       "active": "O-A"},
        "contents.vmaxb": (vectors / "contents-legacy-v0.original.vmaxb").read_bytes(),
        "contents1.vmaxb": (vectors / "contents-selection.compact.vmaxb").read_bytes(),
        "palette1.png": png(3, 1, 2, [filtered(1, rgb, 3)]),
        "palette.png": png(2, 1, 6, [filtered(3, rgba[:8], 4)]),
        "animations.vmaxa": b"{\"format_version\": 1, \"clips\": [",
    })


if __name__ == "__main__":
    main()
