# The .vmax scene format

This specification describes what the `VXSceneFormat` package in this repository reads and writes. It covers the directory layout and the two encodings of an object's contents and active snapshot history: the original encoding, written by every version of Voxel Max, and the compact encoding, written by Voxel Max 1.5.59 and later in scenes with version 6. All offsets below are in bytes and start at zero.

## 1. Scene directory

A scene is a directory ending in `.vmax`. It can also arrive as a ZIP archive, whose entry names are UTF-8 only when general-purpose flag bit 11 is set, and code page 437 otherwise. Each Voxel Max release opens a known range of versions; see [compatibility and zipped scenes](docs/compatibility.md). Start with `scene.json`. Its references identify the files used by each object. Index zero uses `contents.vmaxb`. Index one uses `contents1.vmaxb`. Gaps are normal. Instances can share a contents file. Preserve such references when rewriting a scene.

The portable readers bound the time and memory a hostile file can cost. [Reader limits](interop/vectors/README.md#reader-limits) lists each bound: among them, a package may hold at most 1 GiB of files read, one object file may inflate at most 1 GiB, and a whole scene may inflate at most 1 GiB from its object data files. The app can write scenes past 1 GiB, so the scene budget is a reader option with 1 GiB as its default.

| File | Contents |
| --- | --- |
| `scene.json` | UTF-8 JSON. The app sorts keys and omits many default values. Every key, the placement rules and a minimal new object are in [scene.json](docs/scene-json.md). |
| `contents{N}.vmaxb` | Voxel object contents in either encoding below. |
| `contents{N}.selection.vmaxb` | Optional saved selection in the same contents encoding. |
| `palette{N}.settings.vmaxpsb` | Uncompressed binary property list of palette colours, material layers and settings. Older scenes can carry a palette strip in `palette{N}.png`. An object's `pal` always names `palette{N}.png`, and the settings file name is derived from it; the PNG itself may be absent. See [palettes](docs/palette.md). |
| `history{N}.vmaxhb`, `scene.vmaxhb` | LZFSE-compressed property lists for object and scene undo sessions respectively. History is private to the app; see [undo history](docs/history.md) for what writers must do. |
| `history{N}.vmaxhvsb` | Active chunk snapshots in either encoding below. |
| `history{N}.vmaxhvsc` | Uncompressed binary property list of older snapshot batches, grouped by 100 sessions. Each batch holds an LZFSE-compressed array of original-encoding snapshot entries. |
| `contents{N}.scndata`, `<id>.vxtex` | Archived geometry and texture data for imported meshes, listed by the `trsc` key of `scene.json`. Opaque; carry them through. A `.scndata` file can instead hold voxel contents ([details](docs/history.md#imported-meshes-and-textures)). |
| `animations.vmaxa` | UTF-8 JSON with its own `format_version`. Tracks reference scene nodes by UUID. See the [animation wire format and worked example](docs/animation.md). |
| `presentation.json` | Optional UTF-8 JSON with its own `format_version`: what a tap on a scene node starts. The scene is complete without it. See [what a tap starts](docs/presentation.md). |
| `QuickLook/Thumbnail.png`, `QuickLook/contents{N}.vmaxb.png` | The scene preview and individual object previews. |

The integer `v` in `scene.json` is the **scene version**. Version 4 is the usual property-list scene. Version 5 covers exact rotation endpoints in undo history. Version 6 means every object contents, saved selection and active snapshot history (`.vmaxhvsb`) file is in the compact encoding; below version 6 they are all in the original encoding. Session archives (`.vmaxhb`) and older snapshot batches (`.vmaxhvsc`) are never compact. A writer keeps the encoding the scene already has and never leaves a scene with both. Converting a scene converts all of its object files and then sets `v` to 6, or back to 4 or 5. Imported mesh archives (`contents{N}.scndata` holding a keyed archive) are carried over unchanged. Pre-release TestFlight builds could write version 6 scenes that still hold some original-encoding files, so a reader identifies each object file by its first bytes. A reader must decline a scene version beyond its support before editing it.

The `objects` and `groups` arrays describe the hierarchy. `id` is a UUID, `pid` names the parent when present, and `ind` records ordering. Object keys `data`, `pal` and `hist` name the contents, palette and undo files. Translation `t_p`, axis-angle rotation `t_r` in radians and scale `t_s` compose as translation × rotation × scale. `e_c`, `e_mi` and `e_ma` cache the centre and bounds. `cam` describes the scene camera. Other root settings include `background` and `af`.

History, selections, animations and previews are optional. Read document-relative references within the package. On save, carry other files, unknown keys and newer animation data through unchanged. Voxel Max itself rebuilds `scene.json` from its model and drops keys it does not know. Stage changes in a sibling directory and replace the original package atomically. On conversion, change the scene version only after every required file has converted successfully, and confirm the staged `scene.json` still decodes before replacing the original. Object file conversion alone does not update `scene.json`.

## 2. Coordinates and voxel bytes

An object has at most 16 × 16 × 16 chunks. Each chunk has 32 × 32 × 32 voxel positions. Both grids use Morton order. Bit `i` of x, y and z occupies bits `3i`, `3i+1` and `3i+2` of the index. Decode a chunk ID with four bits per axis and multiply the resulting coordinates by 32. Add the local position decoded with five bits per axis. For byte pair number `j` in a snapshot, the local index is `first + j`.

A voxel pair is **layer byte, colour byte**, in that order. Colour zero is empty. A nonzero byte is one plus the palette index. Layer values 0–7 are ordinary material layers and 8–15 are their selected equivalents. Preserve all eight bits on input, including extended values. A zero-colour pair can still carry a nonzero first byte. Packing preserves it.

Snapshot types 0–5 mean undo restore, redo restore, undo, redo, checkpoint and selection respectively. A snapshot also has a signed session ID, a chunk ID, stats and two independently optional layer-usage masks. Stats and masks are part of the state that undo restores.

## 3. Recognising an object file

1. Read the first four bytes. `56 58 43 1a` selects a VXC object container. A truncated or damaged VXC is a read error.
2. Inspect byte 4. Its top bits identify the compact encoding and kind in §4. If neither kind matches, the compatibility reader checks the fixed header in §10. Verify the kind expected from the file's role.
3. Otherwise read the original encoding in §9. Ordinary files contain an LZFSE stream. Its uncompressed bytes start with the eight ASCII bytes `bplist00`. The converter also accepts an already inflated binary plist.

Magic and kind identify the decoder. Successful recognition alone does not validate checksums, lengths or the object model.

## 4. Compact record framing

The file begins with the four magic bytes. A record follows immediately. There is no alignment, record count or separate version field. All fixed-width integers in the container, index and checksums are little-endian. CBOR uses its own byte order.

| Tag bits | Field | Values |
| --- | --- | --- |
| 7–6 | Kind | Binary `10` = object contents (OBJC), `11` = snapshot history (OSNP). Every tag in a file repeats the same kind. |
| 5 | More records | 1 if another tag follows this record's checksum, 0 for the final record. |
| 4–3 | Compression | 0 raw, 1 raw LZ4 block (Apple `COMPRESSION_LZ4_RAW`), 2 LZFSE stream. Value 3 is unsupported. |
| 2–0 | Record | 0 NONE, 1 META, 2 SIDX, 3 SDAT, 4 SMSK, 5 MASK. Reject 6 and 7. These names are numeric codes in compact files. |

Read the following fields in order.

| Field | Presence | Interpretation |
| --- | --- | --- |
| Tag | Always | One byte as above. |
| Stored length | More = 1 | Unsigned base-128 varint. For a final record infer the stored length from the remaining bytes after the header, less the four checksum bytes. |
| Uncompressed length | Compressed, except final META | Unsigned base-128 varint. Final compressed META must use LZFSE. Inflate it to the end of its stream. |
| Payload | Always | Exactly the stored length in bytes. Compression applies to this payload only. |
| CRC-32C | Always | Four bytes. Check the stored payload followed by the exact encoded record header, as below. |

A length varint carries its least significant seven bits first. Bit 7 means another group follows. For example, 300 is `ac 02`. Writers use the shortest representation. Record lengths use at most five bytes and may not exceed 1,073,741,824 bytes (1 GiB). Apply the same output limit to final META while inflating it. Check all bounds before allocating and require the declared output size for compressed records that have one.

For example, `b1` starts a nonfinal compressed META in an OBJC file. Read its stored length, then its uncompressed length. A final compressed META starts with `91` and has neither length. A final LZ4-compressed SIDX in an OSNP file starts with `ca` and still has an uncompressed length.

**Checksum.** Use CRC-32C (Castagnoli), polynomial `0x1EDC6F41`, reflected polynomial `0x82F63B78`. For `crc(bytes, seed)`, start with the bitwise complement of the 32-bit seed. XOR each byte into the low byte. For each of its eight bits, shift right and XOR the reflected polynomial if the old low bit was 1. Complement the register at the end. The default seed is zero. ASCII `123456789` gives `e3069283`.

For a compact record compute `crc(header, crc(storedPayload, 0))`. Equivalently hash `storedPayload || tag || encoded lengths`. The header is on disk **before** the payload and is hashed **after** it. The file magic and the checksum field are outside this calculation. The separate voxel checksum in §5 covers expanded voxel bytes.

**Record set.** OBJC requires exactly one META. Its uncompressed payload is the opaque object-metadata binary plist, including the `bplist00` prefix. OSNP has no META. Nonempty snapshot lists have exactly one SIDX, zero or more SDATs and at most one mask record across MASK and SMSK. Contents with no snapshots can consist solely of META. An empty OSNP is one final raw NONE with zero bytes of payload. NONE is legal only in this form. For example, the complete empty history file is `56 58 43 1a c0 95 75 f0 91`.

Find records by type. SIDX can precede or follow the data runs. Preserve the relative order of SDATs. Reject a change of kind, a bad checksum, an unsupported compact tag, a missing index for data or masks, and truncated records.

The reference writer tries LZFSE for META and keeps raw bytes if that is smaller. For SIDX it requests LZ4 unless there are conversion extensions, in which case it requests LZFSE. MASK requests LZ4. SDAT usually requests LZFSE, or LZ4 below 256 bytes. Record compression can fall back to raw. A reader must use the tag, irrespective of these writer choices.

An LZFSE stream is a sequence of `bvx1`, `bvx2`, `bvxn` and `bvx-` blocks ending in `bvx$`. Each compressed block must decode to exactly the raw size in its header, take literals only from the literals it decodes, and copy matches only from bytes the stream has already produced. The reference decoder doesn't check either rule for `bvx1` and `bvx2` blocks, but every file Voxel Max writes meets both. The portable readers refuse a stream that breaks them.

## 5. Snapshot index (SIDX)

The uncompressed payload consists of a `u32` snapshot count `N`, **all N descriptors**, **all N stats structures**, then an optional CBOR extension map (§8). All three lists use snapshot order. Each descriptor is exactly 26 bytes, with no padding.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | i32 | Session ID in two's complement |
| 4 | u16 | Chunk Morton ID, 0–4095 |
| 6 | u8 | Snapshot type |
| 7 | u8 | Voxel packing mode, 0–5 |
| 8 | u16 | First local Morton index |
| 10 | u16 | Number of voxel pairs in the span, including empty positions |
| 12 | u16 | Number of pairs represented in the planes for mode 2. Equals the span count for other nonempty modes. |
| 14 | u32 | Offset into the concatenated **uncompressed** SDAT payloads |
| 18 | u32 | Packed byte length of this slice |
| 22 | u32 | CRC-32C of the expanded, interleaved `2 × count` bytes, seed zero |

`first + count` must be at most 32,768. For modes 0 and 3, count, represented count, offset, length and CRC are zero. Mode 0 (absent voxel buffer) also has first = 0. Mode 3 (present, empty buffer) retains first. For every other mode count and length are positive. Mode 2 has represented count strictly below count. Mode 4 requires length = 2 × count.

Treat SDATs as one byte address space in file order. Each uncompressed SDAT holds 1 through 1,048,576 bytes. Each slice fits entirely within one SDAT. The first distinct slice starts at offset 0. Each subsequent distinct slice starts exactly at the previous distinct slice's end. The final end consumes the entire address space. A later descriptor may reuse an earlier slice by offset, including across SDATs. Count, represented count, mode, length and CRC must match the earlier descriptor. First index, chunk, session, type and stats belong to the referencing snapshot. A streaming reader can scan the index first, inflate each run once and retain packed slices needed by later references. Validate each expanded slice before delivering the snapshot.

## 6. Stats following the descriptors

There is one variable-length stats structure per descriptor, including those with no voxel bytes. Each starts with a `u16` flags word. All numbers after the flags in this structure are signed 64-bit ZigZag varints. Encode the unsigned pattern `(v << 1) XOR (v >> 63)` using base-128 groups. The right shift of signed `v` is arithmetic. Decode `(u >> 1) XOR -(u & 1)`. Thus 0, −1 and 1 encode as `00`, `01` and `02`. Limit to ten bytes, with at most bit zero in byte ten.

| Bit | Meaning when set |
| ---: | --- |
| 0 | An explicit extent minimum vector follows the four base vectors. Otherwise use minimum. |
| 1 | An explicit extent maximum vector follows. Otherwise use maximum. |
| 2 | Extent region is present. |
| 3 | Position sum is present. |
| 4 | Extent count is present. |
| 5 | Selected position sum is present. |
| 6 | Extent region is flat. Requires bit 2. |
| 7 | Reserved, zero. |
| 8 + i | Vector i stores explicit x, y and z. Unused high bits are zero. |

Read the payload in this order.

1. Voxel count, selected count, extent order.
2. Read minimum, maximum, selected minimum and selected maximum in order. Then read extent minimum if bit 0 is set, and extent maximum if bit 1 is set. Number the vectors actually present starting at zero. Each stores **w first**. If bit `8+i` is set, read x, y and z in that order. Otherwise obtain `(x,y,z,w) = (w & 4681, w & 9362, w & 18724, w)`. These are masked Morton lanes. Do not shift the lane bits together.
3. If bit 2 is set, read region minX, maxX, minY, maxY, minZ, maxZ. Flat comes from bit 6.
4. If bit 3 is set, read position sum x, y, z. If bit 4 is set, read extent count. If bit 5 is set, read selected position sum x, y, z.

Preserve values and optional presence. For example, an absent position sum differs from a stored zero vector. Undo installs these values directly. Recounting voxels on read can change the scene.

## 7. Voxel payloads (SDAT)

First decompress the outer SDAT using its tag. Apply the descriptor's packing mode to the specified slice. The output of every nonempty mode is a sequence of interleaved layer and colour bytes.

| Mode | Packed slice and expansion |
| ---: | --- |
| 0 | Absent voxel buffer. No slice. |
| 1 | Two packed planes, one layer plane then one colour plane, each with `count` values. Zip them in order. |
| 2 | `ceil(count/8)` bitmap bytes, followed by the two packed planes with `representedCount` values in each. Expand as described below. |
| 3 | Present empty voxel buffer. No slice. |
| 4 | `count` literal voxel pairs. |
| 5 | Consecutive equal-pair runs, as described below. |

**Packed plane.** Each plane begins with one byte `k`. For `k=0`, read exactly the requested number of literal bytes. Otherwise `1 ≤ k ≤ 16`. Read `k` byte values in lookup-table order, then the packed indexes. The writer lists values in order of first use. The bit width is 0 for one value, 1 for two, 2 for three or four, and 4 for five through sixteen. For `m` values, consume `ceil(m × width / 8)` index bytes. Put index zero's bits in the least significant bits of the first byte, then continue from low to high. A one-value plane repeats its only table entry. Reject indexes ≥ k and require the two planes to consume the whole slice.

**Sparse bitmap.** Bit `j % 8` of byte `j / 8` describes pair j. Set a bit if either original byte is nonzero. The number of set bits must equal the represented count, and unused high bits must be zero. Visit set bits in ascending position. Take one byte from each plane for each set bit, and emit `00 00` for every clear bit.

**Equal-pair runs.** Read a base-128 token `t` of at most three bytes. The repetition count is `1 + (t >> 1)`. If the low bit is clear, emit that many zero pairs. If set, read two literal bytes and repeat that pair. Stop exactly at the descriptor's pair count and the end of the slice. For example, `02 03 04 09` expands to two zero pairs followed by two copies of `04 09`.

## 8. Masks and conversion extensions

The two masks are indexed by palette slot. Each of the 256 bytes holds material-layer bits for that slot. The first mask records occupied usage, the second deselected usage. Keep **absent**, **present empty**, and **present with 256 zero bytes** distinct.

**MASK, compact code 5.** The writer emits no mask record when all masks are absent. Otherwise read one flags byte per snapshot, in index order, with no count prefix. Bits 1–0 control occupied and bits 3–2 control deselected. Bits 7–4 are zero. Read the occupied value first, then the deselected value.

| Two-bit mode | Value |
| ---: | --- |
| 0 | Absent |
| 1 | Present, zero bytes |
| 2 | Repeat this same channel from the immediately preceding snapshot. It must have a nonempty 256-byte mask. |
| 3 | Read a new 256-byte mask using the representation below. |

For mode 3, read one byte `n`. If 255, read 256 literal bytes. If 0–127, start with a 256-byte zero array and read `n` consecutive (index, value) byte pairs. Indexes must be strictly increasing and values nonzero. The unused values 128–254 are invalid. The writer switches to literal at 128 nonzero bytes. A sparse count of zero produces a full all-zero mask. Consume the entire record.

For three snapshots the MASK payload `00 07 01 05 80 0e 00` first gives two absent masks. The next snapshot has occupied mask byte 5 set to `80` and an empty deselected buffer. The last repeats that occupied mask and supplies a full 256-byte all-zero deselected buffer.

**SMSK, compact code 4.** The compatibility form uses a CBOR map. Each key is an unsigned snapshot ordinal below N. Each value is a two-element array `[occupied, deselected]`. Each element is CBOR null or a byte string of length 0 or 256, and at least one element is a byte string. Missing ordinals have both channels absent. A file contains at most one of SMSK and MASK.

**SIDX extension tail.** When the last stats field is consumed, the index normally ends. Any remaining bytes must be exactly one CBOR map. Keys are unique, zero-based snapshot ordinals below N. Each value is a map describing the differences between the generated original-encoding snapshot (§9) and its imported value. Apply the map at the **outer snapshot entry**, including its `s` wrapper. For maps, merge keys recursively. Null removes a key. A non-map replaces the corresponding value. A newly introduced key takes its supplied value. Preserve unknown fields and preserve this map with the snapshot when copying or reordering entries.

The converter uses CBOR text for plist keys and strings, bytes for Data, arrays, maps, booleans, signed or unsigned integers, floating point and tag 1 for a date in seconds from the Unix epoch. Map keys in the reference encoder sort lexicographically by their encoded bytes. Numbers use the shortest supported CBOR encoding preserving the encoded value. The decoder rejects duplicate map keys and trailing bytes. These extension bytes allow a converter to reproduce extra fields and an explicitly stored default that the typed snapshot alone would omit.

## 9. Original encoding (v1)

The original on-disk file is one LZFSE-compressed Apple binary property list. The top-level value of an active snapshot history is an array of snapshot entries. The top-level value of object contents is a dictionary. A contents file has its own numeric `v`, independent of the scene version. The following are the object keys used by the app. Keep other keys and their nested values if rewriting the file.

Readers check the whole property list, including keys and values the app never uses, and refuse a malformed one. This includes a repeated dictionary key and a byte above 0x7F in an ASCII string. Apple's decoder reads lazily and does not notice that damage in a value it never reaches, so Swift and the app can still read a damaged file that every portable reader refuses.

| Object key | Value |
| --- | --- |
| `v` | Object schema version. Missing means raw version 0. Raw values 0–3 use the legacy chunk arrays. Raw value 4 introduces snapshots. |
| `uuid` | Object data identifier, encoded as a UUID string. |
| `brush`, `tools`, `cam` | Brush palette, tool context and object camera, respectively. Keep their original property-list structures. |
| `pal` | Embedded material palette when present. A separately supplied palette can take precedence. |
| `bbr` | Optional array of building-brush records. Preserve order and every record. |
| `eo` | Object voxel extent order. An edge of length `2^eo` uses this many bits per axis. |
| `snapshots` | Snapshot array for object schema ≥ 4. Empty is a valid array. |
| `chunks`, `voxels` | Chunk position Data and corresponding array of voxel Data in schemas 0–3. |

### Snapshot entries

Each entry is a dictionary with key `s` holding **another dictionary**, the storage. In `entry.s.id.s` the innermost `s` is a session number.

| Storage key | Type and interpretation |
| --- | --- |
| `id` | Dictionary of integers. `c` is the chunk Morton ID, `s` the session ID and `t` the snapshot type from §2. |
| `ds` | Optional Data containing interleaved layer/colour pairs. |
| `lc`, `dlc` | Optional Data holding occupied and deselected usage respectively, with the three possible states in §8. |
| `st` | Stats dictionary below. |

| Stats key | Type and interpretation |
| --- | --- |
| `count`, `scount` | Voxel count and selected voxel count. Both must be nonnegative for a v1 snapshot. |
| `min`, `max` | Each is four signed integers in **x, y, z, w** order. These are the voxel bounds with Morton index in w. |
| `smin`, `smax` | Same shape for the selected bounds. Keep stored sentinel values for an empty selection. |
| `emin`, `emax` | Optional extent bounds. When missing they default to `min` and `max` respectively. |
| `extent` | Dictionary. `o` is the integer order. Optional `r` is a region with `min` and `max` (each three signed integers), and optional boolean `f` (flat, default false). |
| `psum`, `spsum` | Optional arrays of three signed 64-bit position sums for the extent and selection, respectively. |
| `ecnt` | Optional signed integer extent count. |

Voxel Max reads these integers with `NSNumber.intValue`, and readers do the same. An integer wraps to signed 64 bits, so `2^64 - 1` reads as -1. A Boolean reads as 0 or 1. A real is truncated toward zero and clamped to the signed 64-bit range, infinities included, and NaN reads as 0. The SIDX extension map records each stored integer as `int64Value` gives it, so `2^64 - 1` is recorded as -1, while the metadata keeps it unsigned.

When `count > 0`, use the inclusive range `min.w ... max.w` for an ordinary snapshot. Use `smin.w ... smax.w` for type 5 when `scount > 0`. A type 5 snapshot with no selection has no voxel span. Otherwise `ds` must contain exactly twice the inclusive span length in bytes. Bounds for a nonempty span lie in 0–32,767. The length includes holes and can exceed `st.count`. When `count = 0` the reference converter creates no typed voxel buffer. It can retain fields present in the input, including an explicit empty `ds`, in the extension map.

### Legacy chunk arrays

The `chunks` Data holds one coordinate record for each element of `voxels`, in array order. On the original Apple platforms the record stride is 16 bytes. Read little-endian signed 32-bit x, y and z at offsets 0, 4 and 8. In raw version 0, offset 12 is SIMD3 padding. In raw versions 1–3, read w at offset 12. The value 1 indicates extended voxel bytes. Positions are in object voxel coordinates. Shift each axis right by 5 for its chunk coordinate, then Morton-interleave the three chunk coordinates for its ID.

Each element of `voxels` is Data for the matching chunk. Start its local Morton index at zero. Version 0 and nonextended chunks use one colour byte per position, on the first layer. Extended chunks use one layer byte and one colour byte per position. A zero colour is empty. Keep payloads within the 32³ chunk and check the number of descriptors against the number of arrays. The per-file converter carries the original plist whole in META for this legacy case. A reader using the snapshot callback must interpret those legacy fields itself to obtain geometry.

## 10. Earlier VXC framing accepted by the reader

Pre-release development builds wrote files with the same VXC magic but fixed headers instead of a compact tag. No released version of Voxel Max writes this framing, and an independent reader may reject it. The reference reader still accepts it. To read it, check the expected kind at offset 8 and read the following 32-byte header.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | 4 bytes | VXC magic |
| 4, 6 | u16, u16 | Major and minor version. The reference writer uses 2 and 0. Reject major versions above 2. |
| 8 | 4 ASCII bytes | `OBJC` or `OSNP` |
| 12 | u32 | File flags, normally zero |
| 16 | u64 | Generation, normally zero for standalone files |
| 24 | u32 | Number of record headers |
| 28 | u32 | CRC-32C of bytes 0–27, seed zero |

Each record has the following 32-byte header, followed by the stored payload and zero padding to the next 8-byte boundary.

| Offset | Type | Field |
| ---: | --- | --- |
| 0 | 4 ASCII bytes | Type, e.g. `META`, `SIDX`, `SDAT`, `SMSK` or `MASK` |
| 4 | u32 | Bit 0 = critical, bit 1 = compressed, bits 8–15 = codec ID as in §4. Other bits are written zero. |
| 8, 16 | u64, u64 | Stored and uncompressed lengths |
| 24 | u32 | CRC-32C of stored payload only |
| 28 | u32 | Reserved, written zero |

Use the record count from the file header. Check unknown records' checksums. Reject an unknown critical record and skip an unknown optional record when reading. For raw records both lengths must be equal. For compressed records use the advertised codec and raw length. Parse the expanded record payloads as in §§4–8. Empty OSNP can have zero records in this framing.

## 11. Conversion and determinism

**Contents to compact.** Inflate the v1 file. If the object uses legacy arrays, keep the whole original binary plist in META and emit no snapshots. If its modern snapshot array is already empty, likewise keep the metadata bytes intact. Otherwise read each entry in order, extract its typed fields, replace the array in the root with an empty array, then encode that metadata plist into META. Keep any difference between the typed snapshot's generated plist and the imported entry in the SIDX extension map. Native compact encoding takes metadata Data and structured snapshots directly.

**Contents to v1.** Restore the ordered snapshots to the metadata dictionary. Generate each entry with its `s` wrapper. Write the complete stats fields, omit extent bounds equal to their defaults, and emit optional region, sums, count, masks and voxel bytes when present. Apply the imported extension map after generating the entry. When an original empty array or legacy object already has the required root, reuse its metadata bytes. Encode the result as an LZFSE-compressed binary plist. Immutable metadata passed to the native API returns byte for byte on decode.

**Active history.** Import or export the top-level snapshot array directly. Use the same typed field, stats, mask and extension rules. Session archives and older snapshot batches are separate files (§1) and are carried through a scene conversion.

**Stable output.** Preserve array order. When rebuilding a plist, recursively visit its dictionary keys in sorted order. Preserve scalar types in object metadata, including booleans, dates, data, integers and reals. Preserve opaque bytes whenever nothing needs rebuilding. The reference converter emits identical bytes on repeated conversion of a supported input. For its converted contents, v1 → compact → v1 → compact reproduces the first compact file, and another export reproduces the first exported v1 file. The exported v1 plist can have a different binary object table or compressed byte stream from the original input. Independent writers can choose other valid run boundaries, packing modes and compressions. The writers in this repository follow [Writing object files](docs/writing.md), so they produce identical bytes.

When converting a whole scene, include saved selections. Write `scene.json.v` as 6 only after all object contents, saved selections and active histories are compact. A copy in the original encoding can use version 4, or version 5 if its undo history needs exact rotation endpoints. Preserve any other feature's minimum version and all package entries outside the conversion.

## 12. Worked record stream

This complete OSNP file describes one checkpoint in session 7, chunk 3. It has one voxel at local index 0, layer 2 and palette index 8. The values below are hexadecimal bytes in file order.

```text
56 58 43 1a
e3 02 02 09 6c c3 93 c4
c2 01 00 00 00
07 00 00 00 03 00 04 04 00 00 01 00 01 00
00 00 00 00 02 00 00 00 f0 9c 96 ae
00 00 02 00 0a 00 00 00 00
46 5a f0 dc
```

Tag `e3` introduces a nonfinal raw SDAT of length 2. Its checksum includes payload `02 09` followed by header `e3 02`. Tag `c2` introduces the final raw SIDX, whose first four payload bytes give N = 1. Its descriptor uses literal mode 4, offset 0, length 2 and expanded voxel CRC `ae969cf0`. The stats flags are zero, count is 1, selected count is 0, extent order is 5 and the four w components are zero. The last four bytes are the SIDX record checksum. A reader should accept this stream and reject it if either voxel byte changes without updating the checksums.
