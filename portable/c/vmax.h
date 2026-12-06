/* SPDX-License-Identifier: MIT
 * Voxel Max compact object records (SPEC.md section 4), ISO C99.
 * A view borrows its input buffer. Payloads remain in their stored encoding.
 * No allocation, external libraries or global state.
 */
#ifndef VOXELMAX_VMAX_H
#define VOXELMAX_VMAX_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VMAX_LIMIT UINT32_C(1073741824)
#define VMAX_UNKNOWN_SIZE UINT32_MAX
enum vmax_kind { VMAX_CONTENTS = 2, VMAX_HISTORY = 3 };
enum vmax_codec { VMAX_RAW, VMAX_LZ4, VMAX_LZFSE };
enum vmax_type { VMAX_NONE, VMAX_META, VMAX_SIDX, VMAX_SDAT, VMAX_SMSK, VMAX_MASK };
typedef struct {
    unsigned kind, type, codec, more;
    uint32_t decoded_size;
    const uint8_t *stored;
    size_t size;
} vmax_record;

static inline uint32_t vmax_crc32c(const uint8_t *p, size_t n, uint32_t seed) {
    uint32_t v = ~seed;
    while (n--) {
        v ^= *p++;
        for (unsigned i = 0; i < 8; ++i)
            v = (v >> 1) ^ ((0u - (v & 1u)) & UINT32_C(0x82f63b78));
    }
    return ~v;
}

static inline int vmax_length(const uint8_t *p, size_t n, size_t *at, uint32_t *value) {
    uint64_t v = 0;
    for (unsigned shift = 0; shift <= 28 && *at < n; shift += 7) {
        unsigned byte = p[(*at)++];
        v |= (uint64_t)(byte & 127u) << shift;
        if (v > VMAX_LIMIT) return 0;
        if (!(byte & 128u)) { *value = (uint32_t)v; return 1; }
    }
    return 0;
}

static inline size_t vmax_put_length(uint8_t *p, uint32_t v) {
    size_t n = 0;
    do {
        unsigned low = v & 127u;
        v >>= 7;
        p[n++] = (uint8_t)(low | (v ? 128u : 0u));
    } while (v);
    return n;
}

/* Start at offset zero. Returns 1 on success, 0 for malformed input.
 * Stop after more == 0. The caller checks the expected kind and record set. */
static inline int vmax_next(const uint8_t *file, size_t size, size_t *offset, vmax_record *out) {
    size_t pos = *offset;
    if (!file || size < 9 || memcmp(file, "VXC\032", 4)) return 0;
    if (!pos) pos = 4;
    if (pos < 4 || pos >= size) return 0;
    size_t start = pos;
    unsigned tag = file[pos++];
    vmax_record r;
    r.kind = tag >> 6;
    r.type = tag & 7;
    r.codec = (tag >> 3) & 3;
    r.more = (tag >> 5) & 1;
    if (r.kind < 2 || r.kind != file[4] >> 6 || r.type > VMAX_MASK || r.codec > VMAX_LZFSE) return 0;
    uint32_t stored = 0;
    if (r.more && !vmax_length(file, size, &pos, &stored)) return 0;
    r.decoded_size = VMAX_UNKNOWN_SIZE;
    if (r.codec && (r.more || r.type != VMAX_META)) {
        if (!vmax_length(file, size, &pos, &r.decoded_size)) return 0;
    } else if (r.codec == VMAX_LZ4) return 0;
    if (size - pos < 4) return 0;
    r.size = r.more ? stored : size - pos - 4;
    if (r.size > VMAX_LIMIT || r.size > size - pos - 4) return 0;
    if (!r.codec) r.decoded_size = (uint32_t)r.size;
    if (r.type == VMAX_NONE && (start != 4 || r.kind != VMAX_HISTORY || r.more || r.codec || r.size)) return 0;
    if (r.type == VMAX_META && r.kind != VMAX_CONTENTS) return 0;
    r.stored = file + pos;
    uint32_t crc = vmax_crc32c(file + start, pos - start, vmax_crc32c(r.stored, r.size, 0));
    pos += r.size;
    for (unsigned i = 0; i < 4; ++i) if (file[pos++] != (uint8_t)(crc >> (8*i))) return 0;
    if (r.more && size - pos < 5) return 0;
    *offset = pos;
    *out = r;
    return 1;
}

/* Encode one record, excluding the file magic. Pass dst=NULL for the byte
 * count. Input and destination must not overlap. Returns zero on error. */
static inline size_t vmax_write_record(uint8_t *dst, size_t cap, const vmax_record *r) {
    uint8_t h[11];
    size_t n = 1;
    if (!r || r->kind < 2 || r->kind > 3 || r->type > VMAX_MASK || r->codec > VMAX_LZFSE ||
        r->more > 1 || r->size > VMAX_LIMIT || (r->size && !r->stored)) return 0;
    if (r->type == VMAX_NONE && (r->kind != VMAX_HISTORY || r->more || r->codec || r->size)) return 0;
    if (r->type == VMAX_META && r->kind != VMAX_CONTENTS) return 0;
    h[0] = (uint8_t)((r->kind << 6) | (r->more << 5) | (r->codec << 3) | r->type);
    if (r->more) n += vmax_put_length(h+n, (uint32_t)r->size);
    if (r->codec && (r->more || r->type != VMAX_META)) {
        if (r->decoded_size > VMAX_LIMIT) return 0;
        n += vmax_put_length(h+n, r->decoded_size);
    } else if (r->codec == VMAX_LZ4) return 0;
    size_t need = n + r->size + 4;
    if (!dst) return need;
    if (cap < need) return 0;
    memcpy(dst, h, n);
    if (r->size) memcpy(dst+n, r->stored, r->size);
    uint32_t crc = vmax_crc32c(h, n, vmax_crc32c(r->stored, r->size, 0));
    for (unsigned i = 0; i < 4; ++i) dst[n+r->size+i] = (uint8_t)(crc >> (8*i));
    return need;
}

/* Optional full codec on Apple platforms. Link libVXSceneBridge for these two
 * functions only. Input may be original, compact or a decoded binary plist.
 * 0: success, 1: invalid arguments, 2: invalid/unsupported object data.
 * On success release *out exactly once using vmax_release(). */
enum vmax_output { VMAX_ORIGINAL_FILE = 1, VMAX_COMPACT_FILE = 2, VMAX_BINARY_PLIST = 3 };
#ifdef __cplusplus
extern "C" {
#endif
int32_t vmax_convert(uint32_t kind, uint32_t output, const uint8_t *input, size_t length,
                     uint8_t **out, size_t *out_length);
void vmax_release(uint8_t *out);
#ifdef __cplusplus
}
#endif
#endif
