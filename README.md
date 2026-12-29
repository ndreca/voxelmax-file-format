# Voxel Max scene format

Read a voxel object, write an animation, or build a converter for Voxel Max. A `.vmax` scene is a directory. [The scene specification](SPEC.md) describes its manifest and object bytes. [The animation specification](docs/animation.md) explains how a track finds its scene node and how key times become motion.

## Try it with the beacon

The [Beacon scene](Samples/Beacon.vmax) contains a voxel lighthouse and a one-second loop. [Download the Beacon](Samples/Beacon.vmax.zip?raw=true) to try it in Voxel Max 1.5.58 or later. This download uses the original object encoding (scene version 4). The [compact archive](Samples/Beacon-compact.vmax.zip?raw=true) and unpacked source use scene version 6 for Voxel Max 1.5.59 or later. Both contain the same voxels, palette and animation. Its three position keys raise the tower by three voxel units and bring it back. Recreate the complete scene with Python 3.9 or later in a **new** directory:

```sh
python3 examples/make_beacon.py MyBeacon.vmax
```

Read `MyBeacon.vmax/scene.json` to find the tower's UUID. The same UUID is the position track's `targetID` in `animations.vmaxa`. Change the middle key's Z value and keep the first and last keys at zero. [Follow the file field by field](docs/animation.md)

## Choose a library

| Language | Start here | Reads | Writes |
| --- | --- | --- | --- |
| Swift | [Swift package](Package.swift) · [examples](docs/languages.md#swift) | Object contents, selections and active history in the compact, original and plist encodings, on Apple platforms. The app reads with this package. | The same files in all three encodings; `vmax-object` converts files. |
| C99 | [Single header](portable/c/vmax.h) · [example](portable/c/vmax_summary.c) | Whole scenes (directories and ZIP archives), palettes, animation, and object files in every encoding. No dependencies. | Object files in all three encodings, and whole scenes converted between compact and original. |
| Rust | [Cargo crate](portable/rust) · [example](portable/rust/examples/vmax_summary.rs) | The same as C. Depends on `serde_json` and `miniz_oxide`. | The same as C. |
| Python | [Python module](portable/python) · [generator](examples/make_beacon.py) | The same as C, with the standard library only (Python 3.9 or later). | The same as C. It is the reference the C and Rust writers are ported from. |

Every implementation inflates LZ4, LZFSE and LZVN and parses binary property lists itself, on Linux and macOS alike; none needs an Apple library. The C, Rust and Python writers write the same bytes as each other. They match Swift's bytes except inside LZ4 records (Apple's LZ4 encoder is not public), in about one LZVN block in a thousand, and in an original file whose LZFSE stream passes 1 MiB; in each case every reader reads the same voxels. [Installation, reading and writing in each language](docs/languages.md) · [Writing object files byte for byte](docs/writing.md) · [Speed and memory against Swift](docs/performance.md)

The readers bound the time and memory a hostile file can cost; a scene or history the app wrote past 1 GiB needs a larger `max_decoded` ([reader limits](interop/vectors/README.md#reader-limits)). On macOS an optional bridge, `VXSceneBridge`, exposes the Swift codec to C, Rust and Python ([Apple bridge](docs/languages.md#apple-bridge-optional)); nothing needs it.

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
| `presentation.json` | What a tap starts: clips, recordings and behaviors. Optional. |

## Verify an implementation

With a C99 compiler, Cargo and Python 3.9 or later, run:

```sh
python3 interop/check.py                                        # C, Rust and Python agree on the checked-in records
python3 interop/vectors.py python3 -I portable/python/vmax.py   # every vector read or refused as expected
python3 interop/hostile.py python3 -I portable/python/vmax.py   # hostile inputs refused fast and small
python3 interop/samples.py                                      # the Beacon in both encodings, read and rewritten
python3 interop/convert.py python3 -I portable/python/vmax.py  # conversions, round trips and scene conversion
```

Pass your own reader or writer command in place of the Python one. `interop/c_reader.py` builds the C header with sanitizers and fuzzes it. On macOS, `swift test -c release` checks the Swift package, and `python3 interop/convert.py --swift VMAX_OBJECT COMMAND` also compares every conversion with Swift's `vmax-object`. GitHub Actions runs all of these on Ubuntu and macOS.

To check your own scenes too, set `VXSCENE_CORPUS` to one or more folders of `.vmax` scenes, separated by `:`, before `swift test`. Without it, those tests are skipped.

`interop/convert_matrix.py` is a local acceptance tool, too slow for CI. It checks every writer against the other writers, against Swift and against every reader, over the vectors and any folder of scenes. On 8 December 2026 it ran over the test vectors, the app's 404 sample object files and its 43 test scenes. The writers were Python, C and Rust; the readers were those three, Swift, and a reader built from the app's own package. Results:

| Check | Result |
| --- | --- |
| Outputs written alike by the Python, C and Rust writers | 1,390 of 1,390 |
| Same bytes as Swift | 1,300; 88 differ only inside LZ4 records, 1 in an LZVN block, 1 in an LZFSE stream past 1 MiB ([writing](docs/writing.md)) |
| Inputs every reader refuses, which no writer converts | 58 of 58 |
| Conversions refused, as Swift refuses them | 8 of 8 |
| Outputs every reader reads back to the input's line | 1,390 of 1,390 |
| Round trips between encodings | 8,316 of 8,316 |
| Scenes converted, read back in both encodings and taken compact → original → compact → original | 43 of 43 |
| Damaged outputs read alike or refused by every reader | 998 of 1,000; Swift and the app read the other 2, damaged in a part of the property list they never reach ([SPEC §9](SPEC.md#9-original-encoding-v1)) |

Code, the Beacon sample in `Samples/` (the scene from `examples/make_beacon.py` and both downloads made from it) and the test vectors are [MIT licensed](LICENSE). The specifications and guides are [CC BY 4.0](LICENSE-SPEC). The repository contains no other artwork.
