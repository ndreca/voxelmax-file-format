# Palettes

Each object has a palette of 255 colours and 8 material layers. This page describes the palette settings file, the palette strip PNG, and how a voxel's two bytes choose its colour and material. The rules were checked against the source of Voxel Max 1.5.59.

## File names

An object's `pal` key in `scene.json` always names a PNG, for example `palette3.png`. The settings file name replaces `.png` with `.settings.vmaxpsb`: `palette3.settings.vmaxpsb`. A scene can hold either file or both: many scenes keep their colours in the PNG and the rest of the palette in a settings file without `colors`. When Voxel Max saves a palette, it writes the colours into the settings file and deletes the PNG. Instances that share a contents file share its palette.

## Settings file

`palette{N}.settings.vmaxpsb` is an **uncompressed** binary property list (it starts with `bplist00`). Unlike the contents and history files, it is not LZFSE-compressed. Its root is a dictionary.

A key marked required must be present, or the app rejects the whole file and falls back as described under [Reading](#reading).

| Key | Plist type | Required | Meaning |
| --- | --- | --- | --- |
| `colors` | data | no | Colours, 4 bytes per entry (R, G, B, A), in palette index order. The app writes 255 entries (1,020 bytes). A reader takes at most as many entries as the palette has and ignores the value unless its length is a multiple of 4. The bytes are sRGB-encoded. |
| `indices` | array of integers | yes | The palette indices (0–254) in use. Unordered. The app recomputes it from `lc`. |
| `lc` | data | no | Layer usage: byte *i* describes palette index *i*, and bit *k* is set when material layer *k* (0–7) uses that colour. Normally 256 bytes; may be empty. |
| `current` | integer | yes | Selected palette index, 0–255. |
| `name` | string | yes | Palette name, for example `Palette #1`. |
| `type` | integer | yes | `0` voxel palette, `1` object palette, `2` scene palette. |
| `transparency` | real | yes | Palette-level transparency. The app writes 1 by default. |
| `r` | integer | no (0) | Colour range width used by the range tools. |
| `rt` | string | no (`n`) | Range type: `n` manual, `l` low, `m` medium, `h` high. |
| `cmt` | string | no (`ng`) | Colour mix type. The app writes one of `n r v w p`, `ng rg vg wg pg`, `nd rd vd wd pd` or `ndg rdg vdg wdg pdg`, and also reads the obsolete `u`, `dg` and `dr`. Any other value makes the file unreadable. |
| `ali` | string | no | Active material layer, `"0"`–`"8"`. |
| `materials` | array of dictionaries | no | One entry per material layer `"1"`–`"8"`, sorted (below). |
| `voxmats` | array of dictionaries | no | Per-colour materials imported from MagicaVoxel (below). Written only when not empty. |

Older files can also carry `ls` at the root and `tc` in each `materials` entry; the app ignores both. Older files can hold `colors` as an `NSKeyedArchiver` archive of a colour array; such data starts with `bplist00`. The app reads that form but never writes it. Writers use the 4-byte form.

### `materials` entries

| Key | Type | Required | Meaning |
| --- | --- | --- | --- |
| `mi` | string | yes | The layer this entry configures, `"1"`–`"8"`. |
| `sic` | real | yes | Self-illumination, 0–20. |
| `mc` | real | yes | Metalness, 0.1–0.9. |
| `rc` | real | yes | Roughness, 0.1–0.9. |
| `md` | dictionary | no | Medium: `t` transmission 0–1, `i` index of refraction 1–3, `a` anisotropy −1–1. All three are required when `md` is present. |
| `sh` | boolean | no (true) | Casts shadows. |
| `nm` | string | no | Layer name. |

The app rounds these reals to three decimals when it writes them.

### `voxmats` entries

Each entry carries a MagicaVoxel material: `id` the colour, `tp` the type (`d` diffuse, `m` metal, `g` glass, `e` emit, `c` cloud, `b` blend), and the values `ap` alpha, `mt` metal, `rg` rough, `io` index of refraction, `em` emit, `fl` flux, `ld` LDR, `dn` density, `md` media and `ph` phase. `id` may count from 0 or from 1: if any entry has `id` 0 the list counts from 0, otherwise `id` 1 is palette index 0. Treat `voxmats` as opaque unless you import MagicaVoxel materials; carry it through unchanged.

## From voxel bytes to colour and material

A voxel is a layer byte followed by a colour byte ([SPEC §2](../SPEC.md#2-coordinates-and-voxel-bytes)).

1. A colour byte of 0 is empty. A colour byte `c` from 1 to 255 is palette index `c − 1`, whose colour is bytes `4(c−1)` to `4(c−1)+3` of `colors`.
2. The material layer is `L & 7` for layer byte `L`. Layer bytes 8–15 are the same layers, selected. Layer `L & 7` uses the `materials` entry whose `mi` is `(L & 7) + 1`.
3. When `voxmats` is present, materials come from `voxmats` per colour instead of per layer.

## Palette strip

`palette{N}.png` holds the colours of scenes that have not been saved by a current app.

- A PNG is a palette strip when it is at most 256 pixels wide and exactly 1 pixel high. Pixel *x* is palette index *x*, colour byte `x + 1`. The first 255 pixels are used.
- Any other image is treated as a picture: its colours are reduced and sorted into a palette. Write only 1-pixel-high strips.
- The app still writes 256 × 1 strips (index 255 padded with zero) for copies, imports and the pasteboard, but whenever it saves a palette into a scene it writes the settings file and deletes the PNG.

## Reading

1. If the settings file exists and decodes, it wins. The PNG is used for colours only when the settings file has no `colors`.
2. If the settings file is missing or unreadable and a palette strip exists, the app starts from its default palette and takes the colours from the strip. Material settings are lost.
3. If neither is usable, the object still opens with a built-in palette.

Readers take colours from `colors` when present and from the palette strip otherwise. Writers should write `colors` in the settings file and no PNG.
