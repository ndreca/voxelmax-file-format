"""Write an original animated voxel beacon. Run from the repository checkout."""
import argparse
import json
from pathlib import Path
import plistlib
import struct
import sys
from uuid import NAMESPACE_URL, uuid5

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "portable/python"))
from vmax_records import CONTENTS, META, RAW, Record, write


def ident(name):
    return str(uuid5(NAMESPACE_URL, "https://voxelmax.com/developers/beacon/" + name)).upper()


def morton(x, y, z):
    return sum(((axis >> bit) & 1) << (3 * bit + i)
               for i, axis in enumerate((x, y, z)) for bit in range(5))


def make(dest):
    # Publish into a new directory; a reader's existing scene must survive a rerun.
    dest.mkdir()
    voxels = bytearray(32 ** 3)
    for z, halfwidth in enumerate([4, 4, 2, 2, 2, 2, 3, 3, 3, 4, 2, 1]):
        for y in range(5-halfwidth, 6+halfwidth):
            for x in range(5-halfwidth, 6+halfwidth):
                voxels[morton(x, y, z)] = 3 if z in (6, 7, 8) else (2 if 2 <= z <= 5 else 1)
    camera = {"wa": 0.72, "ha": 0.48, "px": 0, "py": 0, "z": 28, "o": [5, 5, 6]}
    metadata = {"cam": camera, "v": 0, "uuid": ident("contents"), "eo": 5,
                "chunks": struct.pack("<4i", 0, 0, 0, 0), "voxels": [bytes(voxels)]}
    plist = plistlib.dumps(metadata, fmt=plistlib.FMT_BINARY)
    (dest / "contents.vmaxb").write_bytes(write(CONTENTS, [Record(META, RAW, plist)]))
    # A palette strip uses 256 RGBA pixels. Write a minimal PNG with the stdlib.
    import zlib
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    colors = bytes.fromhex("254459ff df6651ff ffd373ff") + bytes([0, 0, 0, 255])*253
    palette = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 256, 1, 8, 6, 0, 0, 0))
               + chunk(b"IDAT", zlib.compress(b"\0" + colors)) + chunk(b"IEND", b""))
    (dest / "palette.png").write_bytes(palette)
    node = ident("tower")
    scene = {"v": 6, "cam": camera, "groups": [], "objects": [{"id": node, "name": "Beacon",
             "ind": [0, 0, 0], "data": "contents.vmaxb", "pal": "palette.png", "hist": "history.vmaxhb",
             "t_p": [0, 0, 0], "t_r": [0, 0, 1, 0], "t_s": [1, 1, 1]}]}
    keys = [{"id": ident(f"key-{i}"), "time": i / 2, "interpolation": "linear",
             "value": {"kind": "vector3", "vector3": {"x": 0, "y": 0, "z": height}}}
            for i, height in enumerate((0, 3, 0))]
    clip = {"id": ident("clip"), "name": "Beacon lift", "duration": 1, "frameRate": 24,
            "loopMode": "loop", "tracks": [{"id": ident("track"), "channel": "position",
            "targetID": node, "keyframes": keys}], "markers": [{"id": ident("marker"),
            "name": "Apex", "time": 0.5, "color": 2}]}
    sidecar = {"format_version": 1, "clips": [clip], "scene_composition":
               [{"element_id": node, "clip_id": clip["id"], "start_time": 0, "playback_speed": 1}]}
    for name, value in (("scene.json", scene), ("animations.vmaxa", sidecar)):
        (dest / name).write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    make(parser.parse_args().destination)
