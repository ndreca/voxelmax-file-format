from hashlib import sha256
import json
import plistlib
import struct
import zlib


def unmorton(index, bits):
    axes = [0, 0, 0]
    for bit in range(bits):
        for axis in range(3):
            axes[axis] |= ((index >> (3 * bit + axis)) & 1) << bit
    return axes


def voxels(metadata):
    if metadata.get("v", 0) >= 4:
        raise ValueError("snapshot contents need the Apple codec")
    chunks, arrays = metadata["chunks"], metadata["voxels"]
    if len(chunks) != 16 * len(arrays):
        raise ValueError("chunk descriptors do not match voxel arrays")
    result = []
    for i, data in enumerate(arrays):
        x0, y0, z0, extended = struct.unpack_from("<4i", chunks, 16 * i)
        stride = 2 if metadata.get("v", 0) and extended == 1 else 1
        for local in range(len(data) // stride):
            colour = data[local * stride + stride - 1]
            if colour:
                x, y, z = unmorton(local, 5)
                result.append((x0 + x, y0 + y, z0 + z, colour - 1))
    return sorted(result)


def palette(png):
    if not png.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError("expected PNG")
    at, header, idat = 8, None, b""
    while at < len(png):
        size, tag = struct.unpack_from(">I4s", png, at)
        body = png[at + 8:at + 8 + size]
        if tag == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif tag == b"IDAT":
            idat += body
        at += 12 + size
    width, height, depth, colour_type, _, _, interlace = header
    if (height, depth, colour_type, interlace) != (1, 8, 6, 0):
        raise ValueError("expected one row of 8-bit RGBA")
    row = zlib.decompress(idat)
    if row[0] != 0 or len(row) != 1 + 4 * width:
        raise ValueError("unsupported PNG filter")
    return row[1:]


def number(value):
    return format(value, "g")


def summarize(metadata, png, scene, animations):
    cells = voxels(metadata)
    rgba = palette(png)
    names = {o["id"].upper(): o["name"] for o in scene["objects"]}
    used = sorted({c for *_, c in cells})
    counts = {c: sum(1 for *_, k in cells if k == c) for c in used}
    lines = [
        f"voxels {len(cells)}",
        "voxel-sha256 " + sha256("".join(f"{x} {y} {z} {c}\n" for x, y, z, c in cells).encode()).hexdigest(),
        "bounds " + " ".join(number(f(v[i] for v in cells)) for f in (min, max) for i in range(3)),
        "colours " + " ".join(f"{c}:{counts[c]}" for c in used),
        "palette " + " ".join(rgba[4 * c:4 * c + 4].hex() for c in used),
        "palette-sha256 " + sha256(rgba).hexdigest(),
        f"animation-format {animations['format_version']} clips {len(animations['clips'])}",
    ]
    for clip in animations["clips"]:
        markers = ",".join(f"{m['name']}@{number(m['time'])}" for m in clip.get("markers", []))
        lines.append(f"clip {clip['name']} duration {number(clip['duration'])} fps {number(clip['frameRate'])} "
                     f"loop {clip['loopMode']} markers {markers}")
        for track in clip["tracks"]:
            keys = ";".join(number(k["time"]) + "=" + ",".join(number(k["value"]["vector3"][a]) for a in "xyz")
                            + ":" + k["interpolation"] for k in track["keyframes"])
            lines.append(f"track {track['channel']} {names[track['targetID'].upper()]} {keys}")
    for action in animations.get("scene_composition", []):
        clip = next(c["name"] for c in animations["clips"] if c["id"] == action["clip_id"])
        lines.append(f"plays {clip} on {names[action['element_id'].upper()]} at {number(action['start_time'])} "
                     f"speed {number(action['playback_speed'])}")
    return "\n".join(lines) + "\n"


def summarize_files(read, metadata_bytes):
    scene = json.loads(read("scene.json"))
    obj, = scene["objects"]
    return summarize(plistlib.loads(metadata_bytes(read(obj["data"]))), read(obj["pal"]), scene,
                     json.loads(read("animations.vmaxa")))
