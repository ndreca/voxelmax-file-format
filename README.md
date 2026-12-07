# Voxel Max scene format

Read a voxel object, write an animation, or build a converter for Voxel Max. A `.vmax` scene is a directory. [The scene specification](SPEC.md) describes its manifest and object bytes. [The animation specification](docs/animation.md) explains how a track finds its scene node and how key times become motion.

## Try it with the beacon

The [Beacon scene](Samples/Beacon.vmax) contains a voxel lighthouse and a one-second loop. [Download the Beacon](Samples/Beacon.vmax.zip?raw=true) to try it in Voxel Max 1.5.58 or later. This download uses the original object encoding (scene version 4). The [compact archive](Samples/Beacon-compact.vmax.zip?raw=true) and unpacked source use scene version 6 for Voxel Max 1.5.59 or later. Both contain the same voxels, palette and animation. Its three position keys raise the tower by three voxel units and bring it back. Recreate the complete scene with Python 3.9 or later in a **new** directory:

```sh
python3 examples/make_beacon.py MyBeacon.vmax
```

Read `MyBeacon.vmax/scene.json` to find the tower's UUID. The same UUID is the position track's `targetID` in `animations.vmaxa`. Change the middle key's Z value and keep the first and last keys at zero. [Follow the file field by field](docs/animation.md)

## Choose a library

| Language | Start here | What you can do |
| --- | --- | --- |
| Swift | [Swift package](Package.swift) · [examples](docs/languages.md#swift) | Decode and encode object contents, selections and history snapshots on Apple platforms. Read voxel spans, palette/layer bytes, metadata and masks. Convert between compact and original files. |
| C99 | [Single header](portable/c/vmax.h) · [example](portable/c/vmax_summary.c) | Read scenes, object files in every encoding, palettes and animations with no dependencies. Inspect and write compact records. Link the optional Apple codec to encode complete object files through the same header. |
| Rust | [Cargo crate](portable/rust) · [example](portable/rust/examples/inspect.rs) | Read borrowed record payloads and write compact files with the standard library. The optional `apple-codec` feature adds full object conversion. |
| Python | [Python module](portable/python) · [generator](examples/make_beacon.py) | Inspect and write compact records with the standard library. Use `json` to work with animation. The optional Apple codec exposes complete objects and histories as Python dictionaries, lists and bytes. |

The portable APIs verify record framing and stored checksums. Their payloads stay compressed when the file says LZ4 or LZFSE. The Apple codec expands those records and interprets snapshot data. The original encoding uses LZFSE-compressed binary plists. [Installation, reading and writing in each language](docs/languages.md) · [Writing object files byte for byte](docs/writing.md)

The C, Rust and Python readers run on Linux and macOS but cannot inflate LZ4 or LZFSE themselves, so they decline the original encoding with an error that points to the Apple codec. The compact Beacon keeps its metadata raw, so Python reads its voxels with `plistlib`. Files saved by Voxel Max usually compress that record with LZFSE. C and Rust hand you the stored bytes and include no property-list, PNG or JSON parser. The Swift package and the Apple codec need macOS, iOS or Mac Catalyst.

## Readers in other languages

Readers in more languages are welcome, in this repository under `portable/<language>/` or in your own. [The reader guide](.agents/skills/implement-reader/SKILL.md) gives the reading order through the specification and the definition of done that each one must meet. Open a [New language reader](https://github.com/ndreca/voxelmax-file-format/issues/new?template=new-language-reader.yml) issue first so work is not duplicated. [CONTRIBUTING](CONTRIBUTING.md) says what else is welcome, including tools that use the format and how to work with an AI assistant.

| Language | Where | Reads (Beacon only, or app scenes) | Writes | Maintainer |
| --- | --- | --- | --- | --- |
| *Yours here* | | | | |

## What's in a scene?

| File | Role |
| --- | --- |
| `scene.json` | Objects, groups, parent relationships, references, rest transforms and scene settings. |
| `contents*.vmaxb` | Object voxels and metadata. Saved selections also use this encoding. Instances can share contents. |
| `history*.vmaxhvsb` | Active undo snapshots. Other history files have their own layouts. |
| `animations.vmaxa` | Clips, tracks, keys, markers and playback assignments. Its version is independent of the scene version. |

## Verify a reader

Run `python3 interop/check.py` with a C99 compiler and Cargo. It checks the same checked-in beacon and history bytes with three independent implementations, including corrupt and truncated input. Then run `python3 interop/samples.py`. It reads both Beacon downloads and the unpacked scene, compares voxel positions, colour indices, palette and animation with [the shared summary](interop/vectors/beacon-summary.txt), and reads back the files that Python, C and Rust write. On macOS, pass the path of `libVXSceneBridge.dylib` to `samples.py` to include the original encoding and the Swift writer; `swift test` checks the same summary in Swift. GitHub Actions runs these checks on Ubuntu and macOS. On macOS, also run:

```sh
swift test -c release
swift build -c release --product VXSceneBridge
python3 interop/test_bridge.py "$(swift build -c release --show-bin-path)/libVXSceneBridge.dylib"
```

To check your own scenes too, set `VXSCENE_CORPUS` to one or more folders of `.vmax` scenes, separated by `:`, before `swift test`. Without it, those tests are skipped.

Code, the Beacon sample in `Samples/` (the scene from `examples/make_beacon.py` and both downloads made from it) and the test vectors are [MIT licensed](LICENSE). The specifications and guides are [CC BY 4.0](LICENSE-SPEC). The repository contains no other artwork.
