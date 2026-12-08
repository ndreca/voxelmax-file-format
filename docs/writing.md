# Writing object files

This guide covers the choices a writer makes that [the specification](../SPEC.md) leaves open: record order, codecs, run boundaries, packing modes, the plist layout and the compressors. Every writer in this repository follows it, so they all produce the same bytes. The Python writer (`portable/python/vmax.py`) is the executable reference: each section names the function that implements it. If this guide and that code disagree, one of them has a bug; report it.

## What must match

| Output | Must be byte-identical with |
|---|---|
| Records stored raw, and every plist file | Swift's `VXSceneFormat` writer, and every portable writer |
| Records stored with LZFSE, and every original-encoding file | Every portable writer, and Swift's writer while its LZFSE stream fits in its first output piece: 1 MiB for an original file, 64 KiB for `META` ([streamed LZFSE](#compressors)). Past that, and in the rare LZVN case [below](#compressors), only the decompressed payload is the same. |
| Records stored with LZ4 | Every portable writer. Swift uses Apple's LZ4 encoder, which is not public, so its LZ4 bytes differ; the decompressed payloads are the same. |

Converting a compact file to the compact encoding returns the input unchanged. A writer refuses (writes nothing) when its own reader would refuse the result, and when the result would hold fewer voxels than it was given.

## What a writer refuses

In every encoding, before writing anything:
- metadata that is not a binary property list dictionary, or is over 1 GiB;
- a session outside the signed 32-bit range, a chunk of 4096 or more, or a type of 256 or more;
- an odd number of voxel bytes, or `first` plus the voxel count past 32768;
- a layer mask that is not 0 or 256 bytes;
- a snapshot's extras that are not exactly one CBOR map on their own;
- a statistic outside 64 bits;
- packed data past 4 GiB, or more than 1 GiB in compressed records.

In the original and plist encodings only:
- a snapshot whose statistics do not cover its voxels, which the reader would refuse (§9);
- a snapshot that holds any voxel pair other than (0, 0) while its statistics count no voxels: `count` is 0, or for type 5, `count` or `scount` is 0. The reader would drop its voxels. Statistics that are wrong but not zero are written as given, as Swift writes them;
- a property list its reader would refuse. In particular, strings and data must not pass 64 times the property list's size plus 64 MiB, counted as the reader counts them: every time a shared value is reached, dictionary keys included, and strings at their stored width (one byte per ASCII character, two per UTF-16 unit). Identical snapshots share one data value, so 4,096 identical full chunks pass this budget. The Python reference reads its property list back before compressing it.

