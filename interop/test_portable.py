"""Conformance tests using the same bytes in the C, Rust and Python examples."""
from pathlib import Path
import plistlib
import sys
import tempfile
import unittest
from uuid import UUID

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "portable/python"), str(ROOT / "examples")]
import vmax
import vmax_records as v
from make_beacon import make


class FormatTests(unittest.TestCase):
    def test_wire_vectors(self):
        empty = bytes.fromhex("5658431ac09575f091")
        self.assertEqual(v.write(v.HISTORY, [v.Record(v.NONE, v.RAW, b"")]), empty)
        self.assertEqual(v.write(*v.read(empty)), empty)
        for n in range(len(empty)):
            with self.assertRaises(ValueError):
                v.read(empty[:n])
        for i in range(len(empty)):
            damaged = bytearray(empty)
            damaged[i] ^= 1
            with self.assertRaises(ValueError):
                v.read(damaged)

    def test_record_layouts(self):
        # The outer framing carries compressed bytes unchanged.
        rows = [v.Record(v.META, v.RAW, b"bplist00" + bytes(300)),
                v.Record(v.SIDX, v.LZ4, b"opaque", 500),
                v.Record(v.SDAT, v.LZFSE, b"opaque", 800)]
        wire = v.write(v.CONTENTS, rows)
        self.assertEqual(v.write(*v.read(wire)), wire)
        for tag in (0xc0, 0xf8, 0xfe):
            with self.assertRaises(ValueError):
                v.read(v.MAGIC + bytes([tag]) + bytes(8))
        with self.assertRaises(ValueError):
            v.write(v.CONTENTS, [v.Record(v.META, v.LZ4, b"abc", 40)])
        with self.assertRaises(ValueError):
            v.write(v.HISTORY, [v.Record(v.SDAT, v.RAW, b"x")])

    def test_beacon(self):
        scene = ROOT / "Samples/Beacon.vmax"
        with tempfile.TemporaryDirectory() as tmp:
            generated = Path(tmp) / "Beacon.vmax"
            make(generated)
            for p in scene.iterdir():
                self.assertEqual(p.read_bytes(), (generated / p.name).read_bytes(), p.name)
        from zipfile import ZipFile
        with ZipFile(scene.with_name("Beacon-compact.vmax.zip")) as archive:
            self.assertEqual(set(archive.namelist()), {scene.name + "/" + p.name for p in scene.iterdir()})
            for p in scene.iterdir():
                self.assertEqual(archive.read(scene.name + "/" + p.name), p.read_bytes())
        import json
        manifest = json.loads((scene / "scene.json").read_text())
        obj, = manifest["objects"]
        kind, (record,) = v.read((scene / obj["data"]).read_bytes())
        self.assertEqual((kind, record.record_type, record.codec), (v.CONTENTS, v.META, v.RAW))
        voxels, = plistlib.loads(record.stored)["voxels"]
        self.assertEqual(len(voxels), 32**3)
        self.assertEqual(set(voxels), {0, 1, 2, 3})
        doc = json.loads((scene / "animations.vmaxa").read_text())
        clip, = doc["clips"]
        track, = clip["tracks"]
        action, = doc["scene_composition"]
        self.assertEqual(UUID(track["targetID"]), UUID(obj["id"]))
        self.assertEqual(action["element_id"], obj["id"])
        self.assertEqual(action["clip_id"], clip["id"])
        self.assertEqual([(k["time"]*clip["frameRate"], k["value"]["vector3"]["z"])
                          for k in track["keyframes"]], [(0, 0), (12, 3), (24, 0)])


