---
name: implement-reader
description: Add a reader (and optionally a writer) for Voxel Max .vmax scenes in a new programming language, validated against the Beacon samples and the interop vectors. Use when asked to port, implement or write a .vmax reader, parser, importer or library in a language this repository does not have yet.
---

# Implement a reader in a new language

The goal is a small library plus a command-line program in your language that reads a `.vmax` scene and prints the **Beacon summary**. The reader is done when that summary is byte-identical to `interop/vectors/beacon-summary.txt` for both Beacon archives.

Before starting, check the README's "Readers in other languages" list and the open issues, so you do not duplicate work, and open a "New language reader" issue.

## 1. Read the specification in this order

Read each part before writing the code for it. The specification is normative: if a library in this repository disagrees with it, follow the specification and report the difference (`report-spec-issue`).

1. `SPEC.md` §1, the scene directory: `scene.json`, object file names, scene versions. Then [docs/compatibility.md](../../../docs/compatibility.md) for ZIP archives and versions, and the root, object and file-name sections of [docs/scene-json.md](../../../docs/scene-json.md).
2. `SPEC.md` §2, coordinates and voxel bytes.
3. `SPEC.md` §3, recognising an object file by its first bytes.
4. `SPEC.md` §4, compact record framing, including checksums. Implement this exactly; it is where most bugs are.
5. `SPEC.md` §9, the original encoding, in particular "Legacy chunk arrays": the Beacon keeps its voxels there.
6. [docs/palette.md](../../../docs/palette.md): the palette strip PNG and the settings file.
7. [docs/animation.md](../../../docs/animation.md): clips, tracks and keyframes.
8. Later, for full snapshot contents: `SPEC.md` §5–§8 and §10.

`interop/beacon_summary.py` is a short reference that produces the summary, and `portable/python/vmax_records.py` is a reference for the record framing. Read them to check your understanding, not instead of the specification.

## 2. Build it in this order

1. **Open a scene.** Accept a `.vmax` directory and a `.vmax.zip` archive. In an archive the scene is either at the root or in one top-level `*.vmax/` folder.
2. **Parse `scene.json`.** Find the single object, its `data` (contents file), `pal` (palette PNG) and `id`.
3. **Recognise the contents file** by its first bytes (SPEC §3):
   - **Compact** (starts with `VXC`): read the records (SPEC §4), verify every checksum, and take the `META` record. In the Beacon it is stored uncompressed (codec `RAW`). Its payload is a binary property list.
   - **Original** (starts with `bvx`): the whole file is an LZFSE-compressed binary property list. LZFSE is Apple's open-source compressor; its reference implementation is [github.com/lzfse/lzfse](https://github.com/lzfse/lzfse). Use a library or binding if your language has one. A stream can mix `bvx2` (LZFSE), `bvxn` (LZVN, used for small inputs), `bvx-` (stored) and `bvx$` (end) blocks; the Beacon uses only `bvx2`, so test the others separately. A compact-only reader may decline this encoding instead, with an error that says the file uses the original encoding, as the C, Rust and Python readers here do.
4. **Parse the binary property list.** Use a library if your language has one; otherwise write a reader for the `bplist00` format, whose reference is `CFBinaryPList.c` in Apple's open-source CoreFoundation.
5. **Decode the voxels** from the metadata's legacy `chunks` and `voxels` arrays (SPEC §9): each chunk is 32³ voxels in Morton order; colour byte 0 is empty, and colour byte `c` is palette index `c − 1`. A chunk whose record has w = 1 is extended: two bytes per position, layer then colour.
6. **Read the palette** from the PNG named by `pal` (one row of RGBA, palette index *i* at pixel *i*).
7. **Read `animations.vmaxa`** (JSON) for the clip, its track and keyframes, and the `scene_composition` entry.
8. **Print the summary** in exactly the format of `interop/vectors/beacon-summary.txt`. `interop/beacon_summary.py` defines every line, sort order and number format: numbers are formatted like Python's `format(value, "g")` (up to six significant digits, no trailing zeros), voxels are sorted by x, y, z, then colour, and the voxel hash is SHA-256 over lines `"x y z c\n"`. Apply the documented defaults for optional fields such as `start_time` (0) and `playback_speed` (1).

## 3. Definition of done

All of these must hold, run from the repository root:

1. `your-reader Samples/Beacon-compact.vmax.zip` prints output identical to `interop/vectors/beacon-summary.txt` (compact encoding).
2. `your-reader Samples/Beacon.vmax` prints identical output (the unpacked scene, also compact).
3. `your-reader Samples/Beacon.vmax.zip` prints identical output (original encoding), or, for a compact-only reader, exits non-zero with an error saying the file uses the original encoding.
4. These contents files are rejected with an error, a non-zero exit code and nothing on standard output: the compact contents truncated to its first 6 bytes, and a file of exactly 12 bytes whose hexadecimal form is `5658431a82616263c3455957` (write the bytes, not the text). That file has valid framing and a valid checksum but holds only an index record, and an object contents file needs exactly one `META` record (SPEC §4).
5. A flipped byte inside a compact record fails its checksum.

**Scope.** These checks prove a reader handles the Beacon. Scenes saved by Voxel Max usually also compress `META` with LZFSE, store voxels in `SIDX`/`SDAT` records (SPEC §5–§8) and keep colours in a palette settings file ([palette](../../../docs/palette.md)). Say in the README table which of these your reader handles.

Check 1–3 with `diff <(your-reader Samples/Beacon-compact.vmax.zip) interop/vectors/beacon-summary.txt` and so on. For checks 4 and 5, copy `Samples/Beacon.vmax` to a new folder and replace its `contents.vmaxb`, or give your program an option that reads a single contents file, as `interop/samples.py` does with the other readers.

## 4. Submit it

- Put the code under `portable/<language>/`, with a short README showing how to build and run it, using only the language's standard toolchain.
- Add your language to the README's "Readers in other languages" table.
- Commit with `git commit -s` and an `Assisted-by:` trailer if an assistant helped (see AGENTS.md).
- If adding the reader to CI is practical, say so in the pull request; maintainers wire it into `interop/samples.py`.

A reader that also writes is welcome: its output must be read back identically by `python3 -I interop/samples.py` and must open in Voxel Max.
