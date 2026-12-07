# Writing object files

This guide covers the choices a writer makes that [the specification](../SPEC.md) leaves open: record order, codecs, run boundaries, packing modes, the plist layout and the compressors. Every writer in this repository follows it, so they all produce the same bytes. The Python writer (`portable/python/vmax.py`) is the executable reference: each section names the function that implements it. If this guide and that code disagree, one of them has a bug; report it.

## What must match

| Output | Must be byte-identical with |
|---|---|
| Records stored raw or with LZFSE, and every original-encoding and plist file | Swift's `VXSceneFormat` writer, and every portable writer |
| Records stored with LZ4 | Every portable writer. Swift uses Apple's LZ4 encoder, which is not public, so its LZ4 bytes differ; the decompressed payloads are the same. |

Converting a compact file to the compact encoding returns the input unchanged. A writer refuses (writes nothing) when its own reader would refuse the result, for example a snapshot that cannot be written in the original encoding because its stats do not cover its voxels.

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

**LZVN** (`_lzvn_encode`). The open-source reference `lzvn_encode_buffer`. It matches Apple on 339 of 400 generated inputs under 4 KiB; on the rest, Apple chooses different matches. Writers here produce the reference's bytes, and every reader accepts both.

**LZ4** (`lz4_encode`). A greedy encoder producing an LZ4 raw block, which `compression_decode_buffer` with `COMPRESSION_LZ4_RAW` decodes:
- The hash table has 4,096 entries, each holding the last position seen. All entries start empty.
- At position *i*, while *i* ≤ *n* − 13:
  - Let *v* be the 4 bytes at *i* read little-endian, and *h* = ((*v* × 2654435761) mod 2³²) >> 20.
  - Read the candidate *c* stored at *h*, then store *i* there.
  - When *c* exists, *i* − *c* ≤ 65,535, and the 4 bytes at *c* equal the 4 bytes at *i*: extend the match while *i* + *m* < *n* − 5 and the bytes agree. Emit the pending literals and the match (offset *i* − *c*, length *m*), then continue at *i* + *m*.
  - Otherwise move to *i* + 1.
- The remaining bytes end the block as literals.
- Token, length and offset bytes follow the LZ4 block format.

## Checking a writer

Run `python3 -I interop/vectors.py COMMAND` for the reader vectors. Then convert every vector to all three encodings and compare with the expected bytes: the conversion vectors and their checker are added with the first writer. On macOS, also read every output with Swift `vmax-object (contents|history) read`.