On the command line, `convert` and `convert-scene` also refuse special files and leave nothing behind when a write fails ([Command line and scenes](#command-line-and-scenes)).

A writer accepts what the portable readers accept, which is not always what the app reads: an output written from an input past the app's own reader limits, such as `plist-data-144mib.vmaxb` from `interop/hostile.py`, may not open in the app ([reader limits](../interop/vectors/README.md#reader-limits) lists where Swift and the portable readers differ).

## Compact files

**Record order** (`write_contents`, `write_history`). Records are framed as in §4.
- Contents with no snapshots: one META record.
- Up to 8 snapshots: META (contents only), SIDX, the SDAT runs, MASK if any snapshot has masks.
- More than 8 snapshots: META (contents only), the SDAT runs, MASK if any, then SIDX last.
- A history with no snapshots is one empty NONE record.

**Codecs** (`_sealed`, `_metadata_record`, `_run_record`).

| Record | Codec tried |
|---|---|
| META | LZFSE |
| SIDX | LZ4 without an extension map, LZFSE with one |
| SDAT | LZ4 when the run is under 256 bytes, LZFSE otherwise |
| MASK | LZ4 |

An empty payload is stored raw. A compressed record is kept only when it is smaller than the payload. META is the one exception: it is also kept when the compressed size equals the payload size. Otherwise the record is stored raw (codec 0).

**Descriptors** (`_encode_runs`).
- A snapshot with no voxel bytes gets mode 0 and first 0.
- A snapshot whose voxel bytes are present but empty gets mode 3 and keeps its `first`.
- A snapshot with the same voxel bytes as the previous snapshot reuses its descriptor.
- Otherwise, a snapshot with the same CRC-32C and bytes as any earlier snapshot reuses that descriptor.
- Anything else is packed and appended to the current run.

**Packing** (`_pack`, `_packed_plane`, `_representation`).
- Sparse layout: an occupancy bitmap (bit *i* of byte *i*/8 set when pair *i* is not 0,0), then the packed layer plane and the packed colour plane of the occupied pairs. It is used when the bitmap plus two bytes per occupied pair is smaller than the input. Otherwise the two full planes are packed (dense).
- A plane is packed as a palette when it has 1 to 16 distinct values and *entries* + ⌈*count* × *bits* / 8⌉ < *count*. The palette is the distinct values in first-seen order; *bits* is 0, 1, 2 or 4, the smallest that holds the entries. Indices are packed from the low bits of each byte. Otherwise the plane is a 0 byte followed by the raw plane.
- The descriptor mode follows from the result: 1 for the dense layout, 2 for the sparse layout, and 4 (raw pairs) when packing is not smaller than the input.
- Pair runs (mode 5) apply only to batches of up to 8 snapshots whose voxel bytes total 4,096 to 65,536, and only when the packed form is at least 64 bytes. With exactly one snapshot, the packed form must also be at most 8,192 bytes.
  - The run form is limited to min(8192, *packed* + *packed* / 4) bytes and is dropped when it does not fit.
  - With more than one snapshot, the run form replaces the packed form.
  - With exactly one snapshot, both forms are sealed as SDAT records. The run form is used only when its stored size is smaller. Either way, the record already sealed for the chosen form becomes the file's only SDAT record.

**Run boundaries** (`_encode_runs`, `_streamed`).
- Packed snapshots are appended to the current run in order.
- When the run is not empty and the next snapshot would take it past the limit, the run is written first.
- The limit is 1 MiB, except for contents with more than 8 snapshots whose voxel bytes total under 128 MiB, which use 64 KiB.
- A writer refuses when the packed data passes 4 GiB.

**SIDX and MASK payloads** (`_encode_runs`, `_write_stats`, `_mask_record`). Field order is as in §5, §6 and §8.
- Stats omit extent bounds that equal the bounds.
- A vector gets its component flag only when its components differ from the split of its packed value.
- The extension map holds, in snapshot order, every snapshot that has extension bytes.
- In MASK, each snapshot writes one byte: the mode of its occupied mask in the low 2 bits and of its deselected mask in the next 2. A mask's mode is:
  - 0 when it is absent;
  - 1 when it is empty;
  - 2 when it equals the same mask of the previous snapshot;
  - 3 when it is written out after the byte.
- A written mask with 128 or more non-zero bytes is stored whole after a 255 byte. Otherwise it is stored as a count followed by index/value pairs.

## Original and plist files

**Contents** (`_contents_v1`, §11).
- A legacy object, or one whose snapshot array is empty, keeps its metadata bytes.
- Otherwise the root dictionary gets its `snapshots` array back. Each entry is generated as §9 describes, then the snapshot's extension map is applied. Dictionary keys are sorted by the code points of their NFC form.

**Histories.** A plist array of the generated entries.

**Plist layout** (`plist_dumps`). This is how swift-foundation's `PropertyListEncoder` writes a binary plist:
- Objects are numbered in a depth-first visit. Each container takes its number before its children, and a dictionary visits all its keys before its values.
- Scalars are shared by value. Booleans, integers, 4-byte reals, 8-byte reals, dates, strings and data are separate types. 0.0 and -0.0 share one object, and every NaN is its own object. Containers are never shared.
- Integers use the smallest of 1, 2 or 4 unsigned bytes, then 8 signed bytes, then 16 bytes.
- A string is ASCII when every character is below U+0080, otherwise UTF-16BE.
- Reference and offset sizes are the smallest that fit. The trailer is as Apple defines it.

**Encodings.** The plist encoding is the plist itself. The original encoding is the plist compressed with LZFSE.

## Compressors

**LZFSE** (`lzfse_encode`, `_LZFSEEncoder`). Apple's `compression_encode_buffer` output:
- Under 8 bytes: a `bvx-` raw block.
- 8 to 4,095 bytes: LZVN in a `bvxn` block when that is smaller than the input, otherwise `bvx-`.
- 4,096 bytes or more: always LZFSE `bvx2` blocks, even when larger than the input.

The LZFSE encoder is the open-source reference `lzfse_encode_buffer` given unlimited output, with one difference: a run of unmatched literals is flushed once it passes 3 × 315 = 945 bytes, not 8 × 315. All other rules are the reference's:
- hash width 4 and 14 hash bits;
- good match 40;
- maximum match length 100 × 2,359;
- a match is split into pieces of at most 315 literals and 2,359 match bytes;
- a match whose pieces do not all fit in the current block is moved whole to the next block;
- a piece does not fit when the block already holds 9,992 matches, or when the block's literals plus the piece's literals plus 16 would pass 40,000.

On 220 generated inputs of 4 KiB to 600 KiB, this matches Apple byte for byte on every input.

**Streamed LZFSE** (`lzfse_encode(data, stream=True)`, `_lzfse_passes`). Swift compresses with `compression_stream` instead of `compression_encode_buffer` in three places: original-encoding files, `META` records, and the records of a compact contents file with more than 8 snapshots whose metadata is 4,096 bytes or more, when the record is no larger than the run limit. Both give the same bytes for inputs of up to 786,432 bytes (3 × 2¹⁸). Past that, the stream encoder searches for matches in passes over a window of 786,432 bytes:
- While input remains beyond the window, a pass searches the positions up to 400 bytes before the window's end. Matches end at least 8 bytes before the window's end, and extend backwards only to positions after the window's start.
- The next window starts 262,144 bytes before the position where that pass stopped, and holds 786,432 bytes or the rest of the input.
- The last window searches up to 8 bytes before the end of the input, as `compression_encode_buffer` does.

Everything else, including the hash table and the blocks, carries over from pass to pass. When the caller gives `compression_stream` one output buffer large enough for the whole stream, this matches Apple byte for byte: on 43 generated inputs of 700 KB to 2.6 MB, on generated inputs of 9, 12, 20 and 40 MB, and on a 34 MB property list.

Swift hands `compression_stream` its output in pieces: 1 MiB at a time for original files (`Codec.streamProcess`), and 64 KiB, 64 KiB, 128 KiB and so on for `META` (`Codec.compressMetadata`). Each time a piece fills, Apple's encoder resumes from the end of a block with its window moved, and the stream can then differ from this model. So the reference matches Swift whenever Swift's stream fits in its first piece: an original file whose stream is at most 1 MiB, or a `META` record whose stream is at most 64 KiB. That covers every original-encoding conversion of the app's sample scenes but one, a 34 MB property list whose stream is 7.2 MB. There the streams first differ in block 69, at 8.6 MB of input. Longer streams still decode to the same property list, and every reader accepts both.

**LZVN** (`_lzvn_encode`). The open-source reference `lzvn_encode_buffer` with a 16-bit hash table: h = (((v mod 2²⁴) × 4161) >> 10) mod 2¹⁶, 4 entries per hash. This matches Apple on 999 of 1,000 generated inputs under 4 KiB. On the rest, Apple chooses a different match; every reader accepts both.

**LZ4** (`lz4_encode`). A greedy encoder producing an LZ4 raw block, which `compression_decode_buffer` with `COMPRESSION_LZ4_RAW` decodes:
- The hash table has 4,096 entries, each holding the last position seen. All entries start empty.
- At position *i*, while *i* ≤ *n* − 13:
  - Let *v* be the 4 bytes at *i* read little-endian, and *h* = ((*v* × 2654435761) mod 2³²) >> 20.
  - Read the candidate *c* stored at *h*, then store *i* there.
  - When *c* exists, *i* − *c* ≤ 65,535, and the 4 bytes at *c* equal the 4 bytes at *i*: extend the match while *i* + *m* < *n* − 5 and the bytes agree. Emit the pending literals and the match (offset *i* − *c*, length *m*), then continue at *i* + *m*.
  - Otherwise move to *i* + 1.
- The remaining bytes end the block as literals.
- Token, length and offset bytes follow the LZ4 block format.

## Command line and scenes

Every writer's command line takes the same arguments (`convert_scene` in Python):

- `convert (contents|history) (compact|original|plist) IN OUT` reads IN in any encoding and writes OUT, which must not exist. It writes a temporary file beside OUT and renames it, so a refusal or a failed write exits 1 with a message and leaves no OUT.
- `convert-scene (compact|original) IN_DIR OUT_DIR` writes a converted copy of a scene directory. OUT_DIR must not exist.
  - It converts every `contents{N}.vmaxb`, `contents{N}.selection.vmaxb` and `history{N}.vmaxhvsb`, and every `contents{N}.scndata` that holds voxel contents ([history](history.md#imported-meshes-and-textures)). It leaves a file as it is when it is empty or already in the target encoding: compact for compact, not compact for original. A file that does not read refuses the scene.
  - It copies every other file byte for byte. It reads `scene.json` first. Every file, `scene.json` included, must be a regular file once links are followed, as for the reader: it follows a link to a regular file, and refuses a FIFO, a device, a dangling link, a link to anything else, a link to a directory, and a directory named `scene.json` or like an object file. It opens files without blocking, so a FIFO or a device refuses the scene at once.
  - Then it changes only the digits of `v` in `scene.json`, the value of the top-level key `v`: to compact, 3, 4 and 5 become 6; to original, 6 becomes 5. It refuses any `v` outside 0–6, and below 3 for compact.
  - It builds the copy in a temporary directory beside OUT_DIR and renames it at the end, so a refusal leaves no OUT_DIR.

## Checking a writer

Run `python3 -I interop/vectors.py COMMAND` for the reader vectors. Then run `python3 -I interop/convert.py COMMAND`: it converts every vector to all three encodings and compares each output with the expected bytes in `interop/vectors/converted/`, checks every A to B to A round trip, and converts a scene. On macOS, `python3 -I interop/convert.py --swift VMAX_OBJECT COMMAND` also compares with Swift's `vmax-object` and reads every output with it.
