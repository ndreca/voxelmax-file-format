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

For the full codec on macOS, build once and link the same header to the SwiftPM dynamic library:

```sh
swift build -c release --product VXSceneBridge
LIB="$(swift build -c release --show-bin-path)"
cc -std=c99 portable/c/convert.c -L"$LIB" -lVXSceneBridge -Wl,-rpath,"$LIB" -o history-plist
./history-plist interop/vectors/one-voxel.vmaxhvsb > history.plist
```

Call `vmax_convert(kind, output, input, length, &out, &out_length)` for contents or history. Choose compact, original or binary plist output. On success, release the returned buffer with `vmax_release`.

## Rust

Use the crate in place, or add `vmax-records = { path = "path/to/portable/rust" }` to your Cargo dependencies. The portable crate has no external dependencies.

```rust
let bytes = std::fs::read("Samples/Beacon.vmax/contents.vmaxb")?;
let file = vmax_records::read(&bytes)?;
for record in &file.records {
    println!("record {} has {} stored bytes", record.record_type, record.stored.len());
}
let encoded = vmax_records::write(&file)?;
```

Run the [complete example](../portable/rust/examples/inspect.rs) with `cargo run --manifest-path portable/rust/Cargo.toml --example inspect -- Samples/Beacon.vmax/contents.vmaxb`. To decode the complete history on macOS, build the Swift bridge and set `LIB` as in the C instructions, then run:

```sh
RUSTFLAGS="-L native=$LIB" DYLD_LIBRARY_PATH="$LIB" cargo run --quiet \
  --manifest-path portable/rust/Cargo.toml --features apple-codec --example decode \
  -- interop/vectors/one-voxel.vmaxhvsb > history.plist
```

## Python

Install locally with `python3 -m pip install ./portable/python` or set `PYTHONPATH=portable/python` for a source checkout. Python 3.9 or later is sufficient for the portable module.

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

For an arbitrary supported object, use the optional Apple bridge to decompress records, unpack snapshots and preserve conversion metadata. The same call accepts original and compact input.

```python
from vmax_object import ObjectCodec

codec = ObjectCodec("/path/to/libVXSceneBridge.dylib")
history = codec.load(Path("interop/vectors/one-voxel.vmaxhvsb").read_bytes(), "history")
print(history[0]["s"]["ds"])  # layer 3, colour byte 7
older = codec.dump(history, "history", "original")
assert codec.load(older, "history") == history
```

When copying a complete scene, preserve other files, unknown fields and shared references. Stage changes in a new package and update its scene version only after every required conversion succeeds.
