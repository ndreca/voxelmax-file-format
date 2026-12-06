# Undo history and other package files

Undo history, imported meshes and their textures are private to Voxel Max. This page says what each file holds, what other tools should do with it, and what the app does when it is missing. The rules were checked against the source of Voxel Max 1.5.59.

## History is private to the app

Readers may ignore every history file. Writers follow these rules:

- **A writer that changes an object's contents or saved selection** deletes that object's `history{N}.vmaxhb`, `history{N}.vmaxhvsb` and `history{N}.vmaxhvsc`. The app does not check history against contents, so stale history would make undo apply steps recorded against the old voxels. Instances that share a contents file share its history.
- **A writer that adds, removes or reparents objects or groups** deletes `scene.vmaxhb`. If it leaves `objects` empty on purpose, it sets `oie` to `true` in `scene.json`; otherwise the app rebuilds the object list from `scene.vmaxhb`.
- **A writer that changes nothing** carries every history file through byte for byte.
- **A converter** may convert `history{N}.vmaxhvsb` with the scene ([SPEC §11](../SPEC.md#11-conversion-and-determinism)). It leaves `.vmaxhb` and `.vmaxhvsc` unchanged.

A package without history is normal. The app produces one itself: when the user turns off saving history, the app deletes these files on save, and its own scene export copies no history.

## What the app does

- A missing `.vmaxhb` gives the object a new, empty history.
- A missing `.vmaxhvsb` or `.vmaxhvsc` loads no snapshots. When undo steps then point at snapshots that are not present, the app discards the sessions up to the newest such step, or the whole history if steps are still missing.
- A history file whose container or session list cannot be decoded stops the object from opening for editing; a session whose steps cannot be decoded is kept with no steps. Delete history rather than leave a damaged file.

## Files

| File | Container | Converted with the scene |
| --- | --- | --- |
| `history{N}.vmaxhb` | LZFSE-compressed binary property list | No |
| `scene.vmaxhb` | LZFSE-compressed binary property list | No |
| `history{N}.vmaxhvsb` | Compact snapshot file ([SPEC §4–8](../SPEC.md#4-compact-record-framing)) or, in the original encoding, an LZFSE-compressed binary property list | Yes |
| `history{N}.vmaxhvsc` | **Uncompressed** binary property list | No |

All three object file names derive from the object's `hist` name in `scene.json` ([scene.json §7](scene-json.md#7-file-names-derived-from-data-hist-and-pal)).

### Session archives: `.vmaxhb`

After LZFSE decompression the root is a dictionary with `asid`, the active session ID, and `sessions`, an array of undo sessions. Each session has `sid` (its ID), `steps` (edit steps), `snapshots` (references `{c, s, t}`: chunk, session and snapshot type, into the snapshot files), and optionally `ssnapshots` and `osnapshots` (scene and object snapshots). The contents of `steps`, `ssnapshots` and `osnapshots` change with app features and are not specified.

### Active snapshots: `.vmaxhvsb`

Snapshots of the current batch. Sessions are batched by 100: a session's batch is `floor(sid / 100)`. In the original encoding the root is an array of snapshot entries ([SPEC §9](../SPEC.md#snapshot-entries)); in the compact encoding it is an `OSNP` file. Redo snapshots are not saved.

### Older batches: `.vmaxhvsc`

The root is an array of batch dictionaries:

| Key | Type | Meaning |
| --- | --- | --- |
| `d` | data | An LZFSE-compressed binary property list whose root is an array of snapshot entries in the **original** encoding ([SPEC §9](../SPEC.md#snapshot-entries)). Never compact. |
| `bid` | array of 3 integers | The batch number, then the lowest and highest session IDs in it. |
| `ids` | array of dictionaries | The `{c, s, t}` reference of every snapshot in `d`, sorted by session, then type, then chunk. |

When it loads, the app moves snapshots of older batches from `.vmaxhvsb` into `.vmaxhvsc`, so a save can move data between the two files.

## Imported meshes and textures

Meshes imported from other formats are stored as Apple object archives. Treat them as opaque and carry them through unchanged.

- **`contents{N}.scndata`** normally holds an LZFSE-compressed `NSKeyedArchiver` archive of the mesh geometry and a map from material properties to texture IDs. An object whose `data` ends in `.scndata` is an imported mesh. A `.scndata` file can instead hold voxel object contents: the app treats it as contents when it starts with the compact contents header, or when it starts with `bvx` and its decompressed bytes do not contain `NSKeyedArchiver`. A converter converts only such files, and only the contents file: that object's selection and `.vmaxhvsb` stay in the original encoding, so in this one case a version 6 scene can hold original-encoding files.
- **`<id>.vxtex`** is an uncompressed `NSKeyedArchiver` archive of one texture, named by a UUID.
- **`trsc`** in `scene.json` maps each `.scndata` contents name to the ordered list of texture IDs it uses. A tool that copies, renames or drops an imported mesh updates `trsc` and copies, renames or drops the matching `.vxtex` files.
