---
name: validate-scene
description: Check a Voxel Max .vmax scene (directory or .vmax.zip) against the specification and report every problem with the rule it breaks. Use when asked to validate, lint, check or debug a .vmax file, or to find out why Voxel Max will not open one.
---

# Validate a scene

Report problems; do not repair the file unless asked. For every problem give the file, what is wrong, and the rule it breaks (`SPEC.md §n` or `docs/<page>.md §n`).

## Steps

1. **Unpack.** For a `.vmax.zip` or a single-file ZIP `.vmax`, extract into a new empty folder. Check there is exactly one scene: at the root, or in one top-level `*.vmax/` folder ([compatibility](../../../docs/compatibility.md#zipped-scenes)).
2. **`scene.json`** ([scene-json](../../../docs/scene-json.md)):
   - It parses as UTF-8 JSON and has `v` and `objects`.
   - `v` is 0–6. Note which Voxel Max releases open it ([compatibility](../../../docs/compatibility.md#scene-versions)).
   - Every object has `id`, `data`, `hist`, `pal`, `t_p`, `t_s`, and `t_r` or `t_a`; every group has `id`, `t_p`, `t_r`, `t_s`.
   - IDs are unique UUIDs. Every `pid` names a group. No two objects, and no two groups, share `ind[2]`.
   - Colours are `#RRGGBBAA`. `ao`, `ag` and `vl` are in range.
3. **Files.** Every object's `data` file exists. List missing optional files (palette, history) as notes, not errors. List files no object refers to.
4. **Encoding.** Recognise each contents, selection and `.vmaxhvsb` file by its first bytes (SPEC §3). At `v` 6 all of them must be compact; below 6 all must be in the original encoding (SPEC §1). A mix is an error.
5. **Compact files.** Check the record framing and every checksum (SPEC §4). With the Swift package (`swift run`) or the bridge, decode each file fully.
   Without them, `python3 -I -c 'import sys; sys.path.insert(0, "portable/python"); import vmax_records as v; print(v.read(open(sys.argv[1], "rb").read()))' FILE` checks the framing.
6. **Palettes** ([palette](../../../docs/palette.md)): settings files are uncompressed binary property lists with `indices`, `current`, `name`, `type` and `transparency`; `colors` is a multiple of 4 bytes; a palette strip PNG is at most 256 × 1.
7. **History** ([history](../../../docs/history.md)): if an object's contents changed after its history was written, the history is stale; recommend deleting the object's three history files.
8. **Animation** ([animation](../../../docs/animation.md)): `animations.vmaxa` parses, `format_version` is supported, and every track's `targetID` names an object or group in `scene.json`.

## Report

Start with one line: "valid", or "N errors, M warnings". Then list errors (Voxel Max will refuse or misread the scene) before warnings (unusual but accepted) and notes.
