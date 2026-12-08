# Reading and writing objects

Commands assume a checkout of this repository. The portable examples take an individual contents, selection or active history file. Always follow the filename referenced in the scene manifest. To add animation, write the separate JSON sidecar documented in [Animation files](animation.md).

## Swift

Use Swift 6 or later. The package targets macOS 14, iOS 16 and Mac Catalyst 16 or later. Add the checkout as a package dependency and link the library product `VXSceneFormat`. The reference implementation uses Foundation and Apple Compression.

```swift
import Foundation
import VXSceneFormat

let path = URL(fileURLWithPath: "Samples/Beacon.vmax/contents.vmaxb")
let input = try Data(contentsOf: path)
let compact = try ObjectTranscoder.convert(input, kind: .contents, to: .compact)
let older = try ObjectTranscoder.convert(compact, kind: .contents, to: .original)
let object = try ObjectContentsFile.decode(compact)
let metadata = try PropertyListSerialization.propertyList(from: object.metadata, format: nil)
print(metadata)
```

For snapshot-based objects, use the streaming `ObjectContentsFile.decode(_:metadata:each:)` and read each snapshot's `chunk`, `voxels?.first` and layer/colour byte pairs. The Beacon example uses the legacy chunk-array model inside a compact META record. Its voxels live in the metadata's `chunks` and `voxels` keys. A file's outer encoding and its object schema are independent. [Layout and coordinates](../SPEC.md#2-coordinates-and-voxel-bytes)

The command-line converter writes a new file and refuses to overwrite an existing path:

```sh
swift run -c release vmax-object contents plist Samples/Beacon.vmax/contents.vmaxb beacon.plist
swift run -c release vmax-object contents compact beacon.plist beacon-copy.vmaxb
swift run -c release vmax-object history original interop/vectors/one-voxel.vmaxhvsb history-old.vmaxhvsb
```

## C99

Copy [vmax.h](../portable/c/vmax.h) into your include path. The portable portion is header-only. Walk records with `vmax_next` starting at offset zero. Stop after a record whose `more` flag is zero. A returned payload borrows the input buffer. Check the expected kind and allowed record set for your file's role. To write one, emit the four magic bytes, then call `vmax_write_record` for each record. Pass a null destination first to measure space.

```sh
cc -std=c99 -O2 portable/c/inspect.c -o inspect
./inspect Samples/Beacon.vmax/contents.vmaxb
```

