# scene.json

This page describes `scene.json`, the scene record at the root of a `.vmax` package. It also covers the object metadata stored inside each contents file, because a writer needs both to add an object. Read [SPEC §1](../SPEC.md#1-scene-directory) first.

The rules below were checked against the source of Voxel Max 1.5.59. Where the app accepts more than it writes, this page says so; writers should produce what the app writes.

## 1. Encoding

- The app writes `scene.json` with `JSONEncoder`, sorted keys, and the "extended wrapper" flag set. That flag adds the cached bounds keys `e_c`, `e_mi` and `e_ma` to every object and group.
- `v` is the scene version, 0 to 6. Voxel Max 1.5.59 refuses any other value ([compatibility](compatibility.md#scene-versions)).
- Vectors are JSON arrays: `[x, y, z]` for 3-vectors and `[x, y, z, w]` for 4-vectors. Integer vectors (`ind`) hold integers.
- IDs are UUID strings.
- Every number must be finite as a double. Swift's JSON decoders reject `1e400`, a 400-digit integer, `NaN` and `Infinity`, so the scene doesn't open. Readers treat such a `scene.json` as invalid, and such an `animations.vmaxa` as unreadable.
- Colours are strings starting with `#`. The reader accepts 3, 4, 6 or 8 hex digits. With 8 digits the order is `RRGGBBAA`. The writer always writes 8 upper-case digits, for example `#151313FF`.
- The writer rounds most root renderer settings to three decimals.
- When the app saves, it rebuilds `scene.json` from its model. It writes only the keys listed below.

## 2. Root object

**Required to load:** `v` and `objects`. Every other root key is optional.

| Key | JSON type | Meaning | When omitted | Written |
| --- | --- | --- | --- | --- |
| `v` | integer | Scene version. | Required. | Always. |
| `objects` | array | Voxel and mesh objects (§3). For `v` 2, see §11. | Required. | Always. |
| `groups` | array | Groups (§4). | `[]` | When not empty. |
| `outlineOrder` | array of `{"p": UUID?, "c": [UUID]}` | Outliner order of the children `c` of parent `p`. `p` absent means the top level. | `[]` | When not empty. |
| `cam` | object | Scene camera (§5). | A default camera. | Always. |
| `ao` | integer | Active object: offset into the written `objects` array. | none | When set. |
| `ag` | integer | Active group: offset into `groups`. | none | When set. |
| `vl` | integer | Viewing level: `-1` for the top level, otherwise an offset into `groups`. | none | When set. |
| `af` | string | Active face: `f`, `r`, `ba`, `l`, `t`, `bt`. | `bt` (bottom). | Always. |
| `trsc` | object | Map from a contents file name to an ordered list of texture IDs (`<id>.vxtex` files). | `{}` | When not empty. |
| `background` | string (colour) | Background colour. | App setting. | Always. |
| `lcolor` | string (colour) | Light colour. | App setting. | Always. |
| `sat`, `cont`, `tint`, `temp` | number | Saturation, contrast, tint, temperature. | App setting. | Always. |
| `lint`, `aint`, `eint`, `shadowint` | number | Light, ambient, emission and shadow intensity. | App setting. | Always. |
| `graint`, `vigint`, `vigpow` | number | Grain, vignetting intensity and power. | App setting. | Always. |
| `bloomint`, `bloomthr`, `bloombrad` | number | Bloom intensity, threshold, blur radius. | App setting. | Always. |
| `outlineint`, `outlinesz` | number | Outline intensity and size. | App setting. | Always. |
| `ssr` | boolean | Screen-space reflection. | App setting. | Always. |
| `nrn` | boolean | Scene needs a rename. | `false` | Only when `true`. |
| `sp` | boolean | Selecting picks parts. | `false` | Only when `true`. |
| `oie` | boolean | The user removed every object on purpose. | `false` | Only when `objects` is empty and this is set. |

Renderer settings ("App setting") come from the caller's current renderer settings when absent. A value of the wrong type is ignored, not an error. Their units and ranges are not documented here.

If `objects` is empty and `oie` is not `true`, the app tries to rebuild the object list from `scene.vmaxhb` and the `contents*.vmaxb` files present.

## 3. Objects

**Required to load:** `id`, `data`, `hist`, `pal`, `t_p`, `t_s`, and either `t_r` or `t_a`. A missing required key makes the whole `scene.json` fail to decode.

| Key | JSON type | Meaning | When omitted | Written |
| --- | --- | --- | --- | --- |
| `id` | string (UUID) | Object ID. | Required. | Always. |
| `data` | string | Contents file, for example `contents.vmaxb` or `contents3.vmaxb`. A `.scndata` name marks an imported mesh. | Required. | Always. |
| `hist` | string | Object history file, `history{N}.vmaxhb`. The `.vmaxhvsb` and `.vmaxhvsc` names are derived from it (§7). | Required. | Always. |
| `pal` | string | Palette name, `palette{N}.png` (§7). | Required. | Always. |
| `t_p` | `[x,y,z]` | Translation in the parent's space. | Required. | Always. |
| `t_r` | `[x,y,z,angle]` | Axis-angle rotation. Elements 0–2 are the axis. Element 3 is the angle in radians. The app writes `[0,0,0,0]` for no rotation. | Use `t_a`. | Always. |
| `t_a` | `[x,y,z]` | Obsolete. Euler angles in radians, as SceneKit `eulerAngles`. Read only when `t_r` is absent. | Use `t_r`. | Never. |
| `t_s` | `[x,y,z]` | Scale. | Required. | Always. |
| `t_al` | string | Alignment: `a` (axis) or `f` (free). | `f` | Always. |
| `t_pf` | string | Pivot face, `"0"`–`"8"`: front, right, back, left, top, bottom, centre X, centre Y, centre Z. | `"8"` (centre Z). | Always. |
| `t_pa` | string | Pivot alignment on that face, `"0"`–`"8"`: top-left … bottom-right. | `"4"` (centre). | Always. |
| `t_po` | `[x,y,z]` | Pivot offset, added to the centre before the pivot is chosen. | `[0,0,0]` | When not zero. |
| `t_prp` | `[x,y,z]` | Fixed pivot reference position, used for imported joints. Must be finite. | none | When set. |
| `pid` | string (UUID) | Parent group. | Top level. | When set. |
| `ind` | `[x,y,z]` integers | Index (§6). | Next counter value (see §6). Always write it. | Always. |
| `n` | string | Display name. | none | When set. |
| `s` | boolean | Selected. | `false` | Only when `true`. |
| `h` | boolean | Hidden. | `false` | Only when `true`. |
| `ik`, `ikd` | boolean | Inverse kinematics on; IK keeps direction. | `false`, none | `ik` when `true`; `ikd` when set. |
| `e_c` | `[x,y,z]` | Cached centre in the object's voxel space (§9). | `[0,0,0]` | Always. |
| `e_mi`, `e_ma` | `[x,y,z]` | Cached bounds relative to `e_c`. | `[0,0,0]` | Always. |
| `e_cm`, `e_cmv` | `[x,y,z]`, integer | Centre of mass, and its version. `e_cm` is read only when `e_cmv` is 2. | none | When known. |
| `e_vc` | integer | Voxel count. | `0` | When above 0. |
| `e_vm` | number | Mass. | Voxel count. | When above 0 and different from `e_vc`. |

Note that an object's name key is `n`, while a group's is `name`.

The app recomputes `e_c`, `e_mi` and `e_ma` from the meshed geometry when it builds the object. They are caches.

## 4. Groups

**Required to load:** `id`, `t_p`, `t_r`, `t_s`. Groups have no `t_a` fallback.

Groups use the object keys `id`, `pid`, `ind`, `s`, `h`, `t_p`, `t_r`, `t_s`, `t_al`, `t_pf`, `t_pa`, `t_po`, `t_prp`, `e_*`, `ik` and `ikd` with the same meaning, defaults and write rules as §3. They have no `data`, `hist` or `pal`. Group-only keys:

| Key | JSON type | Meaning | When omitted | Written |
| --- | --- | --- | --- | --- |
| `name` | string | Display name. | none | When set. |
| `groupType` | string | `group`, `geometry` or `bone`. An unknown value reads as `group`. | `group` | When not `group`. |
| `ikl` | object | IK joint limit. Not specified; carry it through unchanged. | none | When set. |
| `ikb` | `[x,y,z]` | IK bend direction. | none | When set. |

## 5. Camera (`cam`)

The root `cam` key is optional. If present, it needs `wa`, `ha`, `px`, `py` and `z`.

| Key | JSON type | Meaning | When omitted |
| --- | --- | --- | --- |
| `wa`, `ha`, `da` | number | Camera angles (width, height, depth). | `wa`, `ha` required; `da` keeps the default. |
| `aq` | `[x,y,z,w]` | Exact camera orientation quaternion. Takes precedence over the angles. | Angles are used. |
| `lwa`, `lha`, `lda` | number | Light angles. | Defaults. |
| `px`, `py` | number | Camera pan position. | Required. |
| `z` | number | Zoom. | Required. |
| `zf` | number | Zoom scale factor used to write `z`. If absent in an orthographic or isometric scene, a legacy factor is assumed. | Legacy factor. |
| `o` | `[x,y,z]` | Orbit origin. | Default. |
| `op` | boolean | Orthographic projection. | The caller's setting. |

The writer writes every key above. Angle units are not traced here.

## 6. `ind` and ordering

`ind` is `[x, y, z]`. The reader keeps a supplied `ind` unchanged and moves its counter past `z`. A missing `ind` gets the next counter value in array order, which can collide with a `z` given explicitly to a later object. Always write `ind`. Object counters start at `[0,0,0]` and group counters at `[0,1,0]`.

Only `z` takes part in ordering and identity:

- Objects and groups sort by `ind[2]`. On save the app writes `objects` and `groups` sorted that way, so the input array order is not preserved.
- Scene node keys are built from `ind[2]`.
- The reader does not detect two objects, or two groups, with the same `z`. Give each object and each group its own `z`.
- `ao`, `ag` and `vl` are offsets into these sorted arrays.
- Outliner order among siblings comes from `outlineOrder`, not `ind`.

## 7. File names derived from `data`, `hist` and `pal`

The app's own names: index 0 has no number (`contents.vmaxb`, `palette.png`, `history.vmaxhb`), index N appends N. Other names are found by string replacement:

| Derived file | Rule |
| --- | --- |
| Selection | `data` with `.vmaxb` replaced by `.selection.vmaxb`. |
| Palette settings | `pal` with `.png` replaced by `.settings.vmaxpsb`. |
| Active snapshots | `hist` with `.vmaxhb` replaced by `.vmaxhvsb`. |
| Compressed batches | `hist` with `.vmaxhb` replaced by `.vmaxhvsc`. |

Keep these suffixes. A name without the suffix gives a derived name equal to the original.

Names match exactly, byte for byte, in a directory as in a ZIP: on a case-insensitive filesystem, `Contents.vmaxb` does not name `contents.vmaxb`. In a directory scene, a named file counts only if, after following symbolic links, it is a regular file. Readers treat a FIFO, a device or a folder as missing and never open it. In a ZIP scene, names match after decoding ([zipped scenes](compatibility.md#zipped-scenes)).

**`pal`.** Every code path that names a new object's palette uses `paletteFileName`, so `pal` always ends in `.png`. The PNG itself is a legacy file:

- On load the app reads both files. A settings file that decodes wins. Otherwise a PNG palette strip is loaded into the default palette. With neither, it uses the built-in palette.
- On save, for each palette the app holds, it deletes `palette{N}.png` and writes `palette{N}.settings.vmaxpsb` if the palette changed, the settings file is missing, or the PNG exists. The URL variant always deletes the PNG.
- `scene.json` keeps naming the `.png` after the PNG is gone.
- Palettes are keyed by `data`, so instances sharing a contents file share a palette.

## 8. Object metadata inside the contents file

`eo`, `cam` and `snapshots` are **not** `scene.json` keys. They belong to the binary property list at the start of each `contents{N}.vmaxb`: the whole LZFSE-compressed plist in the original encoding, or the META record in the compact encoding (SPEC §4, §9). Keys: Write: Read:

| Key | Type | Meaning | When omitted | Written |
| --- | --- | --- | --- | --- |
| `v` | integer | Contents version. **Write 4.** Below 4 the reader requires the obsolete `chunks` and `voxels` instead of `snapshots`. | 0, which then requires `chunks` and `voxels`. | Always. |
| `cam` | dictionary | Object editor camera, same keys as §5. | **Required.** Skipped only for export. | Always. |
| `snapshots` | array | Voxel snapshots. Empty in the compact META, whose snapshots follow as records. | **Required** when `v` ≥ 4. | Always. |
| `eo` | integer | Extent order (§9). | 8. | Always. |
| `tools` | dictionary | Editor tool state, including the work-area viewport. | Defaults. | Always. |
| `brush` | dictionary | Brush palette. | Defaults. | Always. |
| `bbr` | array | Building-brush records. | none | When set. |
| `uuid` | data | Ignored on read; the app uses the scene object's `id`. | — | Always. |
| `pal` | dictionary | Embedded material palette, unrelated to the scene `pal` key. Used only when no palette file is supplied. | — | Never. |

The reader also accepts an uncompressed plist.

## 9. Placement

**Up axis.** `z` is up. The `top` pivot face selects maximum `z` and `bottom` selects minimum `z`.

**Voxel space.** Every object volume is 512 × 512 × 512: 16 chunks of 32 per axis. Voxel `(x, y, z)` occupies the unit cube from `(x, y, z)` to `(x+1, y+1, z+1)` in the object's local space. The centre of the occupied voxels is `(min + max) / 2 + 0.5` per axis, in grid indices. This is the value cached as `e_c`. 

**`eo`.** The extent order limits the editable work area, not the coordinates. Values 5–9 are kept; anything else becomes 8. If `eo` is below 9 and `tools` has no viewport, the work area runs from 0 to 2^eo − 1 on all three axes. The volume itself stays order 9.

The app also defines centred extents. For an order below 9 they inset x and y by (512 − 2^order) / 2 and start z at 0. The load path above does not use them. They are used for voxelizing. Writers should keep every voxel inside the work area, or set `eo` to 9.

**Transform.** An element's local matrix is `T(t_p) · R(t_r) · S(t_s)`. `R` is the quaternion from angle `t_r[3]` about axis `t_r[0..2]`. A parent's world matrix is the product of its ancestor group matrices from the root down.

So the scene position of a point `p` in object-local voxel space is:

```
world(p) = G_root · … · G_parent · T(t_p) · R(t_r) · S(t_s) · p
```

The centre of voxel `(x, y, z)` is `p = (x + 0.5, y + 0.5, z + 0.5)`.

**Pivot.** `t_pf`, `t_pa`, `t_po` and `t_prp` do not enter the matrix. They choose the handle the editor rotates and scales about. The pivot is a corner, edge or face centre of the box `e_c + t_po + [e_mi, e_ma]`, or `t_prp + t_po` when `t_prp` is set. With the defaults (centre Z, centre) it is `e_c + t_po`.

## 10. Adding an object

A minimal new object in `scene.json`:

```json
{
  "id": "6F1C2A0E-8D4B-4C61-9B7E-2D5A3F9C1E42",
  "data": "contents7.vmaxb",
  "hist": "history7.vmaxhb",
  "pal": "palette7.png",
  "ind": [0, 0, 7],
  "t_p": [0, 0, 0],
  "t_r": [0, 0, 0, 0],
  "t_s": [1, 1, 1]
}
```

- Use an index not already used by another file in the package, and a `z` in `ind` not used by another object.
- `contents7.vmaxb` must exist. Without it the app cannot load that object.
- Its metadata plist needs `v` = 4, `cam` with `wa`, `ha`, `px`, `py`, `z`, and `snapshots` (§8). Write the contents in the encoding the scene already uses (SPEC §1).
- A palette file is optional for loading (§7). The "share selection" export, however, fails when neither `palette7.png` nor `palette7.settings.vmaxpsb` exists.
- History files are optional (below).
- `e_c`, `e_mi`, `e_ma` may be omitted; the app recomputes them (§3).

**History after editing voxels.** History files are private to the app. What the app does:

- A missing `history{N}.vmaxhb` gives the object a new, empty history.
- Missing `.vmaxhvsb` or `.vmaxhvsc` files load nothing.
- If the history references snapshots that are not present, the app drops those sessions, or the whole history.
- A history file whose container or session list cannot be decoded stops the object from opening for editing. A session whose steps cannot be decoded is kept with no steps.

So deleting all three history files of an edited object is safe; the object opens with no undo steps. Instances that share `data` normally share `hist` too, so the deletion affects all of them.

The app does not check history against contents. A writer that changes an object's voxels must delete that object's three history files; otherwise undo in the app would apply steps recorded against the old voxels.

When the user turns off history persistence, the app removes persisted history files on save.

## 11. Older scenes

**`v` 2 (`v03Extended`).** `objects` is decoded as a dictionary from UUID to object, then sorted by `ind[2]`. The active object is the UUID in the root key `active`, not the offset `ao`. On disk this is a flat array that alternates an ID string and an object: `["<UUID>", {…}, "<UUID>", {…}]`. Opening leaves every file unchanged. The first save writes the array layout with `v` of at least 3 and below 6.

**Contents `v` below 4.** The contents plist holds `chunks` and `voxels` instead of `snapshots`. The volume loader decodes them chunk by chunk.

**No `scene.json`.** If the package has no `scene.json`, the app builds a one-object scene. The object uses `contents.vmaxb`, `palette.png` and `history.vmaxhb`, the default transform, and is selected and active. Paths that require `scene.json`, such as encoding conversion, throw instead.
