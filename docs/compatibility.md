# Compatibility and zipped scenes

This page says which scene versions each Voxel Max release opens, when the app converts a scene to the compact encoding, and how scenes travel as ZIP archives. It was checked against the source of Voxel Max 1.5.58 and 1.5.59.

## Scene versions

`v` is the integer in `scene.json` ([SPEC §1](../SPEC.md#1-scene-directory)).

| `v` | Meaning | 1.5.58 | 1.5.59 |
| --- | --- | --- | --- |
| 0–2 | Early layouts. Version 2 stores `objects` as a flat array of ID and object pairs ([scene.json §11](scene-json.md#11-older-scenes)). | Opens | Opens; never converts |
| 3 | Scene with groups | Opens | Opens; the editor converts it to 6 |
| 4 | The usual scene in the original encoding | Opens | Opens; the editor converts it to 6 |
| 5 | Version 4 plus exact rotation endpoints in undo history | Opens | Opens; the editor converts it to 6 |
| 6 | Contents, saved selections and active snapshot history are compact | Refuses | Opens and writes |
| 7 and above | Not defined | Refuses | Refuses |

A reader must refuse a version it does not support before it changes anything ([SPEC §1](../SPEC.md#1-scene-directory)). Both releases do: an unknown `v` stops the scene from opening. Voxel Max 1.5.58 reports a version 6 scene with a general import error, not a version message.

## When Voxel Max 1.5.59 converts a scene

The app converts a scene to version 6 only when all of these hold:

1. The scene opens in the editor. Opening it in the Presenter, exporting it, previewing it in the gallery, compressing or sharing it, Quick Look and thumbnails, and importing it into another scene never convert.
2. `v` is 3, 4 or 5.
3. The app can write both the package and the folder that holds it. A read-only scene opens unchanged.

Conversion works on a copy of the package. It converts each object's contents, saved selection and `history{N}.vmaxhvsb`, and a `.scndata` file that holds voxel contents. It leaves every other file as it is, including `.vmaxhb`, `.vmaxhvsc`, palettes, animations and previews. It then changes only the digits of `v` in `scene.json`, decodes the copy to check it, and replaces the original in one step. If anything fails, the scene opens unconverted and the original is untouched. The app keeps no copy in the original encoding, so a converted scene no longer opens in 1.5.58.

Saving never changes the encoding and never lowers `v`. A scene below version 6 that was not converted, for example because it was read-only, keeps the original encoding when saved. A version 4 scene whose undo history gains exact rotation endpoints is saved as version 5.

## Zipped scenes

A scene package can also arrive as a ZIP archive, in two forms:

| Form | How Voxel Max recognises it |
| --- | --- |
| `Name.vmax.zip` | The file name ends in `.vmax.zip`. |
| `Name.vmax` as a single file | A `.vmax` that is a file, not a folder, and starts with the ZIP local header bytes `50 4B 03 04`. |

Entry names are UTF-8 when general-purpose flag bit 11 is set, and IBM code page 437 otherwise, as the ZIP specification says and as ZIPFoundation, the library Voxel Max uses, reads them. Readers decode each name before matching it against the names in `scene.json`, so `Caf\x82.vmaxb` without the flag is `Café.vmaxb`, while the UTF-8 bytes of `Café.vmaxb` without the flag are a different name ([vectors](../interop/vectors/limits)).

The end record must describe the central directory exactly: the directory starts at the end record's offset, holds the end record's number of entries, and ends where the end record starts, or where the Zip64 end record starts when there is one. Archives from Voxel Max and from ZIP tools always have this layout. The portable readers refuse an archive whose directory size or entry count disagrees, rather than guess which field is right ([vectors](../interop/vectors/limits)).

Both layouts open: entries at the archive root (`scene.json`, `contents.vmaxb`, …) or a single top-level folder ending in `.vmax`. If an archive holds several `.vmax` folders, which one opens is not defined; put one scene in each archive.

When opening a zipped scene, the app unzips it, copies the scene into the gallery as a new document and opens the copy. The archive itself is never changed. Opening the copy in the editor converts it as described above.

### What the app writes

The gallery's Compress action writes `Name.vmax.zip`:

- entries at the archive root, with no top-level folder, compressed with Deflate;
- only the visible objects and groups: hidden ones and their files are left out;
- a `scene.json` written from the app's model, the visible objects' contents and palette files, `.vxtex` textures, `animations.vmaxa`, and freshly rendered `QuickLook/` previews;
- no undo history and no saved selections;
- object files copied unchanged, so a version 6 scene gives a version 6 archive.

The app never writes a single-file ZIP `.vmax`, but it opens one. Its Quick Look extension previews a single-file ZIP `.vmax` from the first entry whose path contains `QuickLook/Thumbnail.png`. It does not preview `.vmax.zip` files.

### Writing archives

Writers should produce `Name.vmax.zip` with entries at the root, or with one top-level `Name.vmax/` folder as in the [samples](../Samples). Leave out history unless you carry the whole package unchanged.