class ReaderTests(unittest.TestCase):
    def test_sparse_planes(self):
        import random
        rng = random.Random(5)
        count = 32768
        for bitmap in (b"\x55" * 4096, b"\xff" * 100 + bytes(3000) + b"\x0f" * 996, bytes(rng.randrange(256) for _ in range(4096))):
            occupied = sum(bin(b).count("1") for b in bitmap)
            layers, colours = bytes(rng.randrange(1, 9) for _ in range(occupied)), bytes(rng.randrange(1, 256) for _ in range(occupied))
            want, k = bytearray(2 * count), 0
            for i in range(count):
                if bitmap[i // 8] >> (i % 8) & 1:
                    want[2 * i], want[2 * i + 1] = layers[k], colours[k]
                    k += 1
            packed = bitmap + b"\x00" + layers + b"\x00" + colours
            self.assertEqual(vmax._expand(packed, 2, count, occupied), want)
            for bad in (occupied - 1, occupied + 1):
                with self.assertRaises(vmax.FormatError):
                    vmax._expand(packed, 2, count, bad)
        table = bytes(range(10, 26))
        for entries, bits in ((2, 1), (4, 2), (16, 4)):
            indices = [rng.randrange(entries) for _ in range(1001)]
            packed = bytearray((len(indices) * bits + 7) // 8)
            for i, k in enumerate(indices):
                packed[i * bits // 8] |= k << (i * bits % 8)
            plane = bytes([entries]) + table[:entries] + bytes(packed)
            self.assertEqual(vmax._unpack_plane(plane, 0, len(plane), len(indices)), (bytes(table[k] for k in indices), len(plane)))
        with self.assertRaises(vmax.FormatError):
            vmax._unpack_plane(b"\x03\x01\x02\x03\xff", 0, 5, 4)


class WriterTests(unittest.TestCase):
    def test_writes_what_it_reads(self):
        data = (ROOT / "interop/vectors/converted/contents-modes.original.to-compact.vmaxb").read_bytes()
        contents = vmax.read_contents(data)
        self.assertEqual(vmax.write_contents(contents.metadata_bytes, contents.snapshots), data)
        self.assertEqual(vmax.convert(data, "contents", "compact"), data)
        history = vmax.read_history((ROOT / "interop/vectors/one-voxel.vmaxhvsb").read_bytes())
        self.assertEqual(vmax.read_history(vmax.write_history(history.snapshots)).snapshots, history.snapshots)
        for size in (0, 7, 100, 5000, 70000):
            sample = bytes(range(256)) * (size // 512) + bytes(size - size // 512 * 256)
            self.assertEqual(vmax.lzfse_decode(vmax.lzfse_encode(sample))[0], sample)
            self.assertEqual(vmax.lz4_decode(vmax.lz4_encode(sample), size), sample)

    def test_refuses_what_the_reader_refuses(self):
        from dataclasses import replace
        snapshot, = vmax.read_history((ROOT / "interop/vectors/one-voxel.vmaxhvsb").read_bytes()).snapshots
        bad = [dict(voxels=b"\x03"), dict(first=32767, voxels=b"\x03\x07" * 2), dict(chunk=4096), dict(type=256), dict(session=1 << 31),
               dict(session=-(1 << 31) - 1), dict(occupied=bytes(255)), dict(extras=b"\x01"), dict(extras=b"\xa0\x00"),
               dict(stats=replace(snapshot.stats, count=1 << 63))]
        for change in bad:
            with self.subTest(change=change), self.assertRaises(vmax.FormatError):
                vmax.write_history([replace(snapshot, **change)])
        with self.assertRaises(vmax.FormatError):
            vmax.write_history([replace(snapshot, extras=b"\xa0\x01\xa1"), replace(snapshot, chunk=1, extras=b"\xa0")])
        full = ((0, 0, 0, 0), (31, 31, 31, 4095))
        sparse = replace(snapshot, voxels=b"\x03\x07" * 4096, stats=replace(snapshot.stats, min=full[0], max=full[1],
                                                                           extent_max=full[1]))
        for stats, refused in ((replace(sparse.stats, count=0), True), (replace(sparse.stats, count=5), False)):
            history = vmax.write_history([replace(sparse, stats=stats)])
            for encoding in ("original", "plist"):
                with self.subTest(count=stats.count, encoding=encoding):
                    if refused:
                        with self.assertRaises(vmax.FormatError):
                            vmax.convert(history, "history", encoding)
                    else:
                        self.assertEqual(vmax.read_history(vmax.convert(history, "history", encoding)).snapshots[0].voxels,
                                         sparse.voxels)
        whole = (full[0], (31, 31, 31, 32767))
        chunk = replace(snapshot, voxels=b"\x03\x07" * 32768, stats=replace(snapshot.stats, count=32768, min=whole[0],
                                                                            max=whole[1], extent_max=whole[1]))
        history = vmax.write_history([replace(chunk, chunk=k) for k in range(2048)])
        with self.assertRaises(vmax.FormatError):
            vmax.convert(history, "history", "original")
        metadata = plistlib.dumps({"v": 4}, fmt=plistlib.FMT_BINARY)
        for bad_metadata in (b"<plist/>", plistlib.dumps([4], fmt=plistlib.FMT_BINARY), metadata[:-1]):
            with self.assertRaises(vmax.FormatError):
                vmax.write_contents(bad_metadata)
        self.assertEqual(vmax.read_contents(vmax.write_contents(metadata, [snapshot])).snapshots, [snapshot])


if __name__ == "__main__":
    unittest.main()