To read whole scenes and object files, define `VMAX_IMPLEMENTATION` in one source file before including vmax.h. `vmax_scene_open` reads a scene directory or zip with its palettes and animations; `vmax_scene_open_max` takes a scene budget other than 1 GiB, and `vmax_object_read_max` a history limit other than 1 GiB (see [Reader limits](../interop/vectors/README.md#reader-limits)). `vmax_object_read` decodes contents or history in the compact, fixed or original encoding, and `vmax_object_voxels` visits the voxels in order. Free each result with its `_free` function.

```sh
cc -std=c99 -O2 portable/c/vmax_summary.c -o vmax_summary
./vmax_summary scene Samples/Beacon.vmax
```

`./vmax_summary read KIND PATH` only decodes, and prints `snapshots N voxels M` as the Swift `vmax-object KIND read` does, for benchmarks. The Rust and Python readers take the same `read` mode, and `interop/bench.py` times them against Swift.

To write an object, `vmax_write_contents(metadata, metadata_size, snapshots, count, output, &out, &size)` takes the binary plist of the object's metadata dictionary and its snapshots, and `vmax_write_history(snapshots, count, output, &out, &size)` takes the snapshots of a history. `output` is `VMAX_COMPACT_FILE`, `VMAX_ORIGINAL_FILE` or `VMAX_BINARY_PLIST`, and the bytes are those Swift and the Python writer write ([writing.md](writing.md)). `vmax_convert_object(kind, output, data, size, &out, &out_size)` converts an object file in any encoding, and `vmax_convert_scene(output, in_dir, out_dir)` a scene directory. Each returns NULL on success, or the reason it refuses input the reader would refuse; free `out` with `free`.

```sh
cc -std=c99 -O2 portable/c/vmax_convert.c -o vmax_convert
./vmax_convert convert history plist interop/vectors/one-voxel.vmaxhvsb history.plist
./vmax_convert convert-scene compact Samples/Beacon.vmax Beacon-compact.vmax
```

Scene conversion needs POSIX.1-2008: on Linux, define `_POSIX_C_SOURCE 200809L` before including vmax.h, as vmax_convert.c does.

## Rust

Use the crate in place, or add `vmax-records = { path = "path/to/portable/rust" }` to your Cargo dependencies. It depends on `serde_json` and `miniz_oxide` and reads complete scenes in both encodings, on any platform: a scene directory or ZIP archive, palettes, animations, and object files including LZ4, LZFSE and binary property lists.

```rust
let scene = vmax_records::Scene::open(std::path::Path::new("Samples/Beacon.vmax.zip"))?;
for object in &scene.objects {
    if let vmax_records::scene::ObjectContents::Voxels(contents) = &object.contents {
        println!("{:?} has {} voxels", object.name, contents.voxels()?.len());
    }
}
let history = vmax_records::read_history(&std::fs::read("interop/vectors/one-voxel.vmaxhvsb")?)?;
// Past the 1 GiB default: Scene::open_with_max_decoded(path, 4 << 30) and
// vmax_records::read_history_with_max_decoded(bytes, 4 << 30)
```

`cargo run --manifest-path portable/rust/Cargo.toml --example vmax_summary -- scene Samples/Beacon.vmax` prints the scene summary; `contents FILE` and `history FILE` print the object summary that `interop/vectors.py` checks. The record API below walks compact records without inflating them:

```rust
let bytes = std::fs::read("Samples/Beacon.vmax/contents.vmaxb")?;
let file = vmax_records::read(&bytes)?;
for record in &file.records {
    println!("record {} has {} stored bytes", record.record_type, record.stored.len());
}
let encoded = vmax_records::write(&file)?;
```

Run the [complete example](../portable/rust/examples/inspect.rs) with `cargo run --manifest-path portable/rust/Cargo.toml --example inspect -- Samples/Beacon.vmax/contents.vmaxb`.

The crate also writes every encoding, on any platform and with no bridge: compact files, original files compressed with its own LZFSE encoder, and plists, byte for byte as [Writing objects](writing.md) describes. `convert` takes an object file in any encoding:

```rust
use vmax_records::{convert, Encoding, Kind};
let source = std::fs::read("interop/vectors/one-voxel.vmaxhvsb")?;
let plist = convert(&source, Kind::History, Encoding::Plist)?;
let compact = vmax_records::write::write_history(&vmax_records::read_history(&source)?)?;
```

`write::write_contents(metadata, snapshots)` writes a compact contents file from the object's metadata property list and its snapshots. Every writer refuses what the reader would refuse. From the command line:

```sh
cargo run --release --manifest-path portable/rust/Cargo.toml --bin vmax_convert -- \
  convert history plist interop/vectors/one-voxel.vmaxhvsb history.plist
cargo run --release --manifest-path portable/rust/Cargo.toml --bin vmax_convert -- \
  convert-scene compact Samples/Beacon.vmax Beacon-compact.vmax
```

`convert-scene` converts every object file and changes only the digits of `v` in scene.json.

## Python

Install locally with `python3 -m pip install ./portable/python` or set `PYTHONPATH=portable/python` for a source checkout. Python 3.9 or later is enough, with no other packages.

`vmax` reads whole scenes on any platform: directories and ZIP archives, `scene.json`, object contents, saved selections and active history in every encoding, palettes and animation. It also writes object files in all three encodings and converts whole scenes, with no native code.

```python
import vmax

scene = vmax.read_scene("Samples/Beacon.vmax")
for obj in scene.objects:
    print(obj.name, obj.contents_status, obj.palette.source, len(obj.palette.colors))
    for x, y, z, layer, colour in obj.contents.voxels():
        r, g, b, a = obj.palette.colors[colour - 1]
history = vmax.read_history(open("interop/vectors/one-voxel.vmaxhvsb", "rb").read())
print(history.snapshots[0].chunk, history.snapshots[0].voxels[:2])
```

A file that is not valid raises `vmax.FormatError`. `read_scene(path, max_decoded=4 << 30)` and `read_history(data, max_decoded=4 << 30)` read a scene or history past the 1 GiB default (see [Reader limits](../interop/vectors/README.md#reader-limits)). `python3 portable/python/vmax.py scene|contents|history PATH` prints the summaries from [the test vectors](../interop/vectors/README.md).

Convert files and scenes, or write an object from its metadata and snapshots. The output matches Swift's writer byte for byte, except inside LZ4 records and in the rare LZVN and LZFSE cases [writing](writing.md) lists:

```python
from pathlib import Path
import vmax

compact = Path("interop/vectors/one-voxel.vmaxhvsb").read_bytes()
older = vmax.convert(compact, "history", "original")
history = vmax.read_history(older)
assert vmax.write_history(history.snapshots) == vmax.convert(older, "history", "compact")

contents = vmax.read_contents(Path("Samples/Beacon.vmax/contents.vmaxb").read_bytes())
rewritten = vmax.write_contents(contents.metadata_bytes, contents.snapshots)
vmax.convert_scene("Samples/Beacon.vmax", "Beacon-original.vmax", "original")
```

Writing refuses, with `vmax.FormatError`, anything the reader would refuse, such as an odd number of voxel bytes, a chunk ID of 4096 or more, or a snapshot the original encoding cannot hold. The same conversions run from the command line; the output path must not exist yet:

```sh
python3 portable/python/vmax.py convert history plist interop/vectors/one-voxel.vmaxhvsb history.plist
python3 portable/python/vmax.py convert-scene original Samples/Beacon.vmax Beacon-original.vmax
```

Property list data values, which hold the voxels of original and plist files and the data values of object metadata in every encoding, are read-only `memoryview`s of the decompressed property list, not copies, so its bytes are in memory once. `bytes(value)` makes an owned copy. A view keeps the whole decompressed property list alive. `vmax.DATA` is the tuple of types a data value can be, for `isinstance`. `==` on two memoryviews compares them item by item and is slow on large values: compare `bytes(a) == bytes(b)` or their hashes instead. `ObjectContents.metadata_bytes` can be that property list as a `bytearray` shared by the views. vmax never changes it, and it is not copied into `bytes` because that would hold the property list twice: copy it with `bytes()` before changing it, or the views change with it.

`vmax_records` reads and writes compact records without decoding them:

```python
from pathlib import Path
import plistlib
import vmax_records as vx

source = Path("Samples/Beacon.vmax/contents.vmaxb").read_bytes()
kind, records = vx.read(source)
meta, = records  # Beacon has one raw META record
assert (kind, meta.record_type, meta.codec) == (vx.CONTENTS, vx.META, vx.RAW)
obj = plistlib.loads(meta.stored)
print(sum(c != 0 for c in obj["voxels"][0]), "occupied voxels")
encoded = vx.write(kind, records)
```

When copying a complete scene, preserve other files, unknown fields and shared references. Stage changes in a new package and update its scene version only after every required conversion succeeds.

## Apple bridge (optional)

Every language above reads and writes on its own. On macOS, the dynamic library `VXSceneBridge` (`swift build -c release --product VXSceneBridge`) also exposes the Swift codec to other languages, for programs that want Apple's own encoder:

- C: `vmax_convert` and `vmax_release` in [convert.c](../portable/c/convert.c) call it.
- Rust: the `apple-codec` feature binds it as `vmax_records::apple`.
- Python: `vmax_object` loads it:

```python
from pathlib import Path
from vmax_object import ObjectCodec

codec = ObjectCodec("/path/to/libVXSceneBridge.dylib")
history = codec.load(Path("interop/vectors/one-voxel.vmaxhvsb").read_bytes(), "history")
print(history[0]["s"]["ds"])  # layer 3, colour byte 7
older = codec.dump(history, "history", "original")
assert codec.load(older, "history") == history
```
