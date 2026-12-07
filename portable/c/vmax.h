/* SPDX-License-Identifier: MIT
 * Voxel Max .vmax reader in one ISO C99 header, libc only.
 *
 * The compact record API below (vmax_crc32c, vmax_next, vmax_write_record) is
 * header-only: a view borrows its input buffer, payloads remain in their stored
 * encoding, and it needs no allocation or global state.
 *
 * The reader (scenes, object files, palettes, animations) is declared after it.
 * Define VMAX_IMPLEMENTATION in exactly one translation unit before including
 * this file to compile its definitions. The LZFSE decoder in the implementation
 * is ported from the reference implementation and keeps its BSD-3-Clause notice.
 */
#ifndef VOXELMAX_VMAX_H
#define VOXELMAX_VMAX_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VMAX_LIMIT UINT32_C(1073741824)
/* Fuzzing builds skip checksum comparisons so mutations reach the parsers behind them. */
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
#define VMAX_CHECKSUM_OK(computed, stored) ((void)(computed), (void)(stored), 1)
#else
#define VMAX_CHECKSUM_OK(computed, stored) ((computed) == (stored))
#endif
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
    uint32_t stored_crc = (uint32_t)file[pos] | (uint32_t)file[pos+1] << 8 | (uint32_t)file[pos+2] << 16 |
                          (uint32_t)file[pos+3] << 24;
    pos += 4;
    if (!VMAX_CHECKSUM_OK(crc, stored_crc)) return 0;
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

/* Reader. Functions returning const char * return NULL on success and a
 * static English message on failure. Every pointer inside a result stays valid
 * until the matching *_free call. */

/* One tree type for binary property lists, JSON and CBOR. */
enum vmax_value_type {
    VMAX_NULL, VMAX_BOOL, VMAX_INT, VMAX_REAL, VMAX_DATE, VMAX_DATA, VMAX_STRING, VMAX_UID,
    VMAX_ARRAY, VMAX_DICT, VMAX_UNSIGNED, VMAX_NEGATIVE, VMAX_TAG, VMAX_SIMPLE, VMAX_UNDEFINED
};
typedef struct vmax_value vmax_value;
struct vmax_value {
    int type;
    unsigned width;      /* VMAX_INT: 1, 2, 4, 8 or 16 stored bytes, JSON 8, or 0 beyond int64; VMAX_REAL: 4 or 8 */
    uint64_t u, hi;      /* BOOL 0/1; INT low and high 64 bits; UID; CBOR argument, tag or simple value */
    double d;            /* REAL; DATE in seconds since 1 January 2001; JSON INT as the nearest double */
    size_t n;            /* bytes of DATA and STRING, items of ARRAY and SET, pairs of DICT, JSON INT text */
    const uint8_t *s;    /* DATA bytes, STRING as UTF-8 (not terminated), JSON INT as written */
    vmax_value *items;   /* ARRAY and SET items; DICT key i at 2i, value at 2i+1; TAG content */
};
const vmax_value *vmax_dict_get(const vmax_value *dict, const char *key);
const char *vmax_plist_read(const uint8_t *data, size_t size, vmax_value **root, void **owner);
const char *vmax_json_read(const uint8_t *data, size_t size, vmax_value **root, void **owner);
void vmax_owner_free(void *owner);

typedef struct {
    int64_t count, selected_count, extent_order;
    int64_t min[4], max[4], selected_min[4], selected_max[4], extent_min[4], extent_max[4]; /* x, y, z, w */
    int has_region, flat;
    int64_t region_min[3], region_max[3];
    int has_position_sum, has_extent_count, has_selected_position_sum;
    int64_t position_sum[3], extent_count, selected_position_sum[3];
} vmax_stats;

enum vmax_voxels_state { VMAX_VOXELS_ABSENT, VMAX_VOXELS_EMPTY, VMAX_VOXELS_SPAN };
enum vmax_mask_state { VMAX_MASK_ABSENT, VMAX_MASK_EMPTY, VMAX_MASK_PRESENT };
typedef struct {
    int64_t session, chunk, type;
    int voxels;                    /* vmax_voxels_state */
    uint32_t first, count;         /* first local Morton index and number of pairs */
    const uint8_t *bytes;          /* 2 * count interleaved layer and colour bytes */
    vmax_stats stats;
    int mask[2];                   /* occupied, deselected: vmax_mask_state */
    const uint8_t *mask_bytes[2];  /* 256 bytes when present */
    const uint8_t *extras;         /* CBOR value of the conversion extension, NULL when none */
    size_t extras_size;
} vmax_snapshot;

typedef struct {
    unsigned kind;                 /* VMAX_CONTENTS or VMAX_HISTORY */
    const vmax_value *metadata;    /* contents: object metadata dictionary; original snapshot objects
                                      show an empty snapshots array, as in the compact META record */
    int legacy;                    /* contents with object version 0-3: voxels in the chunk arrays */
    size_t snapshot_count;
    vmax_snapshot *snapshots;
    void *owner;
} vmax_object;

typedef struct { int64_t x, y, z; uint8_t layer, colour; } vmax_voxel;

const char *vmax_object_read(const uint8_t *data, size_t size, unsigned kind, vmax_object *out);
void vmax_object_free(vmax_object *object);
/* Visit the object's voxels sorted by x, y, z, layer, colour (interop/vectors/README.md).
 * A nonzero return from each stops the walk with an error. */
const char *vmax_object_voxels(const vmax_object *object, int (*each)(void *context, const vmax_voxel *voxel),
                               void *context);
/* The object summary of interop/vectors/README.md: *text is NUL-terminated; free() it. */
const char *vmax_object_summary(const vmax_object *object, char **text, size_t *size);

enum vmax_palette_source {
    VMAX_PALETTE_DEFAULT, VMAX_PALETTE_SETTINGS, VMAX_PALETTE_SETTINGS_PNG, VMAX_PALETTE_PNG, VMAX_PALETTE_PICTURE
};
typedef struct {
    int source;                    /* vmax_palette_source */
    size_t color_count;
    uint8_t colors[255 * 4];       /* RGBA */
    const vmax_value *settings;    /* the settings dictionary when it counts, else NULL; the dictionaries
                                      in its "materials" array apply for sources settings and settings+png */
} vmax_palette;

enum vmax_contents_state { VMAX_CONTENTS_VOXELS, VMAX_CONTENTS_MESH, VMAX_CONTENTS_MISSING, VMAX_CONTENTS_ERROR };
typedef struct {
    const vmax_value *json;        /* the object's dictionary in scene.json, every key as written */
    const vmax_value *id;          /* its "id" string, or in version 2 the ID string before it */
    int contents_state;            /* vmax_contents_state */
    const char *contents_error;
    vmax_object contents;          /* objects naming one file share its decode; owner is NULL in all but the first */
    vmax_palette palette;
} vmax_scene_object;
typedef struct {
    const vmax_value *json;        /* scene.json */
    int64_t version;
    size_t object_count, group_count;
    vmax_scene_object *objects;
    const vmax_value *groups;      /* group_count dictionaries, each with an "id" string */
    const vmax_value *animation;   /* the animations.vmaxa object; NULL when the file is absent or invalid */
    int animation_error;           /* animations.vmaxa cannot be read, or is not UTF-8 JSON with an object at its root */
    void *owner;
} vmax_scene;

/* A .vmax directory, a .vmax.zip, or a single-file ZIP .vmax. */
const char *vmax_scene_open(const char *path, vmax_scene *out);
const char *vmax_scene_read_zip(const uint8_t *data, size_t size, vmax_scene *out);
void vmax_scene_free(vmax_scene *scene);
/* The scene summary of the reader contract: *text is NUL-terminated; free() it. */
const char *vmax_scene_summary(const vmax_scene *scene, char **text, size_t *size);

/* Whole-file read; 1 when the file cannot be opened or is not a regular file, -1 on a read or memory error. */
int vmax_read_file(const char *path, uint8_t **data, size_t *size);
#ifdef __cplusplus
}
#endif
#endif

#ifdef VMAX_IMPLEMENTATION
#ifndef VOXELMAX_VMAX_IMPLEMENTATION
#define VOXELMAX_VMAX_IMPLEMENTATION
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#define VMAX_POSIX 1
#endif

/* Cap on output whose size the input does not fix in advance: inflated
 * metadata and original files, voxel expansion, archive entries. */
#ifndef VMAX_BUDGET
#define VMAX_BUDGET ((size_t)VMAX_LIMIT)
#endif
#define VMAX_MAX_DEPTH 100

typedef union vmax_block {
    struct { union vmax_block *next; size_t used, size; } h;
    double align_d;
    uint64_t align_u;
    void *align_p;
} vmax_block;
typedef struct vmax_owned { struct vmax_owned *next; void *p; } vmax_owned;
typedef struct { vmax_block *head; vmax_owned *owned; } vmax_arena;

static void *vmax_alloc(vmax_arena *a, size_t n) {
    vmax_block *b = a->head;
    size_t need;
    if (n > (size_t)-1 / 2) return NULL;
    need = (n + 7) & ~(size_t)7;
    if (!need) need = 8;
    if (!b || b->h.size - b->h.used < need) {
        size_t size = need > 65536 ? need : 65536;
        b = (vmax_block *)calloc(1, sizeof(vmax_block) + size);
        if (!b) return NULL;
        b->h.size = size;
        if (a->head && need > 4096) {
            b->h.next = a->head->h.next;
            a->head->h.next = b;
        } else {
            b->h.next = a->head;
            a->head = b;
        }
    }
    b->h.used += need;
    return (unsigned char *)(b + 1) + b->h.used - need;
}

static void *vmax_alloc_array(vmax_arena *a, size_t count, size_t size) {
    if (size && count > ((size_t)-1 / 2) / size) return NULL;
    return vmax_alloc(a, count * size);
}

static int vmax_adopt(vmax_arena *a, void *p) {
    vmax_owned *o = (vmax_owned *)vmax_alloc(a, sizeof *o);
    if (!o) { free(p); return 0; }
    o->p = p;
    o->next = a->owned;
    a->owned = o;
    return 1;
}

static void vmax_arena_free(vmax_arena *a) {
    vmax_owned *o;
    vmax_block *b = a->head;
    for (o = a->owned; o; o = o->next) free(o->p);
    while (b) {
        vmax_block *next = b->h.next;
        free(b);
        b = next;
    }
    a->head = NULL;
    a->owned = NULL;
}

static vmax_arena *vmax_arena_new(void) { return (vmax_arena *)calloc(1, sizeof(vmax_arena)); }

void vmax_owner_free(void *owner) {
    if (!owner) return;
    vmax_arena_free((vmax_arena *)owner);
    free(owner);
}

typedef struct { uint8_t *p; size_t n, cap; } vmax_buf;

static int vmax_reserve(vmax_buf *b, size_t extra) {
    size_t cap;
    uint8_t *p;
    if (b->p && extra <= b->cap - b->n) return 1;
    if (extra > (size_t)-1 / 2 - b->n) return 0;
    cap = b->cap ? b->cap : 256;
    while (cap - b->n < extra) cap *= 2;
    p = (uint8_t *)realloc(b->p, cap);
    if (!p) return 0;
    b->p = p;
    b->cap = cap;
    return 1;
}

static int vmax_put(vmax_buf *b, const void *p, size_t n) {
    if (!vmax_reserve(b, n)) return 0;
    if (n) memcpy(b->p + b->n, p, n);
    b->n += n;
    return 1;
}

static int vmax_putc(vmax_buf *b, int c) {
    uint8_t byte = (uint8_t)c;
    return vmax_put(b, &byte, 1);
}

static int vmax_printf(vmax_buf *b, const char *format, ...) {
    va_list args;
    int n;
    va_start(args, format);
    n = vsnprintf(NULL, 0, format, args);
    va_end(args);
    if (n < 0 || !vmax_reserve(b, (size_t)n + 1)) return 0;
    va_start(args, format);
    vsnprintf((char *)b->p + b->n, (size_t)n + 1, format, args);
    va_end(args);
    b->n += (size_t)n;
    return 1;
}

static uint32_t vmax_le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t vmax_le32(const uint8_t *p) { return vmax_le16(p) | vmax_le16(p + 2) << 16; }
static uint64_t vmax_le64(const uint8_t *p) { return (uint64_t)vmax_le32(p) | (uint64_t)vmax_le32(p + 4) << 32; }
static uint64_t vmax_be(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}

static uint32_t vmax_crc32(const uint8_t *p, size_t n, uint32_t crc) {
    crc = ~crc;
    while (n--) {
        unsigned i;
        crc ^= *p++;
        for (i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((0u - (crc & 1u)) & UINT32_C(0xedb88320));
    }
    return ~crc;
}

typedef struct { uint32_t h[8]; uint64_t length; uint8_t block[64]; size_t used; } vmax_sha256;

static uint32_t vmax_ror(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void vmax_sha256_block(vmax_sha256 *s, const uint8_t *p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6],
                    h = s->h[7];
    unsigned i;
    for (i = 0; i < 16; ++i)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 64; ++i) {
        uint32_t s0 = vmax_ror(w[i - 15], 7) ^ vmax_ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = vmax_ror(w[i - 2], 17) ^ vmax_ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (i = 0; i < 64; ++i) {
        uint32_t t1 = h + (vmax_ror(e, 6) ^ vmax_ror(e, 11) ^ vmax_ror(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint32_t t2 = (vmax_ror(a, 2) ^ vmax_ror(a, 13) ^ vmax_ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s->h[0] += a;
    s->h[1] += b;
    s->h[2] += c;
    s->h[3] += d;
    s->h[4] += e;
    s->h[5] += f;
    s->h[6] += g;
    s->h[7] += h;
}

static void vmax_sha256_init(vmax_sha256 *s) {
    static const uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, h, sizeof h);
    s->length = 0;
    s->used = 0;
}

static void vmax_sha256_add(vmax_sha256 *s, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    s->length += n;
    while (n) {
        size_t take = 64 - s->used < n ? 64 - s->used : n;
        memcpy(s->block + s->used, p, take);
        s->used += take;
        p += take;
        n -= take;
        if (s->used == 64) {
            vmax_sha256_block(s, s->block);
            s->used = 0;
        }
    }
}

static void vmax_sha256_hex(vmax_sha256 *s, char out[65]) {
    uint64_t bits = s->length * 8;
    uint8_t pad = 0x80, length[8];
    unsigned i;
    vmax_sha256_add(s, &pad, 1);
    pad = 0;
    while (s->used != 56) vmax_sha256_add(s, &pad, 1);
    for (i = 0; i < 8; ++i) length[i] = (uint8_t)(bits >> (56 - 8 * i));
    vmax_sha256_add(s, length, 8);
    for (i = 0; i < 32; ++i) snprintf(out + 2 * i, 3, "%02x", (unsigned)(s->h[i / 4] >> (24 - 8 * (i % 4))) & 255u);
}

static void vmax_sha256_of(const void *data, size_t n, char out[65]) {
    vmax_sha256 s;
    vmax_sha256_init(&s);
    vmax_sha256_add(&s, data, n);
    vmax_sha256_hex(&s, out);
}

/* Plain LZ4 block (Apple COMPRESSION_LZ4_RAW) into exactly size bytes. */
static const char *vmax_lz4(const uint8_t *in, size_t n, uint8_t *out, size_t size) {
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned token = in[i++];
        size_t literal = token >> 4, match, offset, k;
        if (literal == 15) {
            unsigned byte;
            do {
                if (i == n || literal > size) return "truncated LZ4 literal length";
                byte = in[i++];
                literal += byte;
            } while (byte == 255);
        }
        if (literal > n - i || literal > size - o) return "LZ4 literal beyond its block";
        memcpy(out + o, in + i, literal);
        i += literal;
        o += literal;
        if (i == n) break;
        if (n - i < 2) return "truncated LZ4 match";
        offset = vmax_le16(in + i);
        i += 2;
        if (!offset || offset > o) return "LZ4 match offset outside the output";
        match = (token & 15) + 4;
        if ((token & 15) == 15) {
            unsigned byte;
            do {
                if (i == n || match > size) return "truncated LZ4 match length";
                byte = in[i++];
                match += byte;
            } while (byte == 255);
        }
        if (match > size - o) return "LZ4 match beyond the declared size";
        for (k = 0; k < match; ++k, ++o) out[o] = out[o - offset];
    }
    return o == size ? NULL : "LZ4 block shorter than the declared size";
}

/* LZFSE and LZVN decoding, ported from the reference implementation
 * (github.com/lzfse/lzfse: lzfse_decode_base.c, lzfse_fse.c, lzfse_fse.h,
 * lzfse_internal.h, lzvn_decode_base.c). Changes from the original: one-shot
 * decoding into a bounded, growing buffer; offsets instead of pointers; every
 * read and write checked; each block must produce exactly its declared size.
 *
 * Copyright (c) 2015-2016, Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * 1.  Redistributions of source code must retain the above copyright notice,
 *     this list of conditions and the following disclaimer.
 *
 * 2.  Redistributions in binary form must reproduce the above copyright notice,
 *     this list of conditions and the following disclaimer in the documentation
 *     and/or other materials provided with the distribution.
 *
 * 3.  Neither the name of the copyright holder(s) nor the names of any contributors
 *     may be used to endorse or promote products derived from this software without
 *     specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
 * SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
 * TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 */

#define VMAX_LZFSE_L_SYMBOLS 20
#define VMAX_LZFSE_M_SYMBOLS 20
#define VMAX_LZFSE_D_SYMBOLS 64
#define VMAX_LZFSE_LITERAL_SYMBOLS 256
#define VMAX_LZFSE_L_STATES 64
#define VMAX_LZFSE_M_STATES 64
#define VMAX_LZFSE_D_STATES 256
#define VMAX_LZFSE_LITERAL_STATES 1024
#define VMAX_LZFSE_MATCHES_PER_BLOCK 10000
#define VMAX_LZFSE_LITERALS_PER_BLOCK (4 * VMAX_LZFSE_MATCHES_PER_BLOCK)
#define VMAX_LZFSE_MAX_M_VALUE 2359

typedef struct { int8_t k; uint8_t symbol; int16_t delta; } vmax_fse_entry;
typedef struct { uint8_t total_bits, value_bits; int16_t delta; int32_t vbase; } vmax_fse_value_entry;
typedef struct { uint64_t accum; int bits; } vmax_fse_in;

typedef struct {
    uint16_t l_freq[VMAX_LZFSE_L_SYMBOLS], m_freq[VMAX_LZFSE_M_SYMBOLS], d_freq[VMAX_LZFSE_D_SYMBOLS];
    uint16_t literal_freq[VMAX_LZFSE_LITERAL_SYMBOLS];
    vmax_fse_value_entry l_table[VMAX_LZFSE_L_STATES], m_table[VMAX_LZFSE_M_STATES], d_table[VMAX_LZFSE_D_STATES];
    vmax_fse_entry literal_table[VMAX_LZFSE_LITERAL_STATES];
    uint8_t literals[VMAX_LZFSE_LITERALS_PER_BLOCK + 64];
} vmax_lzfse_state;

static const uint8_t vmax_l_extra_bits[VMAX_LZFSE_L_SYMBOLS] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                                                0, 0, 0, 0, 0, 0, 2, 3, 5, 8};
static const int32_t vmax_l_base_value[VMAX_LZFSE_L_SYMBOLS] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                                                10, 11, 12, 13, 14, 15, 16, 20, 28, 60};
static const uint8_t vmax_m_extra_bits[VMAX_LZFSE_M_SYMBOLS] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                                                0, 0, 0, 0, 0, 0, 3, 5, 8, 11};
static const int32_t vmax_m_base_value[VMAX_LZFSE_M_SYMBOLS] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                                                10, 11, 12, 13, 14, 15, 16, 24, 56, 312};
static const uint8_t vmax_d_extra_bits[VMAX_LZFSE_D_SYMBOLS] = {
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7,
    8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15};
static const int32_t vmax_d_base_value[VMAX_LZFSE_D_SYMBOLS] = {
    0,     1,     2,     3,     4,     6,     8,      10,     12,     16,     20,    24,    28,    36,    44,    52,
    60,    76,    92,    108,   124,   156,   188,    220,    252,    316,    380,   444,   508,   636,   764,   892,
    1020,  1276,  1532,  1788,  2044,  2556,  3068,   3580,   4092,   5116,   6140,  7164,  8188,  10236, 12284, 14332,
    16380, 20476, 24572, 28668, 32764, 40956, 49148,  57340,  65532,  81916,  98300, 114684, 131068, 163836, 196604, 229372};

static int vmax_clz32(uint32_t v) {
    int n = 0;
    while (!(v & UINT32_C(0x80000000))) {
        v <<= 1;
        ++n;
    }
    return n;
}

static int vmax_freq_ok(const uint16_t *freq, int symbols, int states) {
    int i, sum = 0;
    for (i = 0; i < symbols; ++i) sum += freq[i];
    return sum <= states;
}

/* Tables leave unused states zero; every reachable state stays below the state count. */
static void vmax_fse_table(int states, int symbols, const uint16_t *freq, vmax_fse_entry *t) {
    int n_clz = vmax_clz32((uint32_t)states), i, at = 0;
    memset(t, 0, sizeof *t * (size_t)states);
    for (i = 0; i < symbols; ++i) {
        int f = freq[i], k, j0, j;
        if (!f) continue;
        k = vmax_clz32((uint32_t)f) - n_clz;
        j0 = ((2 * states) >> k) - f;
        for (j = 0; j < f; ++j, ++at) {
            t[at].symbol = (uint8_t)i;
            if (j < j0) {
                t[at].k = (int8_t)k;
                t[at].delta = (int16_t)(((f + j) << k) - states);
            } else {
                t[at].k = (int8_t)(k - 1);
                t[at].delta = (int16_t)((j - j0) << (k - 1));
            }
        }
    }
}

static void vmax_fse_value_table(int states, int symbols, const uint16_t *freq, const uint8_t *vbits,
                                 const int32_t *vbase, vmax_fse_value_entry *t) {
    int n_clz = vmax_clz32((uint32_t)states), i, at = 0;
    memset(t, 0, sizeof *t * (size_t)states);
    for (i = 0; i < symbols; ++i) {
        int f = freq[i], k, j0, j;
        if (!f) continue;
        k = vmax_clz32((uint32_t)f) - n_clz;
        j0 = ((2 * states) >> k) - f;
        for (j = 0; j < f; ++j, ++at) {
            t[at].value_bits = vbits[i];
            t[at].vbase = vbase[i];
            if (j < j0) {
                t[at].total_bits = (uint8_t)(k + vbits[i]);
                t[at].delta = (int16_t)(((f + j) << k) - states);
            } else {
                t[at].total_bits = (uint8_t)(k - 1 + vbits[i]);
                t[at].delta = (int16_t)((j - j0) << (k - 1));
            }
        }
    }
}

/* Bit streams are read backwards from *pos down to lower. */
static int vmax_fse_init(vmax_fse_in *s, int n, const uint8_t *base, size_t *pos, size_t lower) {
    if (n < -8 || n > 0) return 0;
    if (n) {
        if (*pos < lower || *pos - lower < 8) return 0;
        *pos -= 8;
        s->accum = vmax_le64(base + *pos);
        s->bits = n + 64;
    } else {
        if (*pos < lower || *pos - lower < 7) return 0;
        size_t i;
        *pos -= 7;
        s->accum = 0;
        for (i = 7; i-- > 0;) s->accum = s->accum << 8 | base[*pos + i];
        s->bits = 56;
    }
    return !(s->accum >> s->bits);
}

static int vmax_fse_flush(vmax_fse_in *s, const uint8_t *base, size_t *pos, size_t lower) {
    int nbits = (63 - s->bits) & -8;
    size_t nbytes = (size_t)nbits >> 3, i;
    uint64_t incoming = 0;
    if (*pos < lower || *pos - lower < nbytes) return 0;
    *pos -= nbytes;
    for (i = nbytes; i-- > 0;) incoming = incoming << 8 | base[*pos + i];
    if (nbits) s->accum = s->accum << nbits | incoming;
    s->bits += nbits;
    return 1;
}

static uint64_t vmax_fse_pull(vmax_fse_in *s, int n) {
    uint64_t result;
    if (n > s->bits) {
        s->bits = -1;
        return 0;
    }
    s->bits -= n;
    result = s->accum >> s->bits;
    s->accum &= s->bits ? (UINT64_MAX >> (64 - s->bits)) : 0;
    return result;
}

static uint8_t vmax_fse_decode(uint16_t *state, const vmax_fse_entry *t, vmax_fse_in *in) {
    vmax_fse_entry e = t[*state];
    *state = (uint16_t)((uint16_t)e.delta + (uint16_t)vmax_fse_pull(in, e.k));
    return e.symbol;
}

static int32_t vmax_fse_value(uint16_t *state, const vmax_fse_value_entry *t, vmax_fse_in *in) {
    vmax_fse_value_entry e = t[*state];
    uint32_t bits = (uint32_t)vmax_fse_pull(in, e.total_bits);
    *state = (uint16_t)(e.delta + (int32_t)(bits >> e.value_bits));
    return e.vbase + (int32_t)(bits & ((UINT32_C(1) << e.value_bits) - 1));
}

static int vmax_lzfse_freq_value(uint32_t bits, int *nbits) {
    static const int8_t nbits_table[32] = {2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14,
                                           2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14};
    static const int8_t value_table[32] = {0, 2, 1, 4, 0, 3, 1, -1, 0, 2, 1, 5, 0, 3, 1, -1,
                                           0, 2, 1, 6, 0, 3, 1, -1, 0, 2, 1, 7, 0, 3, 1, -1};
    uint32_t b = bits & 31;
    int n = nbits_table[b];
    *nbits = n;
    if (n == 8) return 8 + (int)((bits >> 4) & 0xf);
    if (n == 14) return 24 + (int)((bits >> 4) & 0x3ff);
    return value_table[b];
}

typedef struct {
    uint32_t n_raw, n_literals, n_matches, n_literal_payload, n_lmd_payload;
    int literal_bits, lmd_bits;
    uint16_t literal_state[4], l_state, m_state, d_state;
    size_t header_size;
} vmax_lzfse_header;

static uint32_t vmax_field(uint64_t v, int offset, int nbits) {
    return (uint32_t)((v >> offset) & ((UINT64_C(1) << nbits) - 1));
}

static const char *vmax_lzfse_v2_header(const uint8_t *p, size_t avail, vmax_lzfse_header *h, vmax_lzfse_state *s) {
    uint64_t v0, v1, v2;
    size_t at = 32, end;
    uint32_t accum = 0;
    int accum_bits = 0, i;
    uint16_t *dst[4];
    int counts[4] = {VMAX_LZFSE_L_SYMBOLS, VMAX_LZFSE_M_SYMBOLS, VMAX_LZFSE_D_SYMBOLS, VMAX_LZFSE_LITERAL_SYMBOLS};
    if (avail < 32) return "truncated LZFSE block header";
    v0 = vmax_le64(p + 8);
    v1 = vmax_le64(p + 16);
    v2 = vmax_le64(p + 24);
    h->n_raw = vmax_le32(p + 4);
    h->n_literals = vmax_field(v0, 0, 20);
    h->n_literal_payload = vmax_field(v0, 20, 20);
    h->n_matches = vmax_field(v0, 40, 20);
    h->literal_bits = (int)vmax_field(v0, 60, 3) - 7;
    for (i = 0; i < 4; ++i) h->literal_state[i] = (uint16_t)vmax_field(v1, 10 * i, 10);
    h->n_lmd_payload = vmax_field(v1, 40, 20);
    h->lmd_bits = (int)vmax_field(v1, 60, 3) - 7;
    h->header_size = vmax_field(v2, 0, 32);
    h->l_state = (uint16_t)vmax_field(v2, 32, 10);
    h->m_state = (uint16_t)vmax_field(v2, 42, 10);
    h->d_state = (uint16_t)vmax_field(v2, 52, 10);
    end = h->header_size;
    if (end > avail) return "truncated LZFSE block header";
    memset(s->l_freq, 0, sizeof s->l_freq);
    memset(s->m_freq, 0, sizeof s->m_freq);
    memset(s->d_freq, 0, sizeof s->d_freq);
    memset(s->literal_freq, 0, sizeof s->literal_freq);
    if (end == 32) return NULL;
    if (end < 32) return "invalid LZFSE header size";
    dst[0] = s->l_freq;
    dst[1] = s->m_freq;
    dst[2] = s->d_freq;
    dst[3] = s->literal_freq;
    for (i = 0; i < 4; ++i) {
        int j;
        for (j = 0; j < counts[i]; ++j) {
            int nbits = 0;
            while (at < end && accum_bits + 8 <= 32) {
                accum |= (uint32_t)p[at++] << accum_bits;
                accum_bits += 8;
            }
            dst[i][j] = (uint16_t)vmax_lzfse_freq_value(accum, &nbits);
            if (nbits > accum_bits) return "invalid LZFSE frequency table";
            accum >>= nbits;
            accum_bits -= nbits;
        }
    }
    if (accum_bits >= 8 || at != end) return "invalid LZFSE frequency table";
    return NULL;
}

static const char *vmax_lzfse_v1_header(const uint8_t *p, size_t avail, vmax_lzfse_header *h, vmax_lzfse_state *s) {
    int i;
    if (avail < 772) return "truncated LZFSE block header";
    h->n_raw = vmax_le32(p + 4);
    h->n_literals = vmax_le32(p + 12);
    h->n_matches = vmax_le32(p + 16);
    h->n_literal_payload = vmax_le32(p + 20);
    h->n_lmd_payload = vmax_le32(p + 24);
    h->literal_bits = (int32_t)vmax_le32(p + 28);
    for (i = 0; i < 4; ++i) h->literal_state[i] = (uint16_t)vmax_le16(p + 32 + 2 * i);
    h->lmd_bits = (int32_t)vmax_le32(p + 40);
    h->l_state = (uint16_t)vmax_le16(p + 44);
    h->m_state = (uint16_t)vmax_le16(p + 46);
    h->d_state = (uint16_t)vmax_le16(p + 48);
    for (i = 0; i < VMAX_LZFSE_L_SYMBOLS; ++i) s->l_freq[i] = (uint16_t)vmax_le16(p + 50 + 2 * i);
    for (i = 0; i < VMAX_LZFSE_M_SYMBOLS; ++i) s->m_freq[i] = (uint16_t)vmax_le16(p + 90 + 2 * i);
    for (i = 0; i < VMAX_LZFSE_D_SYMBOLS; ++i) s->d_freq[i] = (uint16_t)vmax_le16(p + 130 + 2 * i);
    for (i = 0; i < VMAX_LZFSE_LITERAL_SYMBOLS; ++i) s->literal_freq[i] = (uint16_t)vmax_le16(p + 258 + 2 * i);
    h->header_size = 772;
    return NULL;
}

static const char *vmax_lzfse_block(const uint8_t *src, size_t n, size_t at, vmax_lzfse_header *h,
                                    vmax_lzfse_state *s, vmax_buf *out) {
    size_t lit_end, lit_pos, lmd_start, lmd_pos, used = 0, start = out->n, i;
    vmax_fse_in in;
    uint16_t state[4], l_state, m_state, d_state;
    int32_t D = -1;
    if (h->n_literals > VMAX_LZFSE_LITERALS_PER_BLOCK || h->n_matches > VMAX_LZFSE_MATCHES_PER_BLOCK ||
        h->literal_state[0] >= VMAX_LZFSE_LITERAL_STATES || h->literal_state[1] >= VMAX_LZFSE_LITERAL_STATES ||
        h->literal_state[2] >= VMAX_LZFSE_LITERAL_STATES || h->literal_state[3] >= VMAX_LZFSE_LITERAL_STATES ||
        h->l_state >= VMAX_LZFSE_L_STATES || h->m_state >= VMAX_LZFSE_M_STATES || h->d_state >= VMAX_LZFSE_D_STATES ||
        !vmax_freq_ok(s->l_freq, VMAX_LZFSE_L_SYMBOLS, VMAX_LZFSE_L_STATES) ||
        !vmax_freq_ok(s->m_freq, VMAX_LZFSE_M_SYMBOLS, VMAX_LZFSE_M_STATES) ||
        !vmax_freq_ok(s->d_freq, VMAX_LZFSE_D_SYMBOLS, VMAX_LZFSE_D_STATES) ||
        !vmax_freq_ok(s->literal_freq, VMAX_LZFSE_LITERAL_SYMBOLS, VMAX_LZFSE_LITERAL_STATES))
        return "invalid LZFSE block header";
    if ((uint64_t)h->n_raw > (uint64_t)h->n_literals + (uint64_t)h->n_matches * VMAX_LZFSE_MAX_M_VALUE)
        return "LZFSE block larger than its matches allow";
    lit_end = at + h->header_size + h->n_literal_payload;
    lmd_start = lit_end;
    if (h->header_size > n - at || h->n_literal_payload > n - at - h->header_size ||
        h->n_lmd_payload > n - lit_end)
        return "truncated LZFSE block";
    vmax_fse_table(VMAX_LZFSE_LITERAL_STATES, VMAX_LZFSE_LITERAL_SYMBOLS, s->literal_freq, s->literal_table);
    vmax_fse_value_table(VMAX_LZFSE_L_STATES, VMAX_LZFSE_L_SYMBOLS, s->l_freq, vmax_l_extra_bits, vmax_l_base_value, s->l_table);
    vmax_fse_value_table(VMAX_LZFSE_M_STATES, VMAX_LZFSE_M_SYMBOLS, s->m_freq, vmax_m_extra_bits, vmax_m_base_value, s->m_table);
    vmax_fse_value_table(VMAX_LZFSE_D_STATES, VMAX_LZFSE_D_SYMBOLS, s->d_freq, vmax_d_extra_bits, vmax_d_base_value, s->d_table);

    lit_pos = lit_end;
    if (!vmax_fse_init(&in, h->literal_bits, src, &lit_pos, 0)) return "invalid LZFSE literal stream";
    memcpy(state, h->literal_state, sizeof state);
    for (i = 0; i < h->n_literals; i += 4) {
        if (!vmax_fse_flush(&in, src, &lit_pos, 0)) return "invalid LZFSE literal stream";
        s->literals[i + 0] = vmax_fse_decode(&state[0], s->literal_table, &in);
        s->literals[i + 1] = vmax_fse_decode(&state[1], s->literal_table, &in);
        s->literals[i + 2] = vmax_fse_decode(&state[2], s->literal_table, &in);
        s->literals[i + 3] = vmax_fse_decode(&state[3], s->literal_table, &in);
        if (in.bits < 0) return "invalid LZFSE literal stream";
    }

    if (!vmax_reserve(out, h->n_raw)) return "out of memory";
    lmd_pos = lmd_start + h->n_lmd_payload;
    if (!vmax_fse_init(&in, h->lmd_bits, src, &lmd_pos, lmd_start)) return "invalid LZFSE match stream";
    l_state = h->l_state;
    m_state = h->m_state;
    d_state = h->d_state;
    for (i = 0; i < h->n_matches; ++i) {
        int32_t L, M, new_d;
        size_t k, produced;
        if (!vmax_fse_flush(&in, src, &lmd_pos, lmd_start)) return "invalid LZFSE match stream";
        L = vmax_fse_value(&l_state, s->l_table, &in);
        M = vmax_fse_value(&m_state, s->m_table, &in);
        new_d = vmax_fse_value(&d_state, s->d_table, &in);
        if (in.bits < 0) return "invalid LZFSE match stream";
        D = new_d ? new_d : D;
        if ((uint32_t)L > ((h->n_literals + 3) & ~3u) - used) return "LZFSE literal beyond the block";
        produced = out->n;
        if (D < 0 || (size_t)D > produced + (size_t)L) return "LZFSE match distance outside the output";
        if ((size_t)L + (size_t)M > (size_t)h->n_raw - (produced - start)) return "LZFSE block larger than declared";
        memcpy(out->p + out->n, s->literals + used, (size_t)L);
        used += (size_t)L;
        out->n += (size_t)L;
        for (k = 0; k < (size_t)M; ++k, ++out->n) out->p[out->n] = out->p[out->n - (size_t)D];
    }
    if (out->n - start != h->n_raw) return "LZFSE block shorter than declared";
    return NULL;
}

/* LZVN payload into exactly size bytes appended to out; matches may reach earlier output. */
static const char *vmax_lzvn(const uint8_t *src, size_t n, vmax_buf *out, size_t size) {
    size_t i = 0, end, D = 0;
    if (!vmax_reserve(out, size)) return "out of memory";
    end = out->n + size;
    for (;;) {
        unsigned op;
        size_t opc_len = 1, L = 0, M = 0, k;
        int literal_only = 0;
        if (i >= n) return "LZVN stream without end marker";
        op = src[i];
        if (op == 6) {
            if (n - i < 8) return "truncated LZVN end marker";
            if (i + 8 != n || out->n != end) return "LZVN block length mismatch";
            return NULL;
        }
        if (op == 14 || op == 22) {
            ++i;
            continue;
        }
        if ((op >= 0x70 && op < 0x80) || (op >= 0xd0 && op < 0xe0) || (op < 0x40 && (op & 7) == 6))
            return "invalid LZVN opcode";
        if (op >= 0xe0) {
            if (op == 0xe0 || op == 0xf0) {
                if (n - i < 2) return "truncated LZVN opcode";
                opc_len = 2;
            }
            if (op < 0xf0) {
                literal_only = 1;
                L = op == 0xe0 ? (size_t)src[i + 1] + 16 : (op & 15);
            } else {
                M = op == 0xf0 ? (size_t)src[i + 1] + 16 : (op & 15);
            }
        } else if (op >= 0xa0 && op < 0xc0) {
            uint32_t opc23;
            opc_len = 3;
            if (n - i < 3) return "truncated LZVN opcode";
            opc23 = vmax_le16(src + i + 1);
            L = (op >> 3) & 3;
            M = (((op & 7) << 2) | (opc23 & 3)) + 3;
            D = opc23 >> 2;
        } else {
            L = op >> 6;
            M = ((op >> 3) & 7) + 3;
            if ((op & 7) == 7) {
                opc_len = 3;
                if (n - i < 3) return "truncated LZVN opcode";
                D = vmax_le16(src + i + 1);
            } else if ((op & 7) != 6) {
                opc_len = 2;
                if (n - i < 2) return "truncated LZVN opcode";
                D = (size_t)(op & 7) << 8 | src[i + 1];
            }
        }
        if (L > n - i - opc_len) return "truncated LZVN literal";
        if (L > end - out->n) return "LZVN block larger than declared";
        memcpy(out->p + out->n, src + i + opc_len, L);
        out->n += L;
        i += opc_len + L;
        if (literal_only) continue;
        if (!D || D > out->n) return "LZVN match distance outside the output";
        if (M > end - out->n) return "LZVN block larger than declared";
        for (k = 0; k < M; ++k, ++out->n) out->p[out->n] = out->p[out->n - D];
    }
}

static const char vmax_over_limit[] = "LZFSE output exceeds its limit";

/* Decode an LZFSE stream to its end marker, which ends at *end. Output above limit is vmax_over_limit. */
static const char *vmax_lzfse_to(const uint8_t *src, size_t n, vmax_buf *out, size_t limit, size_t *end) {
    size_t at = 0;
    vmax_lzfse_state *s = NULL;
    const char *error = NULL;
    for (;;) {
        uint32_t magic;
        if (n - at < 4) { error = "truncated LZFSE stream"; break; }
        magic = vmax_le32(src + at);
        if (magic == UINT32_C(0x24787662)) {
            *end = at + 4;
            break;
        }
        if (magic == UINT32_C(0x2d787662)) {
            uint32_t raw;
            if (n - at < 8) { error = "truncated LZFSE block header"; break; }
            raw = vmax_le32(src + at + 4);
            if (raw > n - at - 8) { error = "truncated LZFSE raw block"; break; }
            if (raw > limit - out->n) { error = vmax_over_limit; break; }
            if (!vmax_put(out, src + at + 8, raw)) { error = "out of memory"; break; }
            at += 8 + (size_t)raw;
        } else if (magic == UINT32_C(0x6e787662)) {
            uint32_t raw, payload;
            if (n - at < 12) { error = "truncated LZFSE block header"; break; }
            raw = vmax_le32(src + at + 4);
            payload = vmax_le32(src + at + 8);
            if (payload > n - at - 12) { error = "truncated LZVN block"; break; }
            if (raw > limit - out->n) { error = vmax_over_limit; break; }
            if ((uint64_t)raw > (uint64_t)payload * 271) { error = "LZVN block larger than its payload allows"; break; }
            if ((error = vmax_lzvn(src + at + 12, payload, out, raw))) break;
            at += 12 + (size_t)payload;
        } else if (magic == UINT32_C(0x31787662) || magic == UINT32_C(0x32787662)) {
            vmax_lzfse_header h;
            if (!s && !(s = (vmax_lzfse_state *)malloc(sizeof *s))) { error = "out of memory"; break; }
            error = magic == UINT32_C(0x32787662) ? vmax_lzfse_v2_header(src + at, n - at, &h, s)
                                                  : vmax_lzfse_v1_header(src + at, n - at, &h, s);
            if (error) break;
            if (h.n_raw > limit - out->n) { error = vmax_over_limit; break; }
            if ((error = vmax_lzfse_block(src, n, at, &h, s, out))) break;
            at += h.header_size + h.n_literal_payload + h.n_lmd_payload;
        } else {
            error = "invalid LZFSE block";
            break;
        }
    }
    free(s);
    return error;
}

/* Values */

static const vmax_value *vmax_dict_find(const vmax_value *dict, const uint8_t *key, size_t n) {
    size_t i;
    if (!dict || dict->type != VMAX_DICT) return NULL;
    for (i = 0; i < dict->n; ++i) {
        const vmax_value *k = &dict->items[2 * i];
        if (k->type == VMAX_STRING && k->n == n && (!n || !memcmp(k->s, key, n))) return &dict->items[2 * i + 1];
    }
    return NULL;
}

const vmax_value *vmax_dict_get(const vmax_value *dict, const char *key) {
    size_t i, n = strlen(key);
    if (!dict || dict->type != VMAX_DICT) return NULL;
    for (i = 0; i < dict->n; ++i) {
        const vmax_value *k = &dict->items[2 * i];
        if (k->type == VMAX_STRING && k->n == n && !memcmp(k->s, key, n)) return &dict->items[2 * i + 1];
    }
    return NULL;
}

static int vmax_is(const vmax_value *v, int type) { return v && v->type == type; }

static int vmax_is_key(const vmax_value *v, const char *key) {
    size_t n = strlen(key);
    return v->type == VMAX_STRING && v->n == n && !memcmp(v->s, key, n);
}

static int vmax_in_int64(double d) { return d >= -9223372036854775808.0 && d < 9223372036854775808.0; }

/* NSNumber.intValue: integers keep their low 64 bits, reals truncate and saturate. */
static int vmax_int_value(const vmax_value *v, int64_t *out) {
    if (!v) return 0;
    if (v->type == VMAX_INT || v->type == VMAX_BOOL) {
        *out = (int64_t)v->u;
        return 1;
    }
    if (v->type != VMAX_REAL) return 0;
    if (v->d != v->d) *out = 0;
    else if (v->d >= 9223372036854775808.0) *out = INT64_MAX;
    else if (v->d < -9223372036854775808.0) *out = INT64_MIN;
    else *out = (int64_t)v->d;
    return 1;
}

/* Int(exactly: NSNumber), which compares the saturated intValue with the number.
 * Plist integers of 1, 2, 4 and 16 bytes are unsigned; a 16-byte integer is its low 64 bits. */
static int vmax_exact_int(const vmax_value *v, int64_t *out) {
    if (!v) return 0;
    if (v->type == VMAX_BOOL || (v->type == VMAX_INT && v->width != 8)) {
        if (v->u > (uint64_t)INT64_MAX) return 0;
        *out = (int64_t)v->u;
        return 1;
    }
    if (v->type == VMAX_INT) {
        *out = (int64_t)v->u;
        return 1;
    }
    if (v->type == VMAX_REAL && vmax_in_int64(v->d) && (double)(int64_t)v->d == v->d) {
        *out = (int64_t)v->d;
        return 1;
    }
    if (v->type == VMAX_REAL && v->d == 9223372036854775808.0) {
        *out = INT64_MAX;
        return 1;
    }
    return 0;
}

static int vmax_is_number(const vmax_value *v) {
    return v && (v->type == VMAX_INT || v->type == VMAX_REAL || v->type == VMAX_BOOL);
}

/* Swift `is Bool` on a property list number: a Boolean, or a number equal to 0 or 1. */
static int vmax_bool_value(const vmax_value *v, int *out) {
    if (!vmax_is_number(v)) return 0;
    if (v->type == VMAX_REAL) {
        if (v->d != 0 && v->d != 1) return 0;
        *out = v->d == 1;
        return 1;
    }
    if (v->u > 1) return 0;
    *out = (int)v->u;
    return 1;
}

static int vmax_real_value(const vmax_value *v, double *out) {
    if (!v) return 0;
    if (v->type == VMAX_REAL) *out = v->d;
    else if (v->type == VMAX_INT) *out = v->width == 8 ? (double)(int64_t)v->u : (double)v->u;
    else return 0;
    return 1;
}

typedef struct { const uint8_t *s; size_t n, index; } vmax_key_ref;

static int vmax_key_cmp(const void *a, const void *b) {
    const vmax_key_ref *x = (const vmax_key_ref *)a, *y = (const vmax_key_ref *)b;
    size_t n = x->n < y->n ? x->n : y->n;
    int c = n ? memcmp(x->s, y->s, n) : 0;
    if (c) return c;
    if (x->n != y->n) return x->n < y->n ? -1 : 1;
    return x->index < y->index ? -1 : x->index > y->index;
}

/* JSON keeps the last of a repeated key; a property list may not repeat one. */
static const char *vmax_dedupe_keys(vmax_value *dict, int keep_last) {
    vmax_key_ref *refs;
    uint8_t *drop;
    size_t i, kept = 0;
    if (dict->n < 2) return NULL;
    refs = (vmax_key_ref *)malloc(dict->n * sizeof *refs);
    drop = (uint8_t *)calloc(dict->n, 1);
    if (!refs || !drop) {
        free(refs);
        free(drop);
        return "out of memory";
    }
    for (i = 0; i < dict->n; ++i) {
        refs[i].s = dict->items[2 * i].s;
        refs[i].n = dict->items[2 * i].n;
        refs[i].index = i;
    }
    qsort(refs, dict->n, sizeof *refs, vmax_key_cmp);
    for (i = 1; i < dict->n; ++i) {
        if (refs[i].n != refs[i - 1].n || (refs[i].n && memcmp(refs[i].s, refs[i - 1].s, refs[i].n))) continue;
        if (!keep_last) {
            free(refs);
            free(drop);
            return "property list dictionary repeats a key";
        }
        drop[refs[i - 1].index] = 1;
    }
    for (i = 0; i < dict->n; ++i) {
        if (drop[i]) continue;
        dict->items[2 * kept] = dict->items[2 * i];
        dict->items[2 * kept + 1] = dict->items[2 * i + 1];
        ++kept;
    }
    dict->n = kept;
    free(refs);
    free(drop);
    return NULL;
}

/* Binary property lists (Apple bplist00) */

/* Every decoded object is kept by index. size counts the values of its expanded tree, bytes the stored bytes of its
 * strings and data, height its depth below it. */
typedef struct { const vmax_value *v; uint64_t size, bytes; int height; unsigned char state; } vmax_bplist_memo;

typedef struct {
    const uint8_t *p;
    size_t n;
    unsigned offset_size, ref_size;
    uint64_t count, table;
    vmax_bplist_memo *memo;
    vmax_arena *arena;
} vmax_bplist;

static size_t vmax_utf8_put(uint8_t *out, uint32_t c) {
    if (c < 0x80) { out[0] = (uint8_t)c; return 1; }
    if (c < 0x800) { out[0] = (uint8_t)(0xc0 | c >> 6); out[1] = (uint8_t)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) {
        out[0] = (uint8_t)(0xe0 | c >> 12);
        out[1] = (uint8_t)(0x80 | ((c >> 6) & 63));
        out[2] = (uint8_t)(0x80 | (c & 63));
        return 3;
    }
    out[0] = (uint8_t)(0xf0 | c >> 18);
    out[1] = (uint8_t)(0x80 | ((c >> 12) & 63));
    out[2] = (uint8_t)(0x80 | ((c >> 6) & 63));
    out[3] = (uint8_t)(0x80 | (c & 63));
    return 4;
}

static const char *vmax_bplist_count(vmax_bplist *b, size_t *at, unsigned lo, uint64_t *count) {
    unsigned marker, width;
    if (lo != 15) {
        *count = lo;
        return NULL;
    }
    if (*at >= b->table) return "truncated property list";
    marker = b->p[(*at)++];
    if ((marker >> 4) != 1 || (marker & 15) > 4) return "invalid property list length";
    width = 1u << (marker & 15);
    if (b->table - *at < width) return "truncated property list";
    *count = vmax_be(b->p + *at + (width == 16 ? 8 : 0), width == 16 ? 8 : width);
    *at += width;
    if (*count > (uint64_t)INT64_MAX) return "invalid property list length";
    return NULL;
}

static const char vmax_bplist_collection[] = "property list collection";

static const char *vmax_bplist_scalar(vmax_bplist *b, uint64_t ref, vmax_value *v);

static const char *vmax_bplist_object(vmax_bplist *b, uint64_t ref, vmax_value *v, int depth) {
    vmax_bplist_memo *m;
    const char *error = NULL;
    if (ref >= b->count) return "property list reference out of range";
    m = &b->memo[ref];
    if (m->state == 1) return "property list contains a cycle";
    if (depth + m->height > VMAX_MAX_DEPTH) return "property list nested too deeply";
    if (m->state == 2) {
        *v = *m->v;
        return NULL;
    }
    m->state = 1;
    error = vmax_bplist_scalar(b, ref, v);
    if (error == vmax_bplist_collection) {
        size_t at, i;
        uint64_t count, refs, size = 1, bytes = 0, byte_budget = 64 * (uint64_t)b->n + (UINT64_C(64) << 20);
        unsigned lo, hi;
        int height = -1;
        at = (size_t)vmax_be(b->p + b->table + ref * b->offset_size, b->offset_size);
        hi = b->p[at] >> 4;
        lo = b->p[at] & 15;
        ++at;
        error = vmax_bplist_count(b, &at, lo, &count);
        refs = hi == 13 ? 2 * count : count;
        if (!error && (count > (b->table - at) / b->ref_size || refs > (b->table - at) / b->ref_size))
            error = "truncated property list";
        if (!error) {
            v->type = hi == 10 ? VMAX_ARRAY : VMAX_DICT;
            v->n = (size_t)count;
            if (refs && !(v->items = (vmax_value *)vmax_alloc_array(b->arena, (size_t)refs, sizeof(vmax_value))))
                error = "out of memory";
        }
        for (i = 0; i < refs && !error; ++i) {
            uint64_t child = vmax_be(b->p + at + i * b->ref_size, b->ref_size);
            size_t slot = hi == 13 ? (i < count ? 2 * i : 2 * (i - (size_t)count) + 1) : i;
            error = vmax_bplist_object(b, child, &v->items[slot], depth + 1);
            if (!error && hi == 13 && i < count && v->items[slot].type != VMAX_STRING)
                error = "property list dictionary key is not a string";
            if (!error) {
                size += b->memo[child].size;
                bytes += b->memo[child].bytes;
                if (b->memo[child].height > height) height = b->memo[child].height;
                if (size > b->n) error = "property list expands to more values than it has bytes";
                else if (bytes > byte_budget) error = "property list strings and data expand past 64 times its size plus 64 MiB";
            }
        }
        if (!error && hi == 13) error = vmax_dedupe_keys(v, 0);
        m->size = size;
        m->bytes = bytes;
        m->height = height + 1;
    } else m->size = 1;
    if (error) return error;
    m->state = 2;
    m->v = v;
    return NULL;
}

/* Decodes every object but arrays and dictionaries, for which it returns vmax_bplist_collection. */
static const char *vmax_bplist_scalar(vmax_bplist *b, uint64_t ref, vmax_value *v) {
    size_t at, avail, i;
    uint64_t off, count;
    unsigned marker, hi, lo;
    const char *error = NULL;
    off = vmax_be(b->p + b->table + ref * b->offset_size, b->offset_size);
    if (off < 8 || off >= b->table) return "property list offset out of range";
    at = (size_t)off;
    marker = b->p[at++];
    hi = marker >> 4;
    lo = marker & 15;
    avail = (size_t)b->table - at;
    memset(v, 0, sizeof *v);
    switch (hi) {
    case 0:
        if (lo == 0) v->type = VMAX_NULL;
        else if (lo == 8 || lo == 9) {
            v->type = VMAX_BOOL;
            v->u = lo == 9;
        } else return "invalid property list object";
        return NULL;
    case 1:
        if (lo > 4) return "invalid property list integer";
        v->type = VMAX_INT;
        v->width = 1u << lo;
        if (avail < v->width) return "truncated property list";
        if (v->width == 16) {
            v->hi = vmax_be(b->p + at, 8);
            v->u = vmax_be(b->p + at + 8, 8);
        } else v->u = vmax_be(b->p + at, v->width);
        return NULL;
    case 2:
    case 3:
        if ((hi == 2 && lo != 2 && lo != 3) || (hi == 3 && lo != 3)) return "invalid property list number";
        v->type = hi == 3 ? VMAX_DATE : VMAX_REAL;
        v->width = 1u << lo;
        if (avail < v->width) return "truncated property list";
        if (v->width == 4) {
            uint32_t bits = (uint32_t)vmax_be(b->p + at, 4);
            float f;
            memcpy(&f, &bits, 4);
            v->d = f;
        } else {
            uint64_t bits = vmax_be(b->p + at, 8);
            memcpy(&v->d, &bits, 8);
        }
        return NULL;
    case 4:
    case 5:
    case 6:
    case 8:
        break;
    case 10:
    case 13:
        return vmax_bplist_collection;
    default:
        return "invalid property list object";
    }
    if (hi == 8) {
        if (lo > 7 || avail < lo + 1u) return "invalid property list UID";
        v->type = VMAX_UID;
        v->u = vmax_be(b->p + at, lo + 1);
        return NULL;
    }
    if ((error = vmax_bplist_count(b, &at, lo, &count))) return error;
    avail = (size_t)b->table - at;
    b->memo[ref].bytes = hi == 6 ? 2 * count : count;
    if (hi == 4) {
        if (count > avail) return "truncated property list";
        v->type = VMAX_DATA;
        v->s = b->p + at;
        v->n = (size_t)count;
        return NULL;
    }
    if (hi == 5) {
        if (count > avail) return "truncated property list";
        for (i = 0; i < count; ++i)
            if (b->p[at + i] >= 0x80) return "property list ASCII string holds a byte above 0x7F";
        v->type = VMAX_STRING;
        v->s = b->p + at;
        v->n = (size_t)count;
        return NULL;
    }
    if (hi == 6) {
        uint8_t *out;
        size_t used = 0;
        if (count > avail / 2) return "truncated property list";
        if (!(out = (uint8_t *)vmax_alloc_array(b->arena, (size_t)count, 3))) return "out of memory";
        for (i = 0; i < count; ++i) {
            uint32_t c = vmax_be(b->p + at + 2 * i, 2) & 0xffffu;
            if (c >= 0xd800 && c < 0xdc00 && i + 1 < count) {
                uint32_t d = vmax_be(b->p + at + 2 * i + 2, 2) & 0xffffu;
                if (d >= 0xdc00 && d < 0xe000) {
                    c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00);
                    ++i;
                }
            }
            if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
            used += vmax_utf8_put(out + used, c);
        }
        v->type = VMAX_STRING;
        v->s = out;
        v->n = used;
        return NULL;
    }
    return "invalid property list object";
}

/* data must outlive the tree; nodes are allocated in arena. */
static const char *vmax_bplist_parse(const uint8_t *data, size_t n, vmax_arena *arena, vmax_value **root) {
    vmax_bplist b;
    const uint8_t *t;
    uint64_t top;
    const char *error;
    if (n < 8 + 1 + 32 || memcmp(data, "bplist00", 8)) return "not a binary property list";
    t = data + n - 32;
    memset(&b, 0, sizeof b);
    b.p = data;
    b.n = n;
    b.arena = arena;
    b.offset_size = t[6];
    b.ref_size = t[7];
    b.count = vmax_be(t + 8, 8);
    top = vmax_be(t + 16, 8);
    b.table = vmax_be(t + 24, 8);
    if (b.offset_size < 1 || b.offset_size > 8 || b.ref_size < 1 || b.ref_size > 8 || b.count < 1 ||
        top >= b.count || b.table < 9 || b.table >= n - 32 || b.count > (n - 32 - b.table) / b.offset_size ||
        b.table + b.count * b.offset_size != n - 32 ||
        (b.ref_size < 8 && (UINT64_C(1) << (8 * b.ref_size)) <= b.count) ||
        (b.offset_size < 8 && (UINT64_C(1) << (8 * b.offset_size)) <= b.table))
        return "invalid property list trailer";
    if (!(b.memo = (vmax_bplist_memo *)calloc((size_t)b.count, sizeof *b.memo))) return "out of memory";
    if (!(*root = (vmax_value *)vmax_alloc(arena, sizeof(vmax_value)))) error = "out of memory";
    else error = vmax_bplist_object(&b, top, *root, 0);
    free(b.memo);
    return error;
}

const char *vmax_plist_read(const uint8_t *data, size_t size, vmax_value **root, void **owner) {
    vmax_arena *a = vmax_arena_new();
    uint8_t *copy;
    const char *error;
    *owner = NULL;
    if (!a) return "out of memory";
    if (!(copy = (uint8_t *)vmax_alloc(a, size))) error = "out of memory";
    else {
        if (size) memcpy(copy, data, size);
        error = vmax_bplist_parse(copy, size, a, root);
    }
    if (error) vmax_owner_free(a);
    else *owner = a;
    return error;
}

/* The canonical metadata dump of interop/vectors/README.md. */
static const char *vmax_dump(const vmax_value *v, vmax_sha256 *h, int depth) {
    char text[40];
    size_t i;
    const char *error = NULL;
    if (depth > VMAX_MAX_DEPTH) return "property list nested too deeply";
    switch (v->type) {
    case VMAX_BOOL:
        vmax_sha256_add(h, v->u ? "T" : "F", 1);
        return NULL;
    case VMAX_INT:
        if (v->width == 8) snprintf(text, sizeof text, "i%lld", (long long)(int64_t)v->u);
        else snprintf(text, sizeof text, "i%llu", (unsigned long long)v->u);
        break;
    case VMAX_REAL:
    case VMAX_DATE:
        if (v->type == VMAX_REAL && v->width == 4) {
            float f = (float)v->d;
            uint32_t bits;
            memcpy(&bits, &f, 4);
            snprintf(text, sizeof text, "f%08lx", (unsigned long)bits);
        } else {
            uint64_t bits;
            memcpy(&bits, &v->d, 8);
            snprintf(text, sizeof text, "%c%08lx%08lx", v->type == VMAX_DATE ? 't' : 'r', (unsigned long)(bits >> 32),
                    (unsigned long)(bits & 0xffffffffu));
        }
        break;
    case VMAX_STRING:
    case VMAX_DATA:
        snprintf(text, sizeof text, "%c%llu:", v->type == VMAX_STRING ? 's' : 'd', (unsigned long long)v->n);
        vmax_sha256_add(h, text, strlen(text));
        vmax_sha256_add(h, v->s, v->n);
        return NULL;
    case VMAX_ARRAY:
        vmax_sha256_add(h, "[", 1);
        for (i = 0; i < v->n && !error; ++i) {
            error = vmax_dump(&v->items[i], h, depth + 1);
            vmax_sha256_add(h, ",", 1);
        }
        vmax_sha256_add(h, "]", 1);
        return error;
    case VMAX_DICT: {
        vmax_key_ref *refs = (vmax_key_ref *)malloc((v->n ? v->n : 1) * sizeof *refs);
        if (!refs) return "out of memory";
        for (i = 0; i < v->n; ++i) {
            refs[i].s = v->items[2 * i].s;
            refs[i].n = v->items[2 * i].n;
            refs[i].index = i;
        }
        qsort(refs, v->n, sizeof *refs, vmax_key_cmp);
        vmax_sha256_add(h, "{", 1);
        for (i = 0; i < v->n && !error; ++i) {
            error = vmax_dump(&v->items[2 * refs[i].index], h, depth + 1);
            vmax_sha256_add(h, "=", 1);
            if (!error) error = vmax_dump(&v->items[2 * refs[i].index + 1], h, depth + 1);
            vmax_sha256_add(h, ",", 1);
        }
        vmax_sha256_add(h, "}", 1);
        free(refs);
        return error;
    }
    default:
        return "unsupported property list value";
    }
    vmax_sha256_add(h, text, strlen(text));
    return NULL;
}

/* UTF-8 as Swift's String(data:encoding: .utf8) takes it: well-formed, no
 * surrogates, at most U+10FFFF; a leading byte order mark is dropped. */
static int vmax_utf8_valid(const uint8_t *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned c = s[i], need, min;
        uint32_t v;
        if (c < 0x80) { ++i; continue; }
        if (c >= 0xc2 && c < 0xe0) { need = 1; min = 0x80; v = c & 31; }
        else if (c >= 0xe0 && c < 0xf0) { need = 2; min = 0x800; v = c & 15; }
        else if (c >= 0xf0 && c < 0xf5) { need = 3; min = 0x10000; v = c & 7; }
        else return 0;
        if (n - i - 1 < need) return 0;
        for (++i; need--; ++i) {
            if ((s[i] & 0xc0) != 0x80) return 0;
            v = v << 6 | (s[i] & 63u);
        }
        if (v < min || v > 0x10ffff || (v >= 0xd800 && v < 0xe000)) return 0;
    }
    return 1;
}

typedef struct { const uint8_t *p; size_t n, at; } vmax_reader;

static const char *vmax_cbor_argument(vmax_reader *r, unsigned info, uint64_t *arg, int *indefinite) {
    unsigned width;
    *indefinite = 0;
    if (info < 24) {
        *arg = info;
        return NULL;
    }
    if (info == 31) {
        *indefinite = 1;
        return NULL;
    }
    if (info > 27) return "reserved CBOR additional information";
    width = 1u << (info - 24);
    if (r->n - r->at < width) return "truncated CBOR";
    *arg = vmax_be(r->p + r->at, width);
    r->at += width;
    return NULL;
}

static int vmax_cbor_break(const vmax_reader *r) { return r->at < r->n && r->p[r->at] == 0xff; }

static double vmax_bits_double(uint64_t bits) {
    double d;
    memcpy(&d, &bits, 8);
    return d;
}

static double vmax_half(unsigned h) {
    double sign = (h & 0x8000) ? -1 : 1, mant = h & 0x3ff;
    unsigned exp = (h >> 10) & 31;
    if (exp == 0) return sign * mant / 16777216.0;
    if (exp == 31) return mant == 0 ? sign * vmax_bits_double(UINT64_C(0x7ff0000000000000))
                                    : vmax_bits_double(UINT64_C(0x7ff8000000000000));
    return sign * (1024 + mant) * vmax_bits_double((uint64_t)(exp - 25 + 1023) << 52);
}

/* Identity bytes: equal for CBOR values Swift's CBOR == calls equal. *nan is set
 * when the value holds a NaN, which equals nothing. Text compares by bytes. */
static int vmax_identity(const vmax_value *v, vmax_buf *out, int *nan, int depth);

typedef struct { size_t at, key, end; const uint8_t *base; } vmax_pair_ref;

static int vmax_pair_cmp(const void *a, const void *b) {
    const vmax_pair_ref *x = (const vmax_pair_ref *)a, *y = (const vmax_pair_ref *)b;
    size_t n = x->key < y->key ? x->key : y->key;
    int c = memcmp(x->base + x->at, y->base + y->at, n);
    if (c) return c;
    return x->key < y->key ? -1 : x->key > y->key;
}

static int vmax_identity_head(vmax_buf *out, unsigned type, uint64_t arg) {
    uint8_t b[9];
    unsigned i;
    b[0] = (uint8_t)type;
    for (i = 0; i < 8; ++i) b[1 + i] = (uint8_t)(arg >> (56 - 8 * i));
    return vmax_put(out, b, 9);
}

static int vmax_identity(const vmax_value *v, vmax_buf *out, int *nan, int depth) {
    size_t i;
    if (depth > 2 * VMAX_MAX_DEPTH) return 0;
    switch (v->type) {
    case VMAX_UNSIGNED: return vmax_identity_head(out, 0, v->u);
    case VMAX_NEGATIVE: return vmax_identity_head(out, 1, v->u);
    case VMAX_DATA:
    case VMAX_STRING:
        return vmax_identity_head(out, v->type == VMAX_DATA ? 2 : 3, v->n) && vmax_put(out, v->s, v->n);
    case VMAX_ARRAY:
        if (!vmax_identity_head(out, 4, v->n)) return 0;
        for (i = 0; i < v->n; ++i)
            if (!vmax_identity(&v->items[i], out, nan, depth + 1)) return 0;
        return 1;
    case VMAX_DICT: {
        vmax_buf tmp = {0, 0, 0};
        vmax_pair_ref *refs;
        int ok = 1;
        if (!vmax_identity_head(out, 5, v->n)) return 0;
        if (!v->n) return 1;
        if (!(refs = (vmax_pair_ref *)malloc(v->n * sizeof *refs))) return 0;
        for (i = 0; i < v->n && ok; ++i) {
            refs[i].at = tmp.n;
            ok = vmax_identity(&v->items[2 * i], &tmp, nan, depth + 1);
            refs[i].key = tmp.n - refs[i].at;
            ok = ok && vmax_identity(&v->items[2 * i + 1], &tmp, nan, depth + 1);
            refs[i].end = tmp.n;
        }
        if (ok) {
            for (i = 0; i < v->n; ++i) refs[i].base = tmp.p;
            qsort(refs, v->n, sizeof *refs, vmax_pair_cmp);
            for (i = 0; i < v->n && ok; ++i) ok = vmax_put(out, tmp.p + refs[i].at, refs[i].end - refs[i].at);
        }
        free(refs);
        free(tmp.p);
        return ok;
    }
    case VMAX_TAG:
        return vmax_identity_head(out, 6, v->u) && vmax_identity(v->items, out, nan, depth + 1);
    case VMAX_SIMPLE: return vmax_identity_head(out, 7, v->u);
    case VMAX_BOOL: return vmax_identity_head(out, 8, v->u);
    case VMAX_NULL: return vmax_identity_head(out, 9, 0);
    case VMAX_UNDEFINED: return vmax_identity_head(out, 10, 0);
    case VMAX_REAL: {
        double d = v->d == 0 ? 0 : v->d;
        uint64_t bits;
        if (d != d) *nan = 1;
        memcpy(&bits, &d, 8);
        return vmax_identity_head(out, 11, bits);
    }
    default:
        return 0;
    }
}

/* -1 out of memory, 0 different, 1 equal */
static int vmax_same(const vmax_value *a, const vmax_value *b) {
    vmax_buf x = {0, 0, 0}, y = {0, 0, 0};
    int nan = 0, result;
    if (!vmax_identity(a, &x, &nan, 0) || !vmax_identity(b, &y, &nan, 0)) result = -1;
    else result = !nan && x.n == y.n && !memcmp(x.p, y.p, x.n);
    free(x.p);
    free(y.p);
    return result;
}

static const char *vmax_unique_keys(const vmax_value *keys, size_t count, size_t step) {
    vmax_buf tmp = {0, 0, 0};
    vmax_pair_ref *refs;
    uint8_t *nan;
    size_t i;
    const char *error = NULL;
    if (count < 2) return NULL;
    refs = (vmax_pair_ref *)malloc(count * sizeof *refs);
    nan = (uint8_t *)calloc(count, 1);
    if (!refs || !nan) {
        free(refs);
        free(nan);
        return "out of memory";
    }
    for (i = 0; i < count && !error; ++i) {
        int has_nan = 0;
        refs[i].at = tmp.n;
        if (!vmax_identity(&keys[i * step], &tmp, &has_nan, 0)) error = "out of memory";
        refs[i].key = tmp.n - refs[i].at;
        refs[i].end = i;
        nan[i] = (uint8_t)has_nan;
    }
    if (!error) {
        for (i = 0; i < count; ++i) refs[i].base = tmp.p;
        qsort(refs, count, sizeof *refs, vmax_pair_cmp);
        for (i = 1; i < count && !error; ++i)
            if (!nan[refs[i].end] && !nan[refs[i - 1].end] && !vmax_pair_cmp(&refs[i], &refs[i - 1]))
                error = "duplicate CBOR map key";
    }
    free(refs);
    free(nan);
    free(tmp.p);
    return error;
}

typedef struct { vmax_value *items; size_t n, cap; } vmax_list;

static int vmax_list_push(vmax_list *l, const vmax_value *v) {
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 8;
        vmax_value *items;
        if (cap > ((size_t)-1 / 2) / sizeof *items) return 0;
        items = (vmax_value *)realloc(l->items, cap * sizeof *items);
        if (!items) return 0;
        l->items = items;
        l->cap = cap;
    }
    l->items[l->n++] = *v;
    return 1;
}

static const char *vmax_list_finish(vmax_list *l, vmax_arena *a, vmax_value *out) {
    out->n = l->n;
    out->items = NULL;
    if (l->n) {
        out->items = (vmax_value *)vmax_alloc_array(a, l->n, sizeof(vmax_value));
        if (!out->items) {
            free(l->items);
            return "out of memory";
        }
        memcpy(out->items, l->items, l->n * sizeof(vmax_value));
    }
    free(l->items);
    return NULL;
}

static const char *vmax_cbor_item(vmax_reader *r, int depth, vmax_arena *a, vmax_value *out);

static const char *vmax_cbor_string(vmax_reader *r, unsigned major, unsigned info, int depth, vmax_arena *a,
                                    vmax_value *out) {
    uint64_t arg;
    int indefinite;
    const char *error = vmax_cbor_argument(r, info, &arg, &indefinite);
    if (error) return error;
    out->type = major == 2 ? VMAX_DATA : VMAX_STRING;
    if (!indefinite) {
        if (arg > r->n - r->at) return "CBOR length exceeds its data";
        out->s = r->p + r->at;
        out->n = (size_t)arg;
        r->at += out->n;
    } else {
        vmax_buf joined = {0, 0, 0};
        while (!vmax_cbor_break(r)) {
            vmax_value part;
            if ((error = vmax_cbor_item(r, depth + 1, a, &part))) break;
            if (part.type != out->type) { error = "bad indefinite CBOR string chunk"; break; }
            if (!vmax_put(&joined, part.s, part.n)) { error = "out of memory"; break; }
        }
        if (!error) {
            ++r->at;
            out->n = joined.n;
            out->s = NULL;
            if (joined.n) {
                uint8_t *copy = (uint8_t *)vmax_alloc(a, joined.n);
                if (!copy) error = "out of memory";
                else memcpy(copy, joined.p, joined.n);
                out->s = copy;
            }
        }
        free(joined.p);
        if (error) return error;
    }
    if (major == 3) {
        if (!vmax_utf8_valid(out->s, out->n)) return "invalid UTF-8 in CBOR text";
        if (out->n >= 3 && !memcmp(out->s, "\xef\xbb\xbf", 3)) {
            out->s += 3;
            out->n -= 3;
        }
    }
    return NULL;
}

static const char *vmax_cbor_item(vmax_reader *r, int depth, vmax_arena *a, vmax_value *out) {
    unsigned ib, major, info;
    uint64_t arg;
    int indefinite;
    const char *error;
    memset(out, 0, sizeof *out);
    if (depth > VMAX_MAX_DEPTH) return "CBOR nested too deeply";
    if (r->at >= r->n) return "truncated CBOR";
    ib = r->p[r->at++];
    major = ib >> 5;
    info = ib & 31;
    switch (major) {
    case 0:
    case 1:
        if ((error = vmax_cbor_argument(r, info, &arg, &indefinite))) return error;
        if (indefinite) return "indefinite CBOR integer";
        out->type = major ? VMAX_NEGATIVE : VMAX_UNSIGNED;
        out->u = arg;
        return NULL;
    case 2:
    case 3:
        return vmax_cbor_string(r, major, info, depth, a, out);
    case 4:
    case 5: {
        vmax_list list = {0, 0, 0};
        uint64_t i;
        if ((error = vmax_cbor_argument(r, info, &arg, &indefinite))) return error;
        if (!indefinite && arg > r->n - r->at) return "CBOR length exceeds its data";
        out->type = major == 4 ? VMAX_ARRAY : VMAX_DICT;
        for (i = 0; indefinite ? !vmax_cbor_break(r) : i < arg; ++i) {
            unsigned k;
            for (k = 0; k < (major == 5 ? 2u : 1u); ++k) {
                vmax_value item;
                if ((error = vmax_cbor_item(r, depth + 1, a, &item))) break;
                if (!vmax_list_push(&list, &item)) { error = "out of memory"; break; }
            }
            if (error) break;
        }
        if (error) {
            free(list.items);
            return error;
        }
        if (indefinite) ++r->at;
        if ((error = vmax_list_finish(&list, a, out))) return error;
        if (major == 5) {
            out->n /= 2;
            return vmax_unique_keys(out->items, out->n, 2);
        }
        return NULL;
    }
    case 6:
        if ((error = vmax_cbor_argument(r, info, &arg, &indefinite))) return error;
        if (indefinite) return "indefinite CBOR tag";
        out->type = VMAX_TAG;
        out->u = arg;
        if (!(out->items = (vmax_value *)vmax_alloc(a, sizeof(vmax_value)))) return "out of memory";
        return vmax_cbor_item(r, depth + 1, a, out->items);
    default:
        if (info < 20) {
            out->type = VMAX_SIMPLE;
            out->u = info;
        } else if (info == 20 || info == 21) {
            out->type = VMAX_BOOL;
            out->u = info == 21;
        } else if (info == 22) out->type = VMAX_NULL;
        else if (info == 23) out->type = VMAX_UNDEFINED;
        else if (info >= 24 && info <= 27) {
            unsigned width = 1u << (info - 24);
            uint64_t bits;
            if (r->n - r->at < width) return "truncated CBOR";
            bits = vmax_be(r->p + r->at, width);
            r->at += width;
            if (info == 24) {
                out->type = VMAX_SIMPLE;
                out->u = bits;
            } else {
                out->type = VMAX_REAL;
                out->width = 8;
                if (info == 25) out->d = vmax_half((unsigned)bits);
                else if (info == 26) {
                    uint32_t b32 = (uint32_t)bits;
                    float f;
                    memcpy(&f, &b32, 4);
                    out->d = f;
                } else memcpy(&out->d, &bits, 8);
            }
        } else if (info == 31) return "unexpected CBOR break";
        else return "reserved CBOR simple value";
        return NULL;
    }
}

static const char *vmax_cbor_decode(const uint8_t *p, size_t n, vmax_arena *a, vmax_value *out) {
    vmax_reader r;
    const char *error;
    r.p = p;
    r.n = n;
    r.at = 0;
    if ((error = vmax_cbor_item(&r, 0, a, out))) return error;
    return r.at == n ? NULL : "trailing bytes after CBOR";
}

/* SnapshotExtensions.skip: structure checks without building string values. */
static const char *vmax_cbor_skip(vmax_reader *r, int depth, vmax_arena *a) {
    unsigned tag, major;
    uint64_t arg, i;
    int indefinite;
    const char *error;
    if (depth > VMAX_MAX_DEPTH) return "CBOR nested too deeply";
    if (r->at >= r->n) return "truncated CBOR";
    tag = r->p[r->at++];
    major = tag >> 5;
    if (major == 4 || major == 5) {
        vmax_list keys = {0, 0, 0};
        if ((error = vmax_cbor_argument(r, tag & 31, &arg, &indefinite))) return error;
        if (!indefinite && arg > r->n - r->at) return "CBOR length exceeds its data";
        for (i = 0; !error && (indefinite ? !vmax_cbor_break(r) : i < arg); ++i) {
            if (major == 5) {
                vmax_value key;
                if ((error = vmax_cbor_item(r, depth + 1, a, &key))) break;
                if (!vmax_list_push(&keys, &key)) { error = "out of memory"; break; }
            }
            error = vmax_cbor_skip(r, depth + 1, a);
        }
        if (!error && indefinite) ++r->at;
        if (!error) error = vmax_unique_keys(keys.items, keys.n, 1);
        free(keys.items);
        return error;
    }
    if (major == 6) {
        if ((error = vmax_cbor_argument(r, tag & 31, &arg, &indefinite))) return error;
        if (indefinite) return "indefinite CBOR tag";
        return vmax_cbor_skip(r, depth + 1, a);
    }
    if (major == 2 && (tag & 31) != 31) {
        if ((error = vmax_cbor_argument(r, tag & 31, &arg, &indefinite))) return error;
        if (arg > r->n - r->at) return "CBOR length exceeds its data";
        r->at += (size_t)arg;
        return NULL;
    }
    {
        vmax_value ignored;
        --r->at;
        return vmax_cbor_item(r, depth, a, &ignored);
    }
}

/* CBOR.intValue */
static int vmax_cbor_int(const vmax_value *v, int64_t *out) {
    if (v->type == VMAX_UNSIGNED && v->u <= (uint64_t)INT64_MAX) *out = (int64_t)v->u;
    else if (v->type == VMAX_NEGATIVE && v->u <= (uint64_t)INT64_MAX) *out = -1 - (int64_t)v->u;
    else if (v->type == VMAX_REAL && v->d > -9.0e15 && v->d < 9.0e15 && v->d == (double)(int64_t)v->d)
        *out = (int64_t)v->d;
    else return 0;
    return 1;
}

/* The reference encoder: shortest heads, maps sorted by encoded key bytes, shortest exact float. */
static int vmax_cbor_head(vmax_buf *out, unsigned major, uint64_t arg) {
    uint8_t b[9];
    unsigned n, i;
    if (arg < 24) {
        b[0] = (uint8_t)(major << 5 | arg);
        return vmax_put(out, b, 1);
    }
    n = arg <= 0xff ? 1 : arg <= 0xffff ? 2 : arg <= 0xffffffffu ? 4 : 8;
    b[0] = (uint8_t)(major << 5 | (n == 1 ? 24 : n == 2 ? 25 : n == 4 ? 26 : 27));
    for (i = 0; i < n; ++i) b[1 + i] = (uint8_t)(arg >> (8 * (n - 1 - i)));
    return vmax_put(out, b, n + 1);
}

static int vmax_half_bits(double d, unsigned *half) {
    float f = (float)d;
    uint32_t bits, mant, full, shift;
    unsigned sign;
    int exp, e;
    if ((double)f != d) return 0;
    memcpy(&bits, &f, 4);
    sign = (bits >> 16) & 0x8000;
    exp = (int)((bits >> 23) & 0xff);
    mant = bits & 0x7fffff;
    if (exp == 0xff) {
        if (mant) return 0;
        *half = sign | 0x7c00;
        return 1;
    }
    if (exp == 0) {
        if (mant) return 0;
        *half = sign;
        return 1;
    }
    e = exp - 127;
    if (e > 15) return 0;
    if (e >= -14) {
        if (mant & 0x1fff) return 0;
        *half = sign | (unsigned)(e + 15) << 10 | (unsigned)(mant >> 13);
        return 1;
    }
    if (e < -24) return 0;
    full = mant | 0x800000;
    shift = (uint32_t)(-(e + 1));
    if (full & ((UINT32_C(1) << shift) - 1)) return 0;
    *half = sign | (unsigned)(full >> shift);
    return 1;
}

static int vmax_cbor_encode(const vmax_value *v, vmax_buf *out, int depth) {
    size_t i;
    if (depth > 2 * VMAX_MAX_DEPTH) return 0;
    switch (v->type) {
    case VMAX_UNSIGNED: return vmax_cbor_head(out, 0, v->u);
    case VMAX_NEGATIVE: return vmax_cbor_head(out, 1, v->u);
    case VMAX_DATA:
    case VMAX_STRING:
        return vmax_cbor_head(out, v->type == VMAX_DATA ? 2 : 3, v->n) && vmax_put(out, v->s, v->n);
    case VMAX_ARRAY:
        if (!vmax_cbor_head(out, 4, v->n)) return 0;
        for (i = 0; i < v->n; ++i)
            if (!vmax_cbor_encode(&v->items[i], out, depth + 1)) return 0;
        return 1;
    case VMAX_DICT: {
        vmax_buf tmp = {0, 0, 0};
        vmax_pair_ref *refs;
        int ok = 1;
        if (!vmax_cbor_head(out, 5, v->n)) return 0;
        if (!v->n) return 1;
        if (!(refs = (vmax_pair_ref *)malloc(v->n * sizeof *refs))) return 0;
        for (i = 0; i < v->n && ok; ++i) {
            refs[i].at = tmp.n;
            ok = vmax_cbor_encode(&v->items[2 * i], &tmp, depth + 1);
            refs[i].key = tmp.n - refs[i].at;
            ok = ok && vmax_cbor_encode(&v->items[2 * i + 1], &tmp, depth + 1);
            refs[i].end = tmp.n;
        }
        if (ok) {
            for (i = 0; i < v->n; ++i) refs[i].base = tmp.p;
            qsort(refs, v->n, sizeof *refs, vmax_pair_cmp);
            for (i = 0; i < v->n && ok; ++i) ok = vmax_put(out, tmp.p + refs[i].at, refs[i].end - refs[i].at);
        }
        free(refs);
        free(tmp.p);
        return ok;
    }
    case VMAX_TAG: return vmax_cbor_head(out, 6, v->u) && vmax_cbor_encode(v->items, out, depth + 1);
    case VMAX_SIMPLE:
        if (v->u < 24) return vmax_putc(out, (int)(0xe0 | v->u));
        return vmax_putc(out, 0xf8) && vmax_putc(out, (int)v->u);
    case VMAX_BOOL: return vmax_putc(out, v->u ? 0xf5 : 0xf4);
    case VMAX_NULL: return vmax_putc(out, 0xf6);
    case VMAX_UNDEFINED: return vmax_putc(out, 0xf7);
    case VMAX_REAL: {
        unsigned half;
        float f = (float)v->d;
        uint8_t b[9];
        if (v->d != v->d) return vmax_put(out, "\xf9\x7e\x00", 3);
        if (vmax_half_bits(v->d, &half)) {
            b[0] = 0xf9;
            b[1] = (uint8_t)(half >> 8);
            b[2] = (uint8_t)half;
            return vmax_put(out, b, 3);
        }
        if ((double)f == v->d) {
            uint32_t bits;
            memcpy(&bits, &f, 4);
            b[0] = 0xfa;
            for (i = 0; i < 4; ++i) b[1 + i] = (uint8_t)(bits >> (24 - 8 * i));
            return vmax_put(out, b, 5);
        } else {
            uint64_t bits;
            memcpy(&bits, &v->d, 8);
            b[0] = 0xfb;
            for (i = 0; i < 8; ++i) b[1 + i] = (uint8_t)(bits >> (56 - 8 * i));
            return vmax_put(out, b, 9);
        }
    }
    default:
        return 0;
    }
}

/* Object files */

#define VMAX_4CC(s) ((uint32_t)(uint8_t)(s)[0] | (uint32_t)(uint8_t)(s)[1] << 8 | \
                     (uint32_t)(uint8_t)(s)[2] << 16 | (uint32_t)(uint8_t)(s)[3] << 24)
#define VMAX_CHUNK_VOXELS 32768

/* inflated: bytes inflated from compressed records and original streams, as a scene counts them. room: the scene
 * budget left when the file began, UINT64_MAX outside a scene; a scene's own context has room 1 GiB. */
typedef struct { vmax_arena *a; size_t budget; uint64_t inflated, room; } vmax_ctx;
/* An SDAT run keeps its stored bytes until a snapshot first reaches it; p is NULL until then. */
typedef struct { uint32_t type; const uint8_t *p; size_t n; const uint8_t *stored; size_t stored_n; unsigned codec; } vmax_rec;

static const char *vmax_spend(vmax_ctx *c, size_t count, size_t size) {
    if (size && count > c->budget / size) return "decoded size exceeds the reader's budget";
    c->budget -= count * size;
    return NULL;
}

static const char *vmax_keep(vmax_ctx *c, vmax_buf *b, const uint8_t **out, size_t *n) {
    *n = b->n;
    *out = b->p ? b->p : (const uint8_t *)"";
    if (b->p && !vmax_adopt(c->a, b->p)) return "out of memory";
    return NULL;
}

static const char *vmax_lzfse(const uint8_t *src, size_t n, vmax_buf *out, size_t limit) {
    size_t end;
    return vmax_lzfse_to(src, n, out, limit, &end);
}

/* A stream with no declared size decodes up to its usual limit, or to the scene budget left if that is lower. Stopped
 * by the scene budget, it spends that budget, so the scene fails after this object. */
static const char *vmax_unsized_lzfse(vmax_ctx *c, const uint8_t *src, size_t n, size_t limit, vmax_buf *b, size_t *end) {
    uint64_t left = c->room > c->inflated ? c->room - c->inflated : 0;
    const char *error = vmax_lzfse_to(src, n, b, left < limit ? (size_t)left : limit, end);
    if (error == vmax_over_limit && left < limit) c->inflated = c->room + 1;
    return error;
}

/* An LZFSE stream up to its end marker. Bytes after it are ignored, as Apple's stream decoder ignores them, unless
 * the stream must fill its record (an implicit-length compact META). */
static const char *vmax_inflate_lzfse(vmax_ctx *c, const uint8_t *src, size_t n, size_t limit, int whole,
                                      const uint8_t **out, size_t *out_n) {
    vmax_buf b = {0, 0, 0};
    size_t end = 0;
    const char *error;
    if (limit > c->budget) limit = c->budget;
    if ((error = vmax_unsized_lzfse(c, src, n, limit, &b, &end)) ||
        (whole && end != n && (error = "metadata stream length"))) {
        free(b.p);
        return error;
    }
    c->budget -= b.n;
    return vmax_keep(c, &b, out, out_n);
}

/* Codec.decompress */
static const char *vmax_decompress(vmax_ctx *c, const uint8_t *src, size_t n, uint64_t raw, unsigned codec,
                                   const uint8_t **out, size_t *out_n) {
    const char *error;
    if (raw > VMAX_LIMIT) return "declared raw length exceeds 1 GiB";
    if (codec == VMAX_RAW) {
        if (n != raw) return "stored length differs from raw length";
        *out = src;
        *out_n = n;
        return NULL;
    }
    if (codec != VMAX_LZ4 && codec != VMAX_LZFSE) return "unsupported codec";
    *out = src;
    *out_n = 0;
    if (!raw) return NULL;
    if ((error = vmax_spend(c, (size_t)raw, 1))) return error;
    if (codec == VMAX_LZ4) {
        uint8_t *p = (uint8_t *)vmax_alloc(c->a, (size_t)raw);
        if (!p) return "out of memory";
        *out = p;
        *out_n = (size_t)raw;
        return vmax_lz4(src, n, p, (size_t)raw);
    } else {
        vmax_buf b = {0, 0, 0};
        if ((error = vmax_lzfse(src, n, &b, (size_t)raw)) || (b.n != raw && (error = "LZFSE stream shorter than declared"))) {
            free(b.p);
            return error;
        }
        return vmax_keep(c, &b, out, out_n);
    }
}

typedef struct { vmax_rec *r; size_t n, cap; } vmax_recs;

static const char *vmax_push_rec(vmax_recs *l, uint32_t type, const uint8_t *p, size_t n) {
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 8;
        vmax_rec *r = (vmax_rec *)realloc(l->r, cap * sizeof *r);
        if (!r) return "out of memory";
        l->r = r;
        l->cap = cap;
    }
    memset(&l->r[l->n], 0, sizeof *l->r);
    l->r[l->n].type = type;
    l->r[l->n].p = p;
    l->r[l->n].n = n;
    ++l->n;
    return NULL;
}

/* Checked as each record is framed, before anything inflates: at most one META, SIDX and mask record, SDAT runs of
 * 1 byte to 1 MiB, at most 1 GiB declared across the compressed records, and no more than the scene budget left. */
static const char *vmax_gate_check(vmax_ctx *c, unsigned *seen, uint32_t type, uint64_t raw, int inflated) {
    unsigned bit = type == VMAX_4CC("META") ? 1 : type == VMAX_4CC("SIDX") ? 2 : type == VMAX_4CC("SDAT") ? 0 : 4;
    if (!bit && (!raw || raw > (1u << 20))) return "invalid snapshot run length";
    if (*seen & bit) return "duplicate record";
    *seen |= bit;
    if (!inflated) return NULL;
    if (raw > VMAX_LIMIT - c->inflated) return "records inflate past 1 GiB";
    c->inflated += raw;
    return c->inflated > c->room ? "scene data inflates past 1 GiB" : NULL;
}

/* SDAT and mask records stay compressed until a snapshot needs them. */
static const char *vmax_add_record(vmax_ctx *c, vmax_recs *l, uint32_t type, const uint8_t *stored, size_t stored_n,
                                   uint64_t raw, unsigned codec) {
    const uint8_t *payload;
    size_t size;
    const char *error;
    if (type != VMAX_4CC("SDAT") && type != VMAX_4CC("MASK") && type != VMAX_4CC("SMSK")) {
        if ((error = vmax_decompress(c, stored, stored_n, raw, codec, &payload, &size))) return error;
        return vmax_push_rec(l, type, payload, size);
    }
    if ((error = vmax_push_rec(l, type, codec == VMAX_RAW && stored_n == raw ? stored : NULL, (size_t)raw))) return error;
    l->r[l->n - 1].stored = stored;
    l->r[l->n - 1].stored_n = stored_n;
    l->r[l->n - 1].codec = codec;
    return NULL;
}

static const char *vmax_compact(vmax_ctx *c, const uint8_t *d, size_t n, unsigned kind, vmax_recs *out) {
    static const char names[6][5] = {"NONE", "META", "SIDX", "SDAT", "SMSK", "MASK"};
    size_t at = 0;
    vmax_record r;
    unsigned seen = 0;
    if ((unsigned)(d[4] >> 6) != kind) return "object file of the other kind";
    do {
        const uint8_t *payload;
        size_t size;
        uint32_t type;
        const char *error;
        if (!vmax_next(d, n, &at, &r)) return "malformed compact record";
        if (r.type == VMAX_NONE) continue;
        type = VMAX_4CC(names[r.type]);
        if (r.decoded_size == VMAX_UNKNOWN_SIZE) {
            if (r.size < 8) return "short metadata stream";
            if ((error = vmax_inflate_lzfse(c, r.stored, r.size, (size_t)(VMAX_LIMIT - c->inflated), 1, &payload, &size)) ||
                (error = vmax_gate_check(c, &seen, type, size, 1)) || (error = vmax_push_rec(out, type, payload, size)))
                return error;
        } else if ((error = vmax_gate_check(c, &seen, type, r.decoded_size, r.codec != VMAX_RAW)) ||
                   (error = vmax_add_record(c, out, type, r.stored, r.size, r.decoded_size, r.codec)))
            return error;
    } while (r.more);
    return NULL;
}

static int vmax_known(uint32_t type, unsigned kind) {
    return (kind == VMAX_CONTENTS && type == VMAX_4CC("META")) || type == VMAX_4CC("SIDX") ||
           type == VMAX_4CC("SDAT") || type == VMAX_4CC("SMSK") || type == VMAX_4CC("MASK");
}

/* SPEC §10 fixed-header framing */
static const char *vmax_fixed(vmax_ctx *c, const uint8_t *d, size_t n, unsigned kind, vmax_recs *out) {
    size_t at = 32;
    uint32_t count, i;
    unsigned seen = 0;
    if (n < 32) return "truncated container header";
    if (vmax_le16(d + 4) > 2) return "newer container major version";
    if (!VMAX_CHECKSUM_OK(vmax_crc32c(d, 28, 0), vmax_le32(d + 28))) return "container header checksum mismatch";
    if (vmax_le32(d + 8) != VMAX_4CC(kind == VMAX_CONTENTS ? "OBJC" : "OSNP")) return "object file of the other kind";
    count = vmax_le32(d + 24);
    if (count > (n - 32) / 32) return "record count exceeds the data";
    for (i = 0; i < count; ++i) {
        uint32_t type, flags, crc;
        uint64_t stored, raw;
        const uint8_t *p;
        size_t pad;
        const char *error;
        if (n - at < 32) return "truncated record header";
        type = vmax_le32(d + at);
        flags = vmax_le32(d + at + 4);
        stored = vmax_le64(d + at + 8);
        raw = vmax_le64(d + at + 16);
        crc = vmax_le32(d + at + 24);
        if (stored > n - at - 32 || raw >= (UINT64_C(1) << 40)) return "truncated record payload";
        p = d + at + 32;
        at += 32 + (size_t)stored;
        pad = (8 - (size_t)(stored % 8)) % 8;
        at += pad < n - at ? pad : n - at;
        if ((flags & 1) && !vmax_known(type, kind)) return "unknown critical record";
        if (!VMAX_CHECKSUM_OK(vmax_crc32c(p, (size_t)stored, 0), crc)) return "record checksum mismatch";
        if (((flags >> 8) & 0xff) > 3) return "unknown codec id";
        if (!(flags & 2) && raw != stored) return "record raw length differs from stored length";
        if (!vmax_known(type, kind)) continue;
        if ((error = vmax_gate_check(c, &seen, type, raw, flags & 2)) ||
            (error = vmax_add_record(c, out, type, p, (size_t)stored, raw, flags & 2 ? (flags >> 8) & 0xff : VMAX_RAW)))
            return error;
    }
    return NULL;
}

/* Snapshot runs: SIDX, SDAT, MASK and SMSK (SPEC §5-8) */

static int vmax_zigzag(vmax_reader *r, int64_t *v) {
    uint64_t u = 0;
    unsigned shift;
    for (shift = 0; shift <= 63; shift += 7) {
        unsigned b;
        if (r->at >= r->n) return 0;
        b = r->p[r->at++];
        if (shift == 63 && b > 1) return 0;
        u |= (uint64_t)(b & 127) << shift;
        if (b < 128) {
            *v = (int64_t)(u >> 1) ^ -(int64_t)(u & 1);
            return 1;
        }
    }
    return 0;
}

static int vmax_stats_vector(vmax_reader *r, unsigned flags, unsigned ordinal, int64_t v[4]) {
    if (!vmax_zigzag(r, &v[3])) return 0;
    if (!(flags & (1u << (8 + ordinal)))) {
        v[0] = v[3] & 4681;
        v[1] = v[3] & 9362;
        v[2] = v[3] & 18724;
        return 1;
    }
    return vmax_zigzag(r, &v[0]) && vmax_zigzag(r, &v[1]) && vmax_zigzag(r, &v[2]);
}

static const char *vmax_read_stats(vmax_reader *r, vmax_stats *s) {
    unsigned flags, n, axis;
    if (r->n - r->at < 2) return "truncated snapshot statistics";
    flags = vmax_le16(r->p + r->at);
    r->at += 2;
    n = 4 + (flags & 1) + ((flags >> 1) & 1);
    if ((flags & 128) || (flags >> (8 + n)) || ((flags & 64) && !(flags & 4))) return "invalid snapshot statistics flags";
    memset(s, 0, sizeof *s);
    if (!vmax_zigzag(r, &s->count) || !vmax_zigzag(r, &s->selected_count) || !vmax_zigzag(r, &s->extent_order) ||
        !vmax_stats_vector(r, flags, 0, s->min) || !vmax_stats_vector(r, flags, 1, s->max) ||
        !vmax_stats_vector(r, flags, 2, s->selected_min) || !vmax_stats_vector(r, flags, 3, s->selected_max))
        return "invalid snapshot statistic";
    memcpy(s->extent_min, s->min, sizeof s->min);
    memcpy(s->extent_max, s->max, sizeof s->max);
    if ((flags & 1) && !vmax_stats_vector(r, flags, 4, s->extent_min)) return "invalid snapshot statistic";
    if ((flags & 2) && !vmax_stats_vector(r, flags, n - 1, s->extent_max)) return "invalid snapshot statistic";
    if (flags & 4) {
        s->has_region = 1;
        s->flat = (flags & 64) != 0;
        for (axis = 0; axis < 3; ++axis)
            if (!vmax_zigzag(r, &s->region_min[axis]) || !vmax_zigzag(r, &s->region_max[axis]))
                return "invalid snapshot statistic";
    }
    if ((flags & 8) && (s->has_position_sum = 1) &&
        (!vmax_zigzag(r, &s->position_sum[0]) || !vmax_zigzag(r, &s->position_sum[1]) || !vmax_zigzag(r, &s->position_sum[2])))
        return "invalid snapshot statistic";
    if ((flags & 16) && (s->has_extent_count = 1) && !vmax_zigzag(r, &s->extent_count)) return "invalid snapshot statistic";
    if ((flags & 32) && (s->has_selected_position_sum = 1) &&
        (!vmax_zigzag(r, &s->selected_position_sum[0]) || !vmax_zigzag(r, &s->selected_position_sum[1]) ||
         !vmax_zigzag(r, &s->selected_position_sum[2])))
        return "invalid snapshot statistic";
    return NULL;
}

static const char *vmax_read_extensions(vmax_ctx *c, const uint8_t *p, size_t n, vmax_snapshot *snaps, size_t count) {
    vmax_reader r;
    unsigned tag;
    uint64_t arg, i;
    int indefinite;
    const char *error;
    if (!n) return NULL;
    r.p = p;
    r.n = n;
    r.at = 1;
    tag = p[0];
    if (tag >> 5 != 5) return "malformed snapshot extensions";
    if ((error = vmax_cbor_argument(&r, tag & 31, &arg, &indefinite))) return error;
    if (!indefinite && arg > r.n - r.at) return "CBOR length exceeds its data";
    for (i = 0; indefinite ? !vmax_cbor_break(&r) : i < arg; ++i) {
        vmax_value key;
        int64_t k;
        size_t start;
        if ((error = vmax_cbor_item(&r, 1, c->a, &key))) return error;
        if (!vmax_cbor_int(&key, &k) || k < 0 || (uint64_t)k >= count || snaps[k].extras || r.at >= r.n ||
            r.p[r.at] >> 5 != 5)
            return "malformed snapshot extension index";
        start = r.at;
        if ((error = vmax_cbor_skip(&r, 1, c->a))) return error;
        snaps[k].extras = p + start;
        snaps[k].extras_size = r.at - start;
    }
    if (indefinite) ++r.at;
    return r.at == n ? NULL : "trailing snapshot extensions";
}

static const char *vmax_mask_mode(vmax_ctx *c, vmax_reader *r, unsigned mode, int prev, const uint8_t *prev_bytes,
                                  int *state, const uint8_t **bytes) {
    unsigned count, i;
    int last = -1;
    uint8_t *data;
    *bytes = NULL;
    if (mode == 0) {
        *state = VMAX_MASK_ABSENT;
        return NULL;
    }
    if (mode == 1) {
        *state = VMAX_MASK_EMPTY;
        return NULL;
    }
    if (mode == 2) {
        if (prev != VMAX_MASK_PRESENT) return "invalid repeated mask";
        *state = prev;
        *bytes = prev_bytes;
        return NULL;
    }
    *state = VMAX_MASK_PRESENT;
    if (r->at >= r->n) return "truncated layer mask";
    count = r->p[r->at++];
    if (count == 255) {
        if (r->n - r->at < 256) return "truncated layer mask";
        *bytes = r->p + r->at;
        r->at += 256;
        return NULL;
    }
    if (count >= 128) return "invalid layer mask length";
    if (!(data = (uint8_t *)vmax_alloc(c->a, 256))) return "out of memory";
    memset(data, 0, 256);
    for (i = 0; i < count; ++i) {
        unsigned index, value;
        if (r->n - r->at < 2) return "truncated layer mask";
        index = r->p[r->at++];
        value = r->p[r->at++];
        if ((int)index <= last || !value) return "invalid sparse layer mask";
        data[index] = (uint8_t)value;
        last = (int)index;
    }
    *bytes = data;
    return NULL;
}

static const char *vmax_read_masks(vmax_ctx *c, const vmax_rec *rec, int compact, vmax_snapshot *snaps, size_t count) {
    const char *error;
    size_t i;
    if (compact) {
        vmax_reader r;
        vmax_snapshot *prev = NULL;
        r.p = rec->p;
        r.n = rec->n;
        r.at = 0;
        for (i = 0; i < count; ++i) {
            unsigned flags;
            vmax_snapshot *s = &snaps[i];
            if (r.at >= r.n) return "truncated layer masks";
            flags = r.p[r.at++];
            if (flags >= 16) return "invalid layer mask flags";
            if ((error = vmax_mask_mode(c, &r, flags & 3, prev ? prev->mask[0] : VMAX_MASK_ABSENT,
                                        prev ? prev->mask_bytes[0] : NULL, &s->mask[0], &s->mask_bytes[0])) ||
                (error = vmax_mask_mode(c, &r, flags >> 2, prev ? prev->mask[1] : VMAX_MASK_ABSENT,
                                        prev ? prev->mask_bytes[1] : NULL, &s->mask[1], &s->mask_bytes[1])))
                return error;
            prev = s->mask[0] || s->mask[1] ? s : NULL;
        }
        return r.at == r.n ? NULL : "trailing layer mask bytes";
    } else {
        vmax_value table;
        if ((error = vmax_cbor_decode(rec->p, rec->n, c->a, &table))) return error;
        if (table.type != VMAX_DICT) return "malformed SMSK table";
        for (i = 0; i < table.n; ++i) {
            const vmax_value *key = &table.items[2 * i], *pair = &table.items[2 * i + 1];
            vmax_snapshot *s;
            unsigned k;
            if (key->type != VMAX_UNSIGNED || key->u >= count) return "malformed SMSK snapshot index";
            s = &snaps[key->u];
            if (pair->type != VMAX_ARRAY || pair->n != 2) return "malformed snapshot layer masks";
            for (k = 0; k < 2; ++k) {
                const vmax_value *m = &pair->items[k];
                if (m->type == VMAX_NULL) continue;
                if (m->type != VMAX_DATA || (m->n && m->n != 256)) return "malformed snapshot layer masks";
                s->mask[k] = m->n ? VMAX_MASK_PRESENT : VMAX_MASK_EMPTY;
                s->mask_bytes[k] = m->n ? m->s : NULL;
            }
            if (!s->mask[0] && !s->mask[1]) return "malformed snapshot layer masks";
        }
        return NULL;
    }
}

/* VoxelPlanes / VXVoxelBytes.c */
static size_t vmax_unpack_plane(const uint8_t *in, size_t length, size_t count, uint8_t *out) {
    unsigned entries, bits, mask;
    size_t encoded, i;
    if (!length) return 0;
    entries = in[0];
    if (!entries) {
        if (length - 1 < count) return 0;
        memcpy(out, in + 1, count);
        return 1 + count;
    }
    if (entries > 16 || length < 1 + entries) return 0;
    bits = entries == 1 ? 0 : entries == 2 ? 1 : entries <= 4 ? 2 : 4;
    encoded = (count * bits + 7) / 8;
    if (length - 1 - entries < encoded) return 0;
    if (!bits) {
        memset(out, in[1], count);
        return 1 + entries;
    }
    mask = (1u << bits) - 1;
    for (i = 0; i < count; ++i) {
        unsigned k = (in[1 + entries + i * bits / 8] >> (i * bits % 8)) & mask;
        if (k >= entries) return 0;
        out[i] = in[1 + k];
    }
    return 1 + entries + encoded;
}

static const char *vmax_unpack(const uint8_t *in, size_t length, size_t count, size_t occupied, uint8_t *pairs) {
    int sparse = occupied != count;
    size_t mask = sparse ? (count + 7) / 8 : 0, layers, colours, next = 0, byte, i;
    uint8_t *planes;
    const char *error = NULL;
    if (length < mask + 2 || length > mask + 2 * occupied + 2) return "invalid packed snapshot length";
    if (!(planes = (uint8_t *)malloc(2 * occupied + 2))) return "out of memory";
    layers = vmax_unpack_plane(in + mask, length - mask, occupied, planes);
    colours = layers ? vmax_unpack_plane(in + mask + layers, length - mask - layers, occupied, planes + occupied) : 0;
    if (!colours || layers + colours != length - mask) error = "invalid snapshot planes";
    else if (!sparse) {
        for (i = 0; i < count; ++i) {
            pairs[2 * i] = planes[i];
            pairs[2 * i + 1] = planes[count + i];
        }
    } else {
        memset(pairs, 0, 2 * count);
        for (byte = 0; byte < mask && !error; ++byte) {
            unsigned bit;
            for (bit = 0; bit < 8; ++bit) {
                size_t index = 8 * byte + bit;
                if (!(in[byte] >> bit & 1)) continue;
                if (next >= occupied || index >= count) {
                    error = "invalid snapshot occupancy bitmap";
                    break;
                }
                pairs[2 * index] = planes[next];
                pairs[2 * index + 1] = planes[occupied + next++];
            }
        }
        if (!error && next != occupied) error = "invalid snapshot occupancy bitmap";
    }
    free(planes);
    return error;
}

static const char *vmax_pair_runs(const uint8_t *in, size_t length, uint8_t *out, size_t count) {
    size_t cursor = 0, used = 0;
    while (cursor < length) {
        unsigned token = 0, shift = 0;
        size_t run, i;
        for (;;) {
            unsigned b;
            if (cursor == length || shift > 14) return "invalid voxel pair runs";
            b = in[cursor++];
            token |= (b & 127u) << shift;
            if (b < 128) break;
            shift += 7;
        }
        run = 1 + (token >> 1);
        if (run > count - used) return "invalid voxel pair runs";
        if (token & 1) {
            if (length - cursor < 2) return "invalid voxel pair runs";
            for (i = used; i < used + run; ++i) {
                out[2 * i] = in[cursor];
                out[2 * i + 1] = in[cursor + 1];
            }
            cursor += 2;
        } else memset(out + 2 * used, 0, 2 * run);
        used += run;
    }
    return used == count ? NULL : "invalid voxel pair runs";
}

typedef struct {
    size_t offset, length, start, block;
    uint32_t count, occupied, crc;
    unsigned mode;
    const uint8_t *bytes;
} vmax_blob;

static const char *vmax_expand(vmax_ctx *c, vmax_rec *run, vmax_blob *b) {
    const uint8_t *packed;
    uint8_t *out;
    size_t size;
    const char *error;
    if (!run->p && (error = vmax_decompress(c, run->stored, run->stored_n, run->n, run->codec, &run->p, &size))) return error;
    packed = run->p + b->start;
    if (b->mode == 4) out = (uint8_t *)packed;
    else {
        if ((error = vmax_spend(c, b->count, 2))) return error;
        if (!(out = (uint8_t *)vmax_alloc(c->a, 2 * (size_t)b->count))) return "out of memory";
        error = b->mode == 5 ? vmax_pair_runs(packed, b->length, out, b->count)
                             : vmax_unpack(packed, b->length, b->count, b->occupied, out);
        if (error) return error;
    }
    if (!VMAX_CHECKSUM_OK(vmax_crc32c(out, 2 * (size_t)b->count, 0), b->crc)) return "snapshot voxel checksum mismatch";
    b->bytes = out;
    return NULL;
}

static const char *vmax_runs(vmax_ctx *c, const vmax_recs *recs, vmax_object *o) {
    const vmax_rec *sidx = NULL, *mask = NULL;
    vmax_rec *runs = NULL;
    size_t *ends = NULL, n_sidx = 0, n_masks = 0, n_runs = 0, i, count, total = 0, next = 0, n_blobs = 0;
    vmax_blob *blobs = NULL;
    vmax_reader r;
    const char *error = NULL;
    for (i = 0; i < recs->n; ++i) {
        uint32_t t = recs->r[i].type;
        if (t == VMAX_4CC("SIDX")) sidx = &recs->r[i], ++n_sidx;
        else if (t == VMAX_4CC("SDAT")) ++n_runs;
        else if (t == VMAX_4CC("MASK") || t == VMAX_4CC("SMSK")) mask = &recs->r[i], ++n_masks;
    }
    if (!n_sidx && !n_runs && !n_masks) return NULL;
    if (n_sidx != 1 || sidx->n < 4) return "malformed snapshot index";
    count = vmax_le32(sidx->p);
    if (count > (sidx->n - 4) / 35) return "malformed snapshot descriptor count";
    if ((error = vmax_spend(c, count, sizeof(vmax_snapshot)))) return error;
    if (count && !(o->snapshots = (vmax_snapshot *)vmax_alloc_array(c->a, count, sizeof(vmax_snapshot))))
        return "out of memory";
    o->snapshot_count = count;
    r.p = sidx->p;
    r.n = sidx->n;
    r.at = 4 + 26 * count;
    for (i = 0; i < count; ++i)
        if ((error = vmax_read_stats(&r, &o->snapshots[i].stats))) return error;
    if ((error = vmax_read_extensions(c, r.p + r.at, r.n - r.at, o->snapshots, count))) return error;
    if (n_masks > 1) return "duplicate layer mask record";
    if (mask) {
        vmax_rec m = *mask;
        size_t size;
        if (m.n > 1024 * (count + 1)) return "layer mask record larger than its snapshots need";
        if (!m.p && (error = vmax_decompress(c, m.stored, m.stored_n, m.n, m.codec, &m.p, &size))) return error;
        if ((error = vmax_read_masks(c, &m, m.type == VMAX_4CC("MASK"), o->snapshots, count))) return error;
    }
    runs = (vmax_rec *)malloc((n_runs ? n_runs : 1) * sizeof *runs);
    ends = (size_t *)malloc((n_runs ? n_runs : 1) * sizeof *ends);
    blobs = (vmax_blob *)malloc((count ? count : 1) * sizeof *blobs);
    if (!runs || !ends || !blobs) error = "out of memory";
    for (i = 0, n_runs = 0; i < recs->n && !error; ++i) {
        if (recs->r[i].type != VMAX_4CC("SDAT")) continue;
        runs[n_runs] = recs->r[i];
        total += recs->r[i].n;
        ends[n_runs++] = total;
    }
    for (i = 0; i < count && !error; ++i) {
        const uint8_t *d = sidx->p + 4 + 26 * i;
        vmax_snapshot *s = &o->snapshots[i];
        unsigned chunk = vmax_le16(d + 4), mode = d[7], first = vmax_le16(d + 8), n = vmax_le16(d + 10),
                 occupied = vmax_le16(d + 12);
        size_t offset = vmax_le32(d + 14), length = vmax_le32(d + 18);
        uint32_t crc = vmax_le32(d + 22);
        vmax_blob *b = NULL;
        s->session = (int32_t)vmax_le32(d);
        s->chunk = chunk;
        s->type = d[6];
        s->first = first;
        if (chunk >= 4096 || mode > 5 || occupied > n || first + n > VMAX_CHUNK_VOXELS) {
            error = "malformed snapshot descriptor";
            break;
        }
        if (mode == 0 || mode == 3) {
            if (n || (mode == 0 && first) || offset || length || crc) error = "malformed snapshot descriptor";
            s->voxels = mode ? VMAX_VOXELS_EMPTY : VMAX_VOXELS_ABSENT;
            continue;
        }
        if (!n) {
            error = "malformed snapshot descriptor";
            break;
        }
        if ((mode != 2) != (occupied == n) || !length || (mode == 4 && length != 2 * (size_t)n)) {
            error = "malformed snapshot occupancy count";
            break;
        }
        {
            size_t lo = 0, hi = n_blobs;
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (blobs[mid].offset < offset) lo = mid + 1;
                else hi = mid;
            }
            if (lo < n_blobs && blobs[lo].offset == offset) b = &blobs[lo];
        }
        if (b) {
            if (b->count != n || b->occupied != occupied || b->length != length || b->crc != crc || b->mode != mode) {
                error = "inconsistent snapshot reference";
                break;
            }
        } else {
            size_t lo = 0, hi = n_runs;
            if (offset != next) {
                error = "overlapping or missing snapshot payload";
                break;
            }
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (ends[mid] <= offset) lo = mid + 1;
                else hi = mid;
            }
            if (lo == n_runs || length > ends[lo] - offset) {
                error = "snapshot entry outside its SDAT record";
                break;
            }
            b = &blobs[n_blobs++];
            b->offset = offset;
            b->length = length;
            b->block = lo;
            b->start = offset - (ends[lo] - runs[lo].n);
            b->count = n;
            b->occupied = occupied;
            b->crc = crc;
            b->mode = mode;
            b->bytes = NULL;
            next += length;
        }
        s->voxels = VMAX_VOXELS_SPAN;
        s->count = n;
        s->bytes = (const uint8_t *)b;
    }
    if (!error && next != total) error = "unreferenced snapshot payload";
    for (i = 0; i < n_blobs && !error; ++i) error = vmax_expand(c, &runs[blobs[i].block], &blobs[i]);
    for (i = 0; i < count && !error; ++i)
        if (o->snapshots[i].voxels == VMAX_VOXELS_SPAN)
            o->snapshots[i].bytes = ((const vmax_blob *)o->snapshots[i].bytes)->bytes;
    free(runs);
    free(ends);
    free(blobs);
    return error;
}

/* Original encoding (SPEC §9) */

static int vmax_all(const vmax_value *array, int type) {
    size_t i;
    if (!vmax_is(array, VMAX_ARRAY)) return 0;
    for (i = 0; i < array->n; ++i)
        if (array->items[i].type != type && !(type == VMAX_INT && vmax_is_number(&array->items[i]))) return 0;
    return 1;
}

/* (v as? NSNumber)?.intValue */
static int vmax_number_int(const vmax_value *v, int64_t *out) { return vmax_is_number(v) && vmax_int_value(v, out); }

static int64_t vmax_number_or(const vmax_value *v, int64_t fallback) {
    int64_t out;
    return vmax_number_int(v, &out) ? out : fallback;
}

static int vmax_w(const vmax_value *st, const char *key, int64_t *out) {
    const vmax_value *a = vmax_dict_get(st, key);
    if (!vmax_all(a, VMAX_INT) || a->n != 4) return 0;
    return vmax_int_value(&a->items[3], out);
}

static const char *vmax_stats_int(const vmax_value *v, int64_t *out) {
    return vmax_is_number(v) && vmax_exact_int(v, out) ? NULL : "invalid snapshot statistic integer";
}

static const char *vmax_stats_ints(const vmax_value *v, size_t n, int64_t *out) {
    size_t i;
    const char *error;
    if (!vmax_all(v, VMAX_INT) || v->n != n) return "invalid snapshot statistic vector";
    for (i = 0; i < n; ++i)
        if ((error = vmax_stats_int(&v->items[i], &out[i]))) return error;
    return NULL;
}

/* SnapshotStats(plist:) */
static const char *vmax_plist_stats(const vmax_value *st, vmax_stats *s) {
    const vmax_value *extent = vmax_dict_get(st, "extent"), *v;
    const char *error;
    memset(s, 0, sizeof *s);
    if ((error = vmax_stats_int(vmax_dict_get(st, "count"), &s->count)) ||
        (error = vmax_stats_int(vmax_dict_get(st, "scount"), &s->selected_count)) ||
        (error = vmax_stats_ints(vmax_dict_get(st, "min"), 4, s->min)) ||
        (error = vmax_stats_ints(vmax_dict_get(st, "max"), 4, s->max)) ||
        (error = vmax_stats_ints(vmax_dict_get(st, "smin"), 4, s->selected_min)) ||
        (error = vmax_stats_ints(vmax_dict_get(st, "smax"), 4, s->selected_max)))
        return error;
    memcpy(s->extent_min, s->min, sizeof s->min);
    memcpy(s->extent_max, s->max, sizeof s->max);
    if ((v = vmax_dict_get(st, "emin")) && (error = vmax_stats_ints(v, 4, s->extent_min))) return error;
    if ((v = vmax_dict_get(st, "emax")) && (error = vmax_stats_ints(v, 4, s->extent_max))) return error;
    if (!vmax_is(extent, VMAX_DICT)) return "invalid snapshot extent";
    if ((error = vmax_stats_int(vmax_dict_get(extent, "o"), &s->extent_order))) return error;
    if ((v = vmax_dict_get(extent, "r"))) {
        const vmax_value *f = vmax_dict_get(v, "f");
        if (!vmax_is(v, VMAX_DICT) || (f && !vmax_bool_value(f, &s->flat))) return "invalid snapshot region";
        if ((error = vmax_stats_ints(vmax_dict_get(v, "min"), 3, s->region_min)) ||
            (error = vmax_stats_ints(vmax_dict_get(v, "max"), 3, s->region_max)))
            return error;
        s->has_region = 1;
    }
    if ((v = vmax_dict_get(st, "psum"))) {
        if ((error = vmax_stats_ints(v, 3, s->position_sum))) return error;
        s->has_position_sum = 1;
    }
    if ((v = vmax_dict_get(st, "ecnt"))) {
        if ((error = vmax_stats_int(v, &s->extent_count))) return error;
        s->has_extent_count = 1;
    }
    if ((v = vmax_dict_get(st, "spsum"))) {
        if ((error = vmax_stats_ints(v, 3, s->selected_position_sum))) return error;
        s->has_selected_position_sum = 1;
    }
    return NULL;
}

static vmax_value *vmax_node(vmax_arena *a, int type) {
    vmax_value *v = (vmax_value *)vmax_alloc(a, sizeof *v);
    if (v) {
        memset(v, 0, sizeof *v);
        v->type = type;
    }
    return v;
}

static void vmax_set_int(vmax_value *v, int64_t i) {
    memset(v, 0, sizeof *v);
    v->type = i < 0 ? VMAX_NEGATIVE : VMAX_UNSIGNED;
    v->u = i < 0 ? (uint64_t)(-1 - i) : (uint64_t)i;
}

static void vmax_set_text(vmax_value *v, const char *s) {
    memset(v, 0, sizeof *v);
    v->type = VMAX_STRING;
    v->s = (const uint8_t *)s;
    v->n = strlen(s);
}

static vmax_value *vmax_int_array(vmax_arena *a, const int64_t *values, size_t n) {
    vmax_value *v = vmax_node(a, VMAX_ARRAY);
    size_t i;
    if (!v || !(v->items = (vmax_value *)vmax_alloc_array(a, n, sizeof(vmax_value)))) return NULL;
    v->n = n;
    for (i = 0; i < n; ++i) vmax_set_int(&v->items[i], values[i]);
    return v;
}

typedef struct { vmax_value *map; size_t cap; vmax_arena *a; } vmax_map_builder;

static int vmax_map_begin(vmax_map_builder *m, vmax_arena *a, size_t cap) {
    m->a = a;
    m->cap = cap;
    if (!(m->map = vmax_node(a, VMAX_DICT))) return 0;
    return (m->map->items = (vmax_value *)vmax_alloc_array(a, 2 * cap, sizeof(vmax_value))) != NULL;
}

static vmax_value *vmax_map_add(vmax_map_builder *m, const char *key) {
    vmax_value *slot = &m->map->items[2 * m->map->n];
    vmax_set_text(slot, key);
    ++m->map->n;
    return slot + 1;
}

static int vmax_map_put(vmax_map_builder *m, const char *key, const vmax_value *v) {
    if (!v) return 0;
    *vmax_map_add(m, key) = *v;
    return 1;
}

static vmax_value *vmax_data_node(vmax_arena *a, const uint8_t *p, size_t n) {
    vmax_value *v = vmax_node(a, VMAX_DATA);
    if (v) {
        v->s = p;
        v->n = n;
    }
    return v;
}

static int vmax_vec_ne(const int64_t *a, const int64_t *b) { return memcmp(a, b, 4 * sizeof *a) != 0; }

/* SnapshotStats.plist and SnapshotFileFields.generated as CBOR */
static vmax_value *vmax_generated(vmax_arena *a, const vmax_snapshot *s) {
    vmax_map_builder st, extent, region, id, storage, root;
    const vmax_stats *t = &s->stats;
    if (!vmax_map_begin(&extent, a, 2) || !vmax_map_begin(&st, a, 12) || !vmax_map_begin(&id, a, 3) ||
        !vmax_map_begin(&storage, a, 5) || !vmax_map_begin(&root, a, 1))
        return NULL;
    vmax_set_int(vmax_map_add(&extent, "o"), t->extent_order);
    if (t->has_region) {
        if (!vmax_map_begin(&region, a, 3) || !vmax_map_put(&region, "min", vmax_int_array(a, t->region_min, 3)) ||
            !vmax_map_put(&region, "max", vmax_int_array(a, t->region_max, 3)))
            return NULL;
        if (t->flat) {
            vmax_value *f = vmax_map_add(&region, "f");
            f->type = VMAX_BOOL;
            f->u = 1;
        }
        *vmax_map_add(&extent, "r") = *region.map;
    }
    vmax_set_int(vmax_map_add(&st, "count"), t->count);
    vmax_set_int(vmax_map_add(&st, "scount"), t->selected_count);
    if (!vmax_map_put(&st, "min", vmax_int_array(a, t->min, 4)) || !vmax_map_put(&st, "max", vmax_int_array(a, t->max, 4)) ||
        !vmax_map_put(&st, "smin", vmax_int_array(a, t->selected_min, 4)) ||
        !vmax_map_put(&st, "smax", vmax_int_array(a, t->selected_max, 4)))
        return NULL;
    *vmax_map_add(&st, "extent") = *extent.map;
    if (vmax_vec_ne(t->extent_min, t->min) && !vmax_map_put(&st, "emin", vmax_int_array(a, t->extent_min, 4))) return NULL;
    if (vmax_vec_ne(t->extent_max, t->max) && !vmax_map_put(&st, "emax", vmax_int_array(a, t->extent_max, 4))) return NULL;
    if (t->has_position_sum && !vmax_map_put(&st, "psum", vmax_int_array(a, t->position_sum, 3))) return NULL;
    if (t->has_extent_count) vmax_set_int(vmax_map_add(&st, "ecnt"), t->extent_count);
    if (t->has_selected_position_sum && !vmax_map_put(&st, "spsum", vmax_int_array(a, t->selected_position_sum, 3)))
        return NULL;
    vmax_set_int(vmax_map_add(&id, "s"), s->session);
    vmax_set_int(vmax_map_add(&id, "c"), s->chunk);
    vmax_set_int(vmax_map_add(&id, "t"), s->type);
    *vmax_map_add(&storage, "id") = *id.map;
    *vmax_map_add(&storage, "st") = *st.map;
    if (s->voxels == VMAX_VOXELS_SPAN && !vmax_map_put(&storage, "ds", vmax_data_node(a, s->bytes, 2 * (size_t)s->count)))
        return NULL;
    if (s->mask[0] && !vmax_map_put(&storage, "lc", vmax_data_node(a, s->mask_bytes[0], s->mask[0] == VMAX_MASK_PRESENT ? 256 : 0)))
        return NULL;
    if (s->mask[1] && !vmax_map_put(&storage, "dlc", vmax_data_node(a, s->mask_bytes[1], s->mask[1] == VMAX_MASK_PRESENT ? 256 : 0)))
        return NULL;
    *vmax_map_add(&root, "s") = *storage.map;
    return root.map;
}

/* CBOR.from(plist:) */
static const char *vmax_plist_cbor(vmax_arena *a, const vmax_value *p, vmax_value *out, int depth) {
    size_t i;
    const char *error;
    memset(out, 0, sizeof *out);
    if (depth > VMAX_MAX_DEPTH) return "property list nested too deeply";
    switch (p->type) {
    case VMAX_BOOL:
    case VMAX_NULL:
    case VMAX_STRING:
    case VMAX_DATA:
        *out = *p;
        return NULL;
    case VMAX_REAL:
        out->type = VMAX_REAL;
        out->width = 8;
        out->d = p->d;
        return NULL;
    case VMAX_INT:
        vmax_set_int(out, (int64_t)p->u);
        return NULL;
    case VMAX_DATE:
        out->type = VMAX_TAG;
        out->u = 1;
        if (!(out->items = vmax_node(a, VMAX_REAL))) return "out of memory";
        out->items->width = 8;
        out->items->d = p->d + 978307200.0;
        return NULL;
    case VMAX_ARRAY:
    case VMAX_DICT:
        *out = *p;
        if (!p->n) return NULL;
        if (!(out->items = (vmax_value *)vmax_alloc_array(a, p->type == VMAX_DICT ? 2 * p->n : p->n, sizeof(vmax_value))))
            return "out of memory";
        for (i = 0; i < (p->type == VMAX_DICT ? 2 * p->n : p->n); ++i)
            if ((error = vmax_plist_cbor(a, &p->items[i], &out->items[i], depth + 1))) return error;
        return NULL;
    default:
        return "unsupported value in a snapshot entry";
    }
}

static const vmax_value *vmax_map_find(const vmax_value *map, const vmax_value *key, int *oom) {
    size_t i;
    for (i = 0; i < map->n; ++i) {
        int same = vmax_same(&map->items[2 * i], key);
        if (same < 0) *oom = 1;
        if (same > 0) return &map->items[2 * i + 1];
    }
    return NULL;
}

/* SnapshotFileFields.changes: NULL result with *changed 0 means equal. */
static const char *vmax_changes(vmax_arena *a, const vmax_value *base, const vmax_value *value, vmax_value *out,
                                int *changed) {
    size_t i, n = 0;
    int same = vmax_same(base, value), oom = 0;
    if (same < 0) return "out of memory";
    *changed = !same;
    if (same) return NULL;
    if (base->type != VMAX_DICT || value->type != VMAX_DICT) {
        *out = *value;
        return NULL;
    }
    *out = *value;
    out->items = (vmax_value *)vmax_alloc_array(a, 2 * (value->n + base->n) + 2, sizeof(vmax_value));
    if (!out->items) return "out of memory";
    for (i = 0; i < value->n; ++i) {
        const vmax_value *key = &value->items[2 * i], *before = vmax_map_find(base, key, &oom);
        int sub = 1;
        const char *error;
        if (oom) return "out of memory";
        out->items[2 * n] = *key;
        if (!before) out->items[2 * n + 1] = value->items[2 * i + 1];
        else if ((error = vmax_changes(a, before, &value->items[2 * i + 1], &out->items[2 * n + 1], &sub))) return error;
        if (sub) ++n;
    }
    for (i = 0; i < base->n; ++i) {
        if (vmax_map_find(value, &base->items[2 * i], &oom)) continue;
        if (oom) return "out of memory";
        out->items[2 * n] = base->items[2 * i];
        memset(&out->items[2 * n + 1], 0, sizeof(vmax_value));
        out->items[2 * n + 1].type = VMAX_NULL;
        ++n;
    }
    out->n = n;
    return NULL;
}

/* SnapshotFileFields.read */
static const char *vmax_v1_entry(vmax_ctx *c, const vmax_value *entry, vmax_snapshot *out) {
    const vmax_value *s = vmax_dict_get(entry, "s"), *id, *st, *ds;
    int64_t count, selected, mn, mx, emn, emx, smn = 0, smx = -1, expected;
    int valid = 0;
    unsigned k;
    const char *error;
    vmax_value *base, stored, diff;
    vmax_buf extras = {0, 0, 0};
    memset(out, 0, sizeof *out);
    if (!vmax_is(s, VMAX_DICT)) return "malformed history snapshot";
    id = vmax_dict_get(s, "id");
    st = vmax_dict_get(s, "st");
    if (!vmax_is(id, VMAX_DICT) || !vmax_is(st, VMAX_DICT)) return "malformed snapshot entry";
    out->chunk = vmax_number_or(vmax_dict_get(id, "c"), -1);
    if (out->chunk < 0 || out->chunk >= 4096) return "snapshot chunk out of range";
    out->session = vmax_number_or(vmax_dict_get(id, "s"), 0);
    out->type = vmax_number_or(vmax_dict_get(id, "t"), 0);
    count = vmax_number_or(vmax_dict_get(st, "count"), 0);
    selected = vmax_number_or(vmax_dict_get(st, "scount"), 0);
    if (count >= 0 && selected >= 0) {
        if (!count) valid = 1;
        else if (vmax_w(st, "min", &mn) && vmax_w(st, "max", &mx) && mn >= 0 && mx >= mn && mx < VMAX_CHUNK_VOXELS) {
            if (!vmax_w(st, "emin", &emn)) emn = mn;
            if (!vmax_w(st, "emax", &emx)) emx = mx;
            if (!(emx >= emn && (emn < 0 || emx >= VMAX_CHUNK_VOXELS)) &&
                (selected <= 0 || (vmax_w(st, "smin", &smn) && vmax_w(st, "smax", &smx) && smn >= 0 && smx >= smn &&
                                   smx < VMAX_CHUNK_VOXELS))) {
                int selection = out->type == 5;
                size_t bytes;
                if (selected <= 0) {
                    smn = 0;
                    smx = -1;
                }
                expected = selection ? (selected > 0 ? smx - smn + 1 : 0) : mx - mn + 1;
                ds = vmax_dict_get(s, "ds");
                bytes = vmax_is(ds, VMAX_DATA) ? ds->n : 0;
                if (bytes % 2 == 0 && (int64_t)(bytes / 2) == expected) {
                    valid = 1;
                    if (expected > 0) {
                        out->voxels = VMAX_VOXELS_SPAN;
                        out->first = (uint32_t)(selection ? smn : mn);
                        out->count = (uint32_t)expected;
                        out->bytes = ds->s;
                    }
                }
            }
        }
    }
    for (k = 0; k < 2; ++k) {
        const vmax_value *m = vmax_dict_get(s, k ? "dlc" : "lc");
        if (!m) continue;
        if (m->type != VMAX_DATA) return "snapshot mask is not data";
        if (m->n && m->n != 256) return "invalid snapshot layer mask length";
        out->mask[k] = m->n ? VMAX_MASK_PRESENT : VMAX_MASK_EMPTY;
        out->mask_bytes[k] = m->n ? m->s : NULL;
    }
    if ((error = vmax_plist_stats(st, &out->stats))) return error;
    if (!valid) return "invalid file snapshot";
    if (!(base = vmax_generated(c->a, out))) return "out of memory";
    if ((error = vmax_plist_cbor(c->a, entry, &stored, 0)) || (error = vmax_changes(c->a, base, &stored, &diff, &valid)))
        return error;
    if (!valid) return NULL;
    if (!vmax_cbor_encode(&diff, &extras, 0)) {
        free(extras.p);
        return "out of memory";
    }
    return vmax_keep(c, &extras, &out->extras, &out->extras_size);
}

static const char *vmax_v1_plist(vmax_ctx *c, const uint8_t *d, size_t n, vmax_value **root) {
    const uint8_t *p = d;
    size_t size = n;
    const char *error;
    if (n < 8 || memcmp(d, "bplist00", 8)) {
        if (vmax_inflate_lzfse(c, d, n, VMAX_BUDGET, 0, &p, &size) || size < 8 || memcmp(p, "bplist00", 8))
            return "expected a binary property list";
        c->inflated += size;
    }
    if ((error = vmax_bplist_parse(p, size, c->a, root))) return error;
    return NULL;
}

static int vmax_has_uid(const vmax_value *v) {
    size_t i;
    if (v->type == VMAX_UID || v->type == VMAX_NULL) return 1;
    if (v->type == VMAX_ARRAY)
        for (i = 0; i < v->n; ++i)
            if (vmax_has_uid(&v->items[i])) return 1;
    if (v->type == VMAX_DICT)
        for (i = 0; i < v->n; ++i)
            if (vmax_has_uid(&v->items[2 * i + 1])) return 1;
    return 0;
}

/* PropertyListEncoder writes equal numbers once. Walking dictionaries in sorted key order, keys before values, every
 * zero real takes the sign of the first zero of its width (dates apart). NaN never merges. */
static const char *vmax_reencode(vmax_arena *a, const vmax_value *in, vmax_value *out, int zero[3]) {
    size_t i, n = in->type == VMAX_DICT ? 2 * in->n : in->n;
    vmax_key_ref *refs;
    *out = *in;
    if ((in->type == VMAX_REAL || in->type == VMAX_DATE) && in->d == 0) {
        int k = in->type == VMAX_DATE ? 2 : in->width == 4;
        uint64_t bits;
        memcpy(&bits, &in->d, 8);
        if (zero[k] < 0) zero[k] = (int)(bits >> 63);
        else out->d = zero[k] ? -0.0 : 0.0;
    }
    if ((in->type != VMAX_ARRAY && in->type != VMAX_DICT) || !n) return NULL;
    if (!(out->items = (vmax_value *)vmax_alloc_array(a, n, sizeof(vmax_value)))) return "out of memory";
    if (in->type == VMAX_ARRAY) {
        for (i = 0; i < n; ++i)
            if (vmax_reencode(a, &in->items[i], &out->items[i], zero)) return "out of memory";
        return NULL;
    }
    memcpy(out->items, in->items, n * sizeof(vmax_value));
    if (!(refs = (vmax_key_ref *)malloc(in->n * sizeof *refs))) return "out of memory";
    for (i = 0; i < in->n; ++i) {
        refs[i].s = in->items[2 * i].s;
        refs[i].n = in->items[2 * i].n;
        refs[i].index = i;
    }
    qsort(refs, in->n, sizeof *refs, vmax_key_cmp);
    for (i = 0; i < in->n; ++i)
        if (vmax_reencode(a, &in->items[2 * refs[i].index + 1], &out->items[2 * refs[i].index + 1], zero)) break;
    free(refs);
    return i < in->n ? "out of memory" : NULL;
}

static int64_t vmax_version(const vmax_value *root) { return vmax_number_or(vmax_dict_get(root, "v"), 0); }

static const char *vmax_v1(vmax_ctx *c, const uint8_t *d, size_t n, unsigned kind, vmax_object *o) {
    vmax_value *root;
    const vmax_value *list;
    const char *error;
    size_t i;
    if ((error = vmax_v1_plist(c, d, n, &root))) return error;
    if (kind == VMAX_CONTENTS) {
        if (root->type != VMAX_DICT) return "malformed object contents";
        o->metadata = root;
        if (vmax_version(root) < 4) {
            if (!vmax_is(vmax_dict_get(root, "chunks"), VMAX_DATA) || !vmax_all(vmax_dict_get(root, "voxels"), VMAX_DATA))
                return "malformed legacy voxel arrays";
            return NULL;
        }
        list = vmax_dict_get(root, "snapshots");
        if (!vmax_all(list, VMAX_DICT)) return "malformed object snapshots";
        if (list->n) {
            vmax_value bare = *root, *copy = vmax_node(c->a, VMAX_DICT);
            int zero[3] = {-1, -1, -1};
            if (vmax_has_uid(root)) return "unsupported property list value";
            if (!copy || !(bare.items = (vmax_value *)vmax_alloc_array(c->a, 2 * root->n, sizeof(vmax_value))))
                return "out of memory";
            memcpy(bare.items, root->items, 2 * root->n * sizeof(vmax_value));
            for (i = 0; i < root->n; ++i)
                if (vmax_is_key(&bare.items[2 * i], "snapshots")) {
                    memset(&bare.items[2 * i + 1], 0, sizeof(vmax_value));
                    bare.items[2 * i + 1].type = VMAX_ARRAY;
                }
            if ((error = vmax_reencode(c->a, &bare, copy, zero))) return error;
            o->metadata = copy;
        }
    } else {
        list = root;
        if (!vmax_all(list, VMAX_DICT)) return "malformed snapshot list";
    }
    if (!list->n) return NULL;
    if (!(o->snapshots = (vmax_snapshot *)vmax_alloc_array(c->a, list->n, sizeof(vmax_snapshot)))) return "out of memory";
    o->snapshot_count = list->n;
    for (i = 0; i < list->n; ++i)
        if ((error = vmax_v1_entry(c, &list->items[i], &o->snapshots[i]))) return error;
    return NULL;
}

/* Object API */

static const char *vmax_object_load(const uint8_t *data, size_t size, unsigned kind, vmax_object *out, uint64_t room,
                                    uint64_t *inflated) {
    vmax_ctx c;
    vmax_recs recs = {0, 0, 0};
    uint8_t *copy;
    const char *error = NULL;
    memset(out, 0, sizeof *out);
    *inflated = 0;
    if (kind != VMAX_CONTENTS && kind != VMAX_HISTORY) return "unknown object kind";
    out->kind = kind;
    if (!(c.a = vmax_arena_new())) return "out of memory";
    c.budget = VMAX_BUDGET;
    c.inflated = 0;
    c.room = room;
    out->owner = c.a;
    if (!(copy = (uint8_t *)vmax_alloc(c.a, size))) error = "out of memory";
    else if (size) memcpy(copy, data, size);
    if (error) {
    } else if (size >= 4 && !memcmp(copy, "VXC\032", 4)) {
        if (size >= 5 && (copy[4] >> 6) >= 2) error = vmax_compact(&c, copy, size, kind, &recs);
        else error = vmax_fixed(&c, copy, size, kind, &recs);
        if (!error && kind == VMAX_CONTENTS) {
            const vmax_rec *meta = NULL;
            size_t i, metas = 0;
            for (i = 0; i < recs.n; ++i)
                if (recs.r[i].type == VMAX_4CC("META")) meta = &recs.r[i], ++metas;
            if (metas != 1 || meta->n < 8 || memcmp(meta->p, "bplist00", 8)) error = "malformed object metadata";
            else if (!(error = vmax_bplist_parse(meta->p, meta->n, c.a, (vmax_value **)&out->metadata)) &&
                     out->metadata->type != VMAX_DICT)
                error = "object metadata is not a dictionary";
        }
        if (!error) error = vmax_runs(&c, &recs, out);
    } else error = vmax_v1(&c, copy, size, kind, out);
    free(recs.r);
    if (!error && kind == VMAX_CONTENTS) out->legacy = vmax_version(out->metadata) < 4;
    if (error) vmax_object_free(out);
    *inflated = c.inflated;
    return error;
}

const char *vmax_object_read(const uint8_t *data, size_t size, unsigned kind, vmax_object *out) {
    uint64_t inflated;
    return vmax_object_load(data, size, kind, out, UINT64_MAX, &inflated);
}

void vmax_object_free(vmax_object *object) {
    if (!object) return;
    vmax_owner_free(object->owner);
    memset(object, 0, sizeof *object);
}

/* Geometry */

typedef struct { int64_t x, y, z; uint8_t layer, colour; } vmax_cell;

static int vmax_cell_cmp(const void *a, const void *b) {
    const vmax_cell *p = (const vmax_cell *)a, *q = (const vmax_cell *)b;
    if (p->x != q->x) return p->x < q->x ? -1 : 1;
    if (p->y != q->y) return p->y < q->y ? -1 : 1;
    if (p->z != q->z) return p->z < q->z ? -1 : 1;
    if (p->layer != q->layer) return p->layer < q->layer ? -1 : 1;
    return (p->colour > q->colour) - (p->colour < q->colour);
}

static int64_t vmax_unmorton(uint64_t index, unsigned bits, unsigned axis) {
    int64_t p = 0;
    unsigned bit;
    for (bit = 0; bit < bits; ++bit) p |= (int64_t)((index >> (3 * bit + axis)) & 1) << bit;
    return p;
}

typedef struct { int64_t key; size_t index; } vmax_chunk_ref;

static int vmax_chunk_cmp(const void *a, const void *b) {
    const vmax_chunk_ref *p = (const vmax_chunk_ref *)a, *q = (const vmax_chunk_ref *)b;
    if (p->key != q->key) return p->key < q->key ? -1 : 1;
    return (p->index > q->index) - (p->index < q->index);
}

typedef struct { vmax_cell *cells; size_t n, cap; } vmax_cells;

static int vmax_add_cell(vmax_cells *l, int64_t x, int64_t y, int64_t z, uint8_t layer, uint8_t colour) {
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 4096;
        vmax_cell *cells;
        if (cap > VMAX_BUDGET / sizeof *cells) return 0;
        cells = (vmax_cell *)realloc(l->cells, cap * sizeof *cells);
        if (!cells) return 0;
        l->cells = cells;
        l->cap = cap;
    }
    l->cells[l->n].x = x;
    l->cells[l->n].y = y;
    l->cells[l->n].z = z;
    l->cells[l->n].layer = layer;
    l->cells[l->n].colour = colour;
    ++l->n;
    return 1;
}

static const char *vmax_legacy_voxels(const vmax_value *root, int (*each)(void *, const vmax_voxel *), void *context) {
    const vmax_value *chunks = vmax_dict_get(root, "chunks"), *arrays = vmax_dict_get(root, "voxels");
    int64_t version = vmax_version(root);
    vmax_cells cells = {0, 0, 0};
    const char *error = NULL;
    size_t i, local;
    if (!vmax_is(chunks, VMAX_DATA) || !vmax_all(arrays, VMAX_DATA) || chunks->n / 16 != arrays->n || chunks->n % 16)
        return "malformed legacy voxel arrays";
    for (i = 0; i < arrays->n && !error; ++i) {
        const uint8_t *h = chunks->s + 16 * i;
        const vmax_value *data = &arrays->items[i];
        size_t stride = version >= 1 && (int32_t)vmax_le32(h + 12) == 1 ? 2 : 1;
        if (data->n % stride || data->n / stride > VMAX_CHUNK_VOXELS) error = "malformed legacy chunk size";
        for (local = 0; !error && local < data->n / stride; ++local) {
            uint8_t colour = data->s[local * stride + stride - 1];
            if (colour && !vmax_add_cell(&cells, (int64_t)(int32_t)vmax_le32(h) + vmax_unmorton(local, 5, 0),
                                         (int64_t)(int32_t)vmax_le32(h + 4) + vmax_unmorton(local, 5, 1),
                                         (int64_t)(int32_t)vmax_le32(h + 8) + vmax_unmorton(local, 5, 2),
                                         stride == 2 ? data->s[local * 2] : 0, colour))
                error = "too many voxels for the reader's budget";
        }
    }
    if (!error && cells.n) qsort(cells.cells, cells.n, sizeof *cells.cells, vmax_cell_cmp);
    for (i = 0; i < cells.n && !error; ++i) {
        vmax_voxel v;
        v.x = cells.cells[i].x;
        v.y = cells.cells[i].y;
        v.z = cells.cells[i].z;
        v.layer = cells.cells[i].layer;
        v.colour = cells.cells[i].colour;
        if (each(context, &v)) error = "voxel visit stopped";
    }
    free(cells.cells);
    return error;
}

/* The last snapshot of each chunk in x, y, z order: the chunks that share an x
 * origin one x plane at a time, and within a plane the chunks that share a y
 * origin row by row, so no voxel is sorted or stored. */
static const char *vmax_snapshot_voxels(const vmax_object *o, int (*each)(void *, const vmax_voxel *), void *context) {
    vmax_chunk_ref *refs;
    size_t i, n = 0, group, end, row, rend, g, spread[32];
    const char *error = NULL;
    if (!o->snapshot_count) return NULL;
    if (!(refs = (vmax_chunk_ref *)malloc(o->snapshot_count * sizeof *refs))) return "out of memory";
    for (i = 0; i < o->snapshot_count; ++i) {
        refs[i].key = o->snapshots[i].chunk;
        refs[i].index = i;
    }
    qsort(refs, o->snapshot_count, sizeof *refs, vmax_chunk_cmp);
    for (i = 0; i < o->snapshot_count; ++i) {
        const vmax_snapshot *s = &o->snapshots[refs[i].index];
        uint64_t chunk = (uint64_t)s->chunk;
        if ((i + 1 < o->snapshot_count && refs[i + 1].key == refs[i].key) || s->voxels != VMAX_VOXELS_SPAN) continue;
        refs[n].key = vmax_unmorton(chunk, 4, 0) << 8 | vmax_unmorton(chunk, 4, 1) << 4 | vmax_unmorton(chunk, 4, 2);
        refs[n++].index = refs[i].index;
    }
    qsort(refs, n, sizeof *refs, vmax_chunk_cmp);
    for (i = 0; i < 32; ++i) {
        unsigned bit;
        spread[i] = 0;
        for (bit = 0; bit < 5; ++bit) spread[i] |= (size_t)((i >> bit) & 1) << (3 * bit);
    }
    for (group = 0; group < n && !error; group = end) {
        unsigned x;
        for (end = group; end < n && refs[end].key >> 8 == refs[group].key >> 8; ++end) {
        }
        for (x = 0; x < 32 && !error; ++x)
            for (row = group; row < end && !error; row = rend) {
                unsigned y;
                for (rend = row; rend < end && refs[rend].key >> 4 == refs[row].key >> 4; ++rend) {
                }
                for (y = 0; y < 32 && !error; ++y)
                    for (g = row; g < rend && !error; ++g) {
                        const vmax_snapshot *s = &o->snapshots[refs[g].index];
                        unsigned z;
                        for (z = 0; z < 32; ++z) {
                            size_t local = spread[x] | spread[y] << 1 | spread[z] << 2, j;
                            vmax_voxel v;
                            if (local < s->first || local - s->first >= s->count) continue;
                            j = local - s->first;
                            if (!s->bytes[2 * j + 1]) continue;
                            v.x = 32 * (refs[g].key >> 8) + x;
                            v.y = 32 * (refs[g].key >> 4 & 15) + y;
                            v.z = 32 * (refs[g].key & 15) + z;
                            v.layer = s->bytes[2 * j];
                            v.colour = s->bytes[2 * j + 1];
                            if (each(context, &v)) {
                                error = "voxel visit stopped";
                                break;
                            }
                        }
                    }
            }
    }
    free(refs);
    return error;
}

const char *vmax_object_voxels(const vmax_object *o, int (*each)(void *context, const vmax_voxel *voxel), void *context) {
    if (o->kind != VMAX_CONTENTS) return "history files have no geometry";
    return o->legacy ? vmax_legacy_voxels(o->metadata, each, context) : vmax_snapshot_voxels(o, each, context);
}

/* Object summary (interop/vectors/README.md) */

typedef struct { vmax_sha256 sha; size_t count; } vmax_geometry_hash;

static char *vmax_put_decimal(char *p, int64_t value, char end) {
    char digits[20];
    uint64_t u = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;
    size_t n = 0;
    if (value < 0) *p++ = '-';
    do digits[n++] = (char)('0' + u % 10);
    while (u /= 10);
    while (n) *p++ = digits[--n];
    *p++ = end;
    return p;
}

static int vmax_hash_voxel(void *context, const vmax_voxel *v) {
    vmax_geometry_hash *g = (vmax_geometry_hash *)context;
    char line[96], *p = line;
    p = vmax_put_decimal(p, v->x, ' ');
    p = vmax_put_decimal(p, v->y, ' ');
    p = vmax_put_decimal(p, v->z, ' ');
    p = vmax_put_decimal(p, v->layer, ' ');
    p = vmax_put_decimal(p, v->colour, '\n');
    vmax_sha256_add(&g->sha, line, (size_t)(p - line));
    ++g->count;
    return 0;
}

static int vmax_put_vector(vmax_buf *b, const int64_t *v, size_t n) {
    size_t i;
    for (i = 0; i < n; ++i)
        if (!vmax_printf(b, i ? ",%lld" : "%lld", (long long)v[i])) return 0;
    return 1;
}

static int vmax_put_v4(vmax_buf *b, const char *label, const int64_t *v) {
    int64_t xyzw[4];
    memcpy(xyzw, v, sizeof xyzw);
    return vmax_printf(b, " %s ", label) && vmax_put_vector(b, xyzw, 4);
}

static int vmax_put_mask(vmax_buf *b, const char *label, int state, const uint8_t *bytes) {
    char hex[65];
    if (state == VMAX_MASK_ABSENT) return vmax_printf(b, " %s absent", label);
    if (state == VMAX_MASK_EMPTY) return vmax_printf(b, " %s empty", label);
    vmax_sha256_of(bytes, 256, hex);
    return vmax_printf(b, " %s %s", label, hex);
}

static int vmax_span_cmp(const void *a, const void *b) {
    const vmax_snapshot *x = *(const vmax_snapshot *const *)a, *y = *(const vmax_snapshot *const *)b;
    uintptr_t p = (uintptr_t)x->bytes, q = (uintptr_t)y->bytes;
    if (p != q) return p < q ? -1 : 1;
    return x->count < y->count ? -1 : x->count > y->count;
}

/* The hash of each snapshot's voxel bytes, 65 characters apiece, computed once for snapshots sharing a payload. */
static char *vmax_span_hashes(const vmax_object *o) {
    size_t i, n = o->snapshot_count ? o->snapshot_count : 1;
    const vmax_snapshot **order = (const vmax_snapshot **)malloc(n * sizeof *order);
    char *hex = (char *)malloc(n * 65);
    if (!order || !hex) {
        free(order);
        free(hex);
        return NULL;
    }
    for (i = 0; i < o->snapshot_count; ++i) order[i] = &o->snapshots[i];
    qsort(order, o->snapshot_count, sizeof *order, vmax_span_cmp);
    for (i = 0; i < o->snapshot_count; ++i) {
        char *out = hex + 65 * (size_t)(order[i] - o->snapshots);
        if (order[i]->voxels != VMAX_VOXELS_SPAN) continue;
        if (i && order[i - 1]->voxels == VMAX_VOXELS_SPAN && !vmax_span_cmp(&order[i], &order[i - 1]))
            memcpy(out, hex + 65 * (size_t)(order[i - 1] - o->snapshots), 65);
        else vmax_sha256_of(order[i]->bytes, 2 * (size_t)order[i]->count, out);
    }
    free(order);
    return hex;
}

static int vmax_put_snapshot(vmax_buf *b, size_t i, const vmax_snapshot *s, const char *hex) {
    const vmax_stats *t = &s->stats;
    size_t k;
    if (!vmax_printf(b, "snapshot %lu session %lld chunk %lld type %lld\n", (unsigned long)i, (long long)s->session,
                     (long long)s->chunk, (long long)s->type))
        return 0;
    if (s->voxels == VMAX_VOXELS_SPAN) {
        if (!vmax_printf(b, "voxels first %lu count %lu %s\n", (unsigned long)s->first, (unsigned long)s->count, hex)) return 0;
    } else if (s->voxels == VMAX_VOXELS_EMPTY) {
        if (!vmax_printf(b, "voxels empty first %lu\n", (unsigned long)s->first)) return 0;
    } else if (!vmax_printf(b, "voxels absent\n")) return 0;
    if (!vmax_printf(b, "stats count %lld scount %lld order %lld", (long long)t->count, (long long)t->selected_count,
                     (long long)t->extent_order) ||
        !vmax_put_v4(b, "min", t->min) || !vmax_put_v4(b, "max", t->max) || !vmax_put_v4(b, "smin", t->selected_min) ||
        !vmax_put_v4(b, "smax", t->selected_max) || !vmax_put_v4(b, "emin", t->extent_min) ||
        !vmax_put_v4(b, "emax", t->extent_max) || !vmax_printf(b, " region "))
        return 0;
    if (!t->has_region) {
        if (!vmax_printf(b, "none")) return 0;
    } else if (!vmax_put_vector(b, t->region_min, 3) || !vmax_putc(b, ' ') || !vmax_put_vector(b, t->region_max, 3) ||
               !vmax_printf(b, " %d", t->flat ? 1 : 0))
        return 0;
    if (!vmax_printf(b, " psum ") || !(t->has_position_sum ? vmax_put_vector(b, t->position_sum, 3) : vmax_printf(b, "none")))
        return 0;
    if (!(t->has_extent_count ? vmax_printf(b, " ecnt %lld", (long long)t->extent_count) : vmax_printf(b, " ecnt none")))
        return 0;
    if (!vmax_printf(b, " spsum ") ||
        !(t->has_selected_position_sum ? vmax_put_vector(b, t->selected_position_sum, 3) : vmax_printf(b, "none")) ||
        !vmax_putc(b, '\n'))
        return 0;
    if (!s->mask[0] && !s->mask[1]) {
        if (!vmax_printf(b, "masks absent\n")) return 0;
    } else if (!vmax_printf(b, "masks") || !vmax_put_mask(b, "occupied", s->mask[0], s->mask_bytes[0]) ||
               !vmax_put_mask(b, "deselected", s->mask[1], s->mask_bytes[1]) || !vmax_putc(b, '\n'))
        return 0;
    if (!s->extras) return vmax_printf(b, "extras none\n");
    if (!vmax_printf(b, "extras ")) return 0;
    for (k = 0; k < s->extras_size; ++k)
        if (!vmax_printf(b, "%02x", s->extras[k])) return 0;
    return vmax_putc(b, '\n');
}

const char *vmax_object_summary(const vmax_object *o, char **text, size_t *size) {
    vmax_buf b = {0, 0, 0};
    const char *error = NULL;
    char hex[65], *spans = NULL;
    size_t i;
    *text = NULL;
    if (!vmax_printf(&b, "kind %s\n", o->kind == VMAX_CONTENTS ? "contents" : "history")) error = "out of memory";
    if (!error && o->kind == VMAX_CONTENTS) {
        vmax_sha256 sha;
        vmax_sha256_init(&sha);
        if (!(error = vmax_dump(o->metadata, &sha, 0))) {
            vmax_sha256_hex(&sha, hex);
            if (!vmax_printf(&b, "metadata %s\n", hex)) error = "out of memory";
        }
    }
    if (!error && (!vmax_printf(&b, "snapshots %lu\n", (unsigned long)o->snapshot_count) || !(spans = vmax_span_hashes(o))))
        error = "out of memory";
    for (i = 0; i < o->snapshot_count && !error; ++i)
        if (!vmax_put_snapshot(&b, i, &o->snapshots[i], spans + 65 * i)) error = "out of memory";
    free(spans);
    if (!error && o->kind == VMAX_CONTENTS) {
        vmax_geometry_hash g;
        vmax_sha256_init(&g.sha);
        g.count = 0;
        if (!(error = vmax_object_voxels(o, vmax_hash_voxel, &g))) {
            vmax_sha256_hex(&g.sha, hex);
            if (!vmax_printf(&b, "geometry %lu %s\n", (unsigned long)g.count, hex)) error = "out of memory";
        }
    }
    if (error || !vmax_putc(&b, 0)) {
        free(b.p);
        return error ? error : "out of memory";
    }
    *text = (char *)b.p;
    if (size) *size = b.n - 1;
    return NULL;
}

/* Inflate (RFC 1951) */

typedef struct {
    const uint8_t *in;
    size_t n, at;
    uint32_t bits;
    unsigned count;
    vmax_buf *out;
    size_t limit;
} vmax_inflater;

typedef struct { short count[16], symbol[288]; } vmax_huffman;

static int vmax_need(vmax_inflater *s, unsigned need, unsigned *v) {
    uint32_t value = s->bits;
    while (s->count < need) {
        if (s->at >= s->n) return 0;
        value |= (uint32_t)s->in[s->at++] << s->count;
        s->count += 8;
    }
    s->bits = need < 32 ? value >> need : 0;
    s->count -= need;
    *v = value & ((UINT32_C(1) << need) - 1);
    return 1;
}

/* 0 for a complete code, above 0 when incomplete, below 0 when oversubscribed. */
static int vmax_huffman_build(vmax_huffman *h, const short *length, int n) {
    short offs[16];
    int i, left = 1;
    memset(h->count, 0, sizeof h->count);
    for (i = 0; i < n; ++i) h->count[length[i]]++;
    for (i = 1; i < 16; ++i) {
        left <<= 1;
        left -= h->count[i];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (i = 1; i < 15; ++i) offs[i + 1] = (short)(offs[i] + h->count[i]);
    for (i = 0; i < n; ++i)
        if (length[i]) h->symbol[offs[length[i]]++] = (short)i;
    return left;
}

/* zlib accepts an incomplete literal or distance code only when it is a single one-bit code, or no code at all. */
static int vmax_huffman_usable(const vmax_huffman *h, int built, int n) {
    return built == 0 || (built > 0 && n == h->count[0] + h->count[1]);
}

static const char vmax_inflate_stop[] = "inflate stopped";

static int vmax_huffman_decode(vmax_inflater *s, const vmax_huffman *h) {
    int code = 0, first = 0, index = 0, len;
    for (len = 1; len < 16; ++len) {
        unsigned bit;
        if (!vmax_need(s, 1, &bit)) return -2;
        code |= (int)bit;
        if (code - h->count[len] < first) return h->symbol[index + (code - first)];
        index += h->count[len];
        first += h->count[len];
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static const char *vmax_inflate_codes(vmax_inflater *s, const vmax_huffman *lencode, const vmax_huffman *distcode) {
    static const short lbase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dbase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int symbol = vmax_huffman_decode(s, lencode), full = 0;
        unsigned extra, k;
        size_t len, dist;
        if (symbol == -2) return vmax_inflate_stop;
        if (symbol < 0) return "invalid deflate code";
        if (symbol < 256) {
            if (s->out->n >= s->limit) return vmax_inflate_stop;
            if (!vmax_putc(s->out, symbol)) return "out of memory";
            continue;
        }
        if (symbol == 256) return NULL;
        symbol -= 257;
        if (symbol >= 29) return "invalid deflate length";
        if (!vmax_need(s, (unsigned)lext[symbol], &extra)) return vmax_inflate_stop;
        len = (size_t)lbase[symbol] + extra;
        symbol = vmax_huffman_decode(s, distcode);
        if (symbol == -2) return vmax_inflate_stop;
        if (symbol < 0 || symbol >= 30) return "invalid deflate distance";
        if (!vmax_need(s, (unsigned)dext[symbol], &extra)) return vmax_inflate_stop;
        dist = (size_t)dbase[symbol] + extra;
        if (dist > s->out->n) return "deflate distance beyond the output";
        if (len >= s->limit - s->out->n) {
            len = s->limit - s->out->n;
            full = 1;
        }
        if (!vmax_reserve(s->out, len)) return "out of memory";
        for (k = 0; k < len; ++k, ++s->out->n) s->out->p[s->out->n] = s->out->p[s->out->n - dist];
        if (full) return vmax_inflate_stop;
    }
}

static const char *vmax_inflate_dynamic(vmax_inflater *s) {
    static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    short lengths[320];
    unsigned nlen, ndist, ncode, i, v;
    vmax_huffman lencode, distcode;
    int built;
    if (!vmax_need(s, 5, &nlen) || !vmax_need(s, 5, &ndist) || !vmax_need(s, 4, &ncode)) return vmax_inflate_stop;
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > 286 || ndist > 30) return "invalid deflate header";
    memset(lengths, 0, sizeof lengths);
    for (i = 0; i < ncode; ++i) {
        if (!vmax_need(s, 3, &v)) return vmax_inflate_stop;
        lengths[order[i]] = (short)v;
    }
    if (vmax_huffman_build(&lencode, lengths, 19)) return "invalid deflate code lengths";
    for (i = 0; i < nlen + ndist;) {
        int symbol = vmax_huffman_decode(s, &lencode);
        unsigned repeat;
        short value = 0;
        if (symbol == -2) return vmax_inflate_stop;
        if (symbol < 0) return "invalid deflate code lengths";
        if (symbol < 16) {
            lengths[i++] = (short)symbol;
            continue;
        }
        if (symbol == 16) {
            if (!i) return "invalid deflate code lengths";
            value = lengths[i - 1];
            if (!vmax_need(s, 2, &repeat)) return vmax_inflate_stop;
            repeat += 3;
        } else if (symbol == 17) {
            if (!vmax_need(s, 3, &repeat)) return vmax_inflate_stop;
            repeat += 3;
        } else {
            if (!vmax_need(s, 7, &repeat)) return vmax_inflate_stop;
            repeat += 11;
        }
        if (i + repeat > nlen + ndist) return "invalid deflate code lengths";
        while (repeat--) lengths[i++] = value;
    }
    if (!lengths[256]) return "deflate block without end code";
    built = vmax_huffman_build(&lencode, lengths, (int)nlen);
    if (!vmax_huffman_usable(&lencode, built, (int)nlen)) return "invalid deflate code lengths";
    built = vmax_huffman_build(&distcode, lengths + nlen, (int)ndist);
    if (!vmax_huffman_usable(&distcode, built, (int)ndist)) return "invalid deflate code lengths";
    return vmax_inflate_codes(s, &lencode, &distcode);
}

/* Raw deflate data into out, as zlib's inflate does with an output limit: decoding stops without error when the input
 * runs out, or when out holds limit bytes and the next symbol would add more. *ended is set when the final block
 * ended; *used receives the bytes read. */
static const char *vmax_inflate(const uint8_t *in, size_t n, vmax_buf *out, size_t limit, size_t *used, int *ended) {
    vmax_inflater s;
    unsigned last = 0, type;
    const char *error = NULL;
    memset(&s, 0, sizeof s);
    s.in = in;
    s.n = n;
    s.out = out;
    s.limit = limit;
    *ended = 0;
    do {
        if (!vmax_need(&s, 1, &last) || !vmax_need(&s, 2, &type)) error = vmax_inflate_stop;
        else if (type == 0) {
            size_t len, room;
            s.bits = 0;
            s.count = 0;
            if (s.n - s.at < 4) error = vmax_inflate_stop;
            else {
                len = vmax_le16(s.in + s.at);
                if (len != (~vmax_le16(s.in + s.at + 2) & 0xffffu)) return "invalid stored deflate block";
                s.at += 4;
                room = len;
                if (room > s.n - s.at) room = s.n - s.at;
                if (room > limit - out->n) room = limit - out->n;
                if (!vmax_put(out, s.in + s.at, room)) return "out of memory";
                s.at += room;
                if (room < len) error = vmax_inflate_stop;
            }
        } else if (type == 1) {
            vmax_huffman lencode, distcode;
            short lengths[288];
            int i;
            for (i = 0; i < 144; ++i) lengths[i] = 8;
            for (; i < 256; ++i) lengths[i] = 9;
            for (; i < 280; ++i) lengths[i] = 7;
            for (; i < 288; ++i) lengths[i] = 8;
            vmax_huffman_build(&lencode, lengths, 288);
            for (i = 0; i < 30; ++i) lengths[i] = 5;
            vmax_huffman_build(&distcode, lengths, 30);
            error = vmax_inflate_codes(&s, &lencode, &distcode);
        } else if (type == 2) error = vmax_inflate_dynamic(&s);
        else return "invalid deflate block type";
    } while (!error && !last);
    if (used) *used = s.at;
    if (error == vmax_inflate_stop) return NULL;
    if (!error) *ended = 1;
    return error;
}

/* PNG palette strips (docs/palette.md) */

/* As Python's zlib.decompressobj().decompress(data, max_length) reads it: no error for a stream cut short, and the
 * Adler-32 is only checked when the stream ends within the limit and its four bytes are present. */
static const char *vmax_zlib(const uint8_t *p, size_t n, vmax_buf *out, size_t limit) {
    size_t used, i;
    unsigned a = 1, b = 0;
    int ended;
    const char *error;
    if (n < 2) return NULL;
    if (((unsigned)p[0] << 8 | p[1]) % 31 || (p[0] & 15) != 8 || (p[0] >> 4) > 7 || (p[1] & 32)) return "invalid zlib header";
    if ((error = vmax_inflate(p + 2, n - 2, out, limit, &used, &ended)) || !ended || n - 2 - used < 4) return error;
    for (i = 0; i < out->n; ++i) {
        a = (a + out->p[i]) % 65521;
        b = (b + a) % 65521;
    }
    return VMAX_CHECKSUM_OK((uint32_t)b << 16 | a, (uint32_t)vmax_be(p + 2 + used, 4)) ? NULL : "zlib checksum mismatch";
}

/* A strip as Python's reference reads one: chunk CRCs are not checked and IEND is optional. */
static int vmax_png_strip(const uint8_t *p, size_t n, uint8_t *colors, size_t *count) {
    size_t at = 8, width = 0, bpp = 0, i, row_n;
    const uint8_t *header = NULL;
    vmax_buf idat = {0, 0, 0}, raw = {0, 0, 0};
    uint8_t *row;
    if (n < 8 || memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return 0;
    while (n - at >= 8) {
        size_t len = (size_t)vmax_be(p + at, 4);
        const uint8_t *tag = p + at + 4;
        if (len > n - at - 8 || n - at - 8 - len < 4) goto fail;
        if (!memcmp(tag, "IHDR", 4) && len == 13) header = tag + 4;
        else if (!memcmp(tag, "IDAT", 4)) {
            if (!vmax_put(&idat, tag + 4, len)) goto fail;
        } else if (!memcmp(tag, "IEND", 4)) break;
        at += 12 + len;
    }
    if (!header) goto fail;
    width = (size_t)vmax_be(header, 4);
    if (vmax_be(header + 4, 4) != 1 || width < 1 || width > 256 || header[8] != 8 || (header[9] != 6 && header[9] != 2) ||
        header[10] || header[11] || header[12])
        goto fail;
    bpp = header[9] == 6 ? 4 : 3;
    row_n = 1 + width * bpp;
    if (vmax_zlib(idat.p, idat.n, &raw, row_n + 1) || raw.n < row_n || raw.p[0] > 4) goto fail;
    row = raw.p + 1;
    for (i = 0; i < width * bpp; ++i) {
        unsigned left = i >= bpp ? row[i - bpp] : 0;
        switch (raw.p[0]) {
        case 1: row[i] = (uint8_t)(row[i] + left); break;
        case 3: row[i] = (uint8_t)(row[i] + left / 2); break;
        case 4: row[i] = (uint8_t)(row[i] + left); break;
        default: break;
        }
    }
    *count = width < 255 ? width : 255;
    for (i = 0; i < *count; ++i) {
        memcpy(colors + 4 * i, row + bpp * i, bpp);
        if (bpp == 3) colors[4 * i + 3] = 255;
    }
    free(idat.p);
    free(raw.p);
    return 1;
fail:
    free(idat.p);
    free(raw.p);
    return 0;
}

/* JSON (RFC 8259) */

typedef struct { const uint8_t *p; size_t n, at; vmax_arena *a; } vmax_json;

static void vmax_json_space(vmax_json *j) {
    while (j->at < j->n && (j->p[j->at] == ' ' || j->p[j->at] == '\t' || j->p[j->at] == '\n' || j->p[j->at] == '\r'))
        ++j->at;
}

static int vmax_hex4(const uint8_t *p, uint32_t *v) {
    unsigned i;
    *v = 0;
    for (i = 0; i < 4; ++i) {
        unsigned c = p[i];
        *v <<= 4;
        if (c >= '0' && c <= '9') *v |= c - '0';
        else if (c >= 'a' && c <= 'f') *v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') *v |= c - 'A' + 10;
        else return 0;
    }
    return 1;
}

/* Lone surrogate escapes are kept, encoded like other code points, as Python's json module does. */
static const char *vmax_json_string(vmax_json *j, vmax_value *out) {
    size_t start = ++j->at, end;
    int escaped = 0;
    uint8_t *text;
    size_t n = 0;
    for (end = start; end < j->n && j->p[end] != '"'; ++end) {
        if (j->p[end] < 0x20) return "control character in a JSON string";
        if (j->p[end] == '\\') {
            escaped = 1;
            if (++end == j->n) break;
        }
    }
    if (end >= j->n) return "unterminated JSON string";
    if (!vmax_utf8_valid(j->p + start, end - start)) return "invalid UTF-8 in JSON";
    j->at = end + 1;
    out->type = VMAX_STRING;
    out->s = j->p + start;
    out->n = end - start;
    if (!escaped) return NULL;
    if (!(text = (uint8_t *)vmax_alloc(j->a, end - start))) return "out of memory";
    while (start < end) {
        uint32_t c = j->p[start++], low;
        if (c != '\\') {
            text[n++] = (uint8_t)c;
            continue;
        }
        c = j->p[start++];
        switch (c) {
        case '"': case '\\': case '/': text[n++] = (uint8_t)c; break;
        case 'b': text[n++] = 8; break;
        case 'f': text[n++] = 12; break;
        case 'n': text[n++] = 10; break;
        case 'r': text[n++] = 13; break;
        case 't': text[n++] = 9; break;
        case 'u':
            if (end - start < 4 || !vmax_hex4(j->p + start, &c)) return "invalid JSON escape";
            start += 4;
            if (c >= 0xd800 && c < 0xdc00 && end - start >= 6 && j->p[start] == '\\' && j->p[start + 1] == 'u') {
                if (!vmax_hex4(j->p + start + 2, &low)) return "invalid JSON escape";
                if (low >= 0xdc00 && low < 0xe000) {
                    start += 6;
                    c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
                }
            }
            n += vmax_utf8_put(text + n, c);
            break;
        default:
            return "invalid JSON escape";
        }
    }
    out->s = text;
    out->n = n;
    return NULL;
}

/* Integers keep their text; other numbers are doubles, with NaN and Infinity accepted as Python's json module does. */
static const char *vmax_json_number(vmax_json *j, vmax_value *out) {
    size_t start = j->at, digits;
    int integer = 1, negative = 0;
    uint64_t magnitude = 0, limit;
    char small[64], *copy = small;
    const uint8_t *p = j->p;
    if (j->at < j->n && p[j->at] == '-') {
        negative = 1;
        ++j->at;
    }
    if (j->at < j->n && p[j->at] == '0') ++j->at;
    else if (j->at < j->n && p[j->at] >= '1' && p[j->at] <= '9')
        while (j->at < j->n && p[j->at] >= '0' && p[j->at] <= '9') ++j->at;
    else return "invalid JSON number";
    digits = j->at;
    if (j->at < j->n && p[j->at] == '.') {
        integer = 0;
        if (++j->at == j->n || p[j->at] < '0' || p[j->at] > '9') return "invalid JSON number";
        while (j->at < j->n && p[j->at] >= '0' && p[j->at] <= '9') ++j->at;
    }
    if (j->at < j->n && (p[j->at] == 'e' || p[j->at] == 'E')) {
        integer = 0;
        ++j->at;
        if (j->at < j->n && (p[j->at] == '+' || p[j->at] == '-')) ++j->at;
        if (j->at == j->n || p[j->at] < '0' || p[j->at] > '9') return "invalid JSON number";
        while (j->at < j->n && p[j->at] >= '0' && p[j->at] <= '9') ++j->at;
    }
    if (integer) {
        size_t i;
        out->width = 8;
        limit = negative ? (uint64_t)1 << 63 : ((uint64_t)1 << 63) - 1;
        for (i = start + negative; i < digits; ++i) {
            unsigned d = p[i] - '0';
            if (magnitude > (limit - d) / 10) {
                out->width = 0;
                break;
            }
            magnitude = magnitude * 10 + d;
        }
    }
    if (j->at - start >= sizeof small && !(copy = (char *)malloc(j->at - start + 1))) return "out of memory";
    memcpy(copy, p + start, j->at - start);
    copy[j->at - start] = 0;
    out->d = strtod(copy, NULL);
    if (copy != small) free(copy);
    if (out->d - out->d != 0) return "JSON number is not finite";
    if (!integer) {
        out->type = VMAX_REAL;
        out->width = 8;
        return NULL;
    }
    out->type = VMAX_INT;
    if (out->d == 0) out->d = 0;
    out->u = negative ? 0 - magnitude : magnitude;
    out->hi = negative && magnitude ? ~(uint64_t)0 : 0;
    out->s = p + start;
    out->n = j->at - start;
    return NULL;
}

static const char *vmax_json_value(vmax_json *j, vmax_value *out, int depth) {
    const char *error = NULL;
    memset(out, 0, sizeof *out);
    if (depth > VMAX_MAX_DEPTH) return "JSON nested too deeply";
    vmax_json_space(j);
    if (j->at >= j->n) return "truncated JSON";
    switch (j->p[j->at]) {
    case '{':
    case '[': {
        int object = j->p[j->at] == '{';
        vmax_list list = {0, 0, 0};
        ++j->at;
        vmax_json_space(j);
        if (j->at < j->n && j->p[j->at] == (object ? '}' : ']')) ++j->at;
        else
            for (;;) {
                vmax_value item;
                if (object) {
                    vmax_json_space(j);
                    if (j->at >= j->n || j->p[j->at] != '"') { error = "expected a JSON key"; break; }
                    if ((error = vmax_json_string(j, &item))) break;
                    if (!vmax_list_push(&list, &item)) { error = "out of memory"; break; }
                    vmax_json_space(j);
                    if (j->at >= j->n || j->p[j->at] != ':') { error = "expected ':' in JSON"; break; }
                    ++j->at;
                }
                if ((error = vmax_json_value(j, &item, depth + 1))) break;
                if (!vmax_list_push(&list, &item)) { error = "out of memory"; break; }
                vmax_json_space(j);
                if (j->at < j->n && j->p[j->at] == ',') {
                    ++j->at;
                    continue;
                }
                if (j->at < j->n && j->p[j->at] == (object ? '}' : ']')) {
                    ++j->at;
                    break;
                }
                error = "malformed JSON container";
                break;
            }
        if (error) {
            free(list.items);
            return error;
        }
        out->type = object ? VMAX_DICT : VMAX_ARRAY;
        if ((error = vmax_list_finish(&list, j->a, out))) return error;
        if (object) {
            out->n /= 2;
            return vmax_dedupe_keys(out, 1);
        }
        return NULL;
    }
    case '"':
        return vmax_json_string(j, out);
    case 't':
    case 'f':
    case 'n': {
        static const char *const words[3] = {"true", "false", "null"};
        unsigned w = j->p[j->at] == 't' ? 0 : j->p[j->at] == 'f' ? 1 : 2;
        size_t len = strlen(words[w]);
        if (j->n - j->at < len || memcmp(j->p + j->at, words[w], len)) return "invalid JSON literal";
        j->at += len;
        out->type = w == 2 ? VMAX_NULL : VMAX_BOOL;
        out->u = w == 0;
        return NULL;
    }
    default:
        return vmax_json_number(j, out);
    }
}

static const char *vmax_json_parse(const uint8_t *data, size_t size, vmax_arena *a, vmax_value **root) {
    vmax_json j;
    const char *error;
    j.p = data;
    j.n = size;
    j.at = 0;
    j.a = a;
    if (!(*root = vmax_node(a, VMAX_NULL))) return "out of memory";
    if ((error = vmax_json_value(&j, *root, 0))) return error;
    vmax_json_space(&j);
    return j.at == j.n ? NULL : "trailing data after JSON";
}

const char *vmax_json_read(const uint8_t *data, size_t size, vmax_value **root, void **owner) {
    vmax_arena *a = vmax_arena_new();
    uint8_t *copy;
    const char *error;
    *owner = NULL;
    if (!a) return "out of memory";
    if (!(copy = (uint8_t *)vmax_alloc(a, size))) error = "out of memory";
    else {
        if (size) memcpy(copy, data, size);
        error = vmax_json_parse(copy, size, a, root);
    }
    if (error) vmax_owner_free(a);
    else *owner = a;
    return error;
}

/* Zip archives, read as Python's zipfile reads them: ZIP64, data before the archive, names cut at NUL. A file is read
 * and checked when the scene first uses it. */

typedef struct {
    const uint8_t *name, *raw;     /* name: as listed, cut at the first NUL; raw: as stored */
    size_t name_n, raw_n, index;
    uint64_t compressed, size, offset;
    uint32_t crc;
    unsigned method, flags;
    const uint8_t *data;
    size_t data_n;
} vmax_zip_entry;

typedef struct vmax_file {
    struct vmax_file *next;
    const uint8_t *name, *data;
    size_t name_n, data_n;
} vmax_file;

typedef struct {
    const char *dir;
    vmax_file *files;              /* directory files read so far */
    const uint8_t *zip;
    size_t zip_n, entry_count, used;
    vmax_zip_entry *entries;
    vmax_zip_entry **sorted;       /* by name, then position */
    const uint8_t *prefix;
    size_t prefix_n;
} vmax_source;

static int vmax_bytes_cmp(const uint8_t *a, size_t an, const uint8_t *b, size_t bn) {
    int c = an < bn ? (an ? memcmp(a, b, an) : 0) : (bn ? memcmp(a, b, bn) : 0);
    return c ? c : (an > bn) - (an < bn);
}

static int vmax_zip_entry_cmp(const void *a, const void *b) {
    const vmax_zip_entry *x = *(const vmax_zip_entry *const *)a, *y = *(const vmax_zip_entry *const *)b;
    int c = vmax_bytes_cmp(x->name, x->name_n, y->name, y->name_n);
    return c ? c : (x->index > y->index) - (x->index < y->index);
}

static const char *vmax_zip_extra(vmax_zip_entry *e, const uint8_t *x, size_t n) {
    while (n >= 4) {
        size_t len = vmax_le16(x + 2);
        if (len + 4 > n) return "corrupt zip extra field";
        if (vmax_le16(x) == 1) {
            const uint8_t *d = x + 4;
            size_t left = len;
            if (e->size == 0xffffffffu) {
                if (left < 8) return "corrupt zip64 extra field";
                e->size = vmax_le64(d);
                d += 8;
                left -= 8;
            }
            if (e->compressed == 0xffffffffu) {
                if (left < 8) return "corrupt zip64 extra field";
                e->compressed = vmax_le64(d);
                d += 8;
                left -= 8;
            }
            if (e->offset == 0xffffffffu) {
                if (left < 8) return "corrupt zip64 extra field";
                e->offset = vmax_le64(d);
            }
        }
        x += len + 4;
        n -= len + 4;
    }
    return NULL;
}

static const unsigned short vmax_cp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF,
    0x00EE, 0x00EC, 0x00C4, 0x00C5, 0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192, 0x00E1, 0x00ED, 0x00F3, 0x00FA,
    0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557,
    0x255D, 0x255C, 0x255B, 0x2510, 0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559,
    0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4,
    0x221E, 0x03C6, 0x03B5, 0x2229, 0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0};

/* An entry name without the UTF-8 flag (bit 11) is CP437, as Python's zipfile and ZIPFoundation read it. */
static const char *vmax_zip_cp437(vmax_arena *a, vmax_zip_entry *e) {
    size_t i, k = 0;
    uint8_t *name;
    for (i = 0; i < e->name_n && e->name[i] < 0x80; ++i) continue;
    if (i == e->name_n) return NULL;
    if (!(name = (uint8_t *)vmax_alloc(a, 3 * e->name_n))) return "out of memory";
    for (i = 0; i < e->name_n; ++i)
        k += vmax_utf8_put(name + k, e->name[i] < 0x80 ? e->name[i] : vmax_cp437[e->name[i] - 0x80]);
    e->name = name;
    e->name_n = k;
    return NULL;
}

static const char *vmax_zip_index(vmax_ctx *c, const uint8_t *z, size_t n, vmax_source *src) {
    size_t eocd, at, end, count = 0, cap = 0, i, window, name_n, extra_n, comment_n;
    uint64_t size, offset, location, entries;
    if (n < 22) return "not a zip archive";
    if (vmax_le32(z + n - 22) == UINT32_C(0x06054b50) && !vmax_le16(z + n - 2)) eocd = n - 22;
    else {
        window = n > 65536 + 22 ? n - 65536 - 22 : 0;
        for (eocd = n - 4; eocd > window && vmax_le32(z + eocd) != UINT32_C(0x06054b50); --eocd) {
        }
        if (vmax_le32(z + eocd) != UINT32_C(0x06054b50) || n - eocd < 22) return "zip end of central directory not found";
    }
    entries = vmax_le16(z + eocd + 10);
    size = vmax_le32(z + eocd + 12);
    offset = vmax_le32(z + eocd + 16);
    location = eocd;
    if (eocd >= 20 && vmax_le32(z + eocd - 20) == UINT32_C(0x07064b50)) {
        if (vmax_le32(z + eocd - 16) || vmax_le32(z + eocd - 4) > 1) return "multi-disk zip archives are not supported";
        if (eocd >= 76 && vmax_le32(z + eocd - 76) == UINT32_C(0x06064b50)) {
            entries = vmax_le64(z + eocd - 76 + 32);
            size = vmax_le64(z + eocd - 76 + 40);
            offset = vmax_le64(z + eocd - 76 + 48);
            location = eocd - 76;
        }
    }
    if (size > location || offset != location - size) return "zip central directory does not end at its end record";
    at = (size_t)offset;
    end = (size_t)location;
    src->zip = z;
    src->zip_n = n;
    for (; entries; --entries) {
        vmax_zip_entry *e;
        const uint8_t *h = z + at;
        const char *error;
        if (end - at < 46) return "truncated zip central directory";
        if (vmax_le32(h) != UINT32_C(0x02014b50)) return "malformed zip central directory";
        name_n = vmax_le16(h + 28);
        extra_n = vmax_le16(h + 30);
        comment_n = vmax_le16(h + 32);
        if (name_n + extra_n + comment_n > end - at - 46) return "truncated zip central directory";
        if (h[6] > 63) return "unsupported zip version";
        if (count == cap) {
            size_t grown = cap ? 2 * cap : 16;
            vmax_zip_entry *list = (vmax_zip_entry *)vmax_alloc_array(c->a, grown, sizeof *list);
            if (!list) return "out of memory";
            if (count) memcpy(list, src->entries, count * sizeof *list);
            src->entries = list;
            cap = grown;
        }
        e = &src->entries[count];
        memset(e, 0, sizeof *e);
        e->index = count;
        e->flags = vmax_le16(h + 8);
        e->method = vmax_le16(h + 10);
        e->crc = vmax_le32(h + 16);
        e->compressed = vmax_le32(h + 20);
        e->size = vmax_le32(h + 24);
        e->offset = vmax_le32(h + 42);
        at += 46;
        e->raw = z + at;
        e->raw_n = name_n;
        e->name = e->raw;
        e->name_n = name_n && memchr(e->raw, 0, name_n) ? (size_t)((const uint8_t *)memchr(e->raw, 0, name_n) - e->raw) : name_n;
        if ((e->flags & 0x800) && !vmax_utf8_valid(e->raw, name_n)) return "invalid UTF-8 zip entry name";
        if (!(e->flags & 0x800) && (error = vmax_zip_cp437(c->a, e))) return error;
        at += name_n;
        if ((error = vmax_zip_extra(e, z + at, extra_n))) return error;
        at += extra_n + comment_n;
        ++count;
    }
    if (at != end) return "zip central directory holds more than its entry count";
    src->entry_count = count;
    if (count && !(src->sorted = (vmax_zip_entry **)vmax_alloc_array(c->a, count, sizeof *src->sorted))) return "out of memory";
    for (i = 0; i < count; ++i) src->sorted[i] = &src->entries[i];
    if (count) qsort(src->sorted, count, sizeof *src->sorted, vmax_zip_entry_cmp);
    return NULL;
}

static const char *vmax_zip_read(vmax_ctx *c, vmax_source *src, vmax_zip_entry *e) {
    const uint8_t *z = src->zip;
    size_t at, data, available;
    const char *error;
    if (src->zip_n < 30 || e->offset > src->zip_n - 30) return "truncated zip entry header";
    at = (size_t)e->offset;
    if (vmax_le32(z + at) != UINT32_C(0x04034b50)) return "malformed zip entry header";
    data = at + 30 + vmax_le16(z + at + 26) + vmax_le16(z + at + 28);
    if (e->flags & 0x60) return "unsupported zip entry";
    if (vmax_le16(z + at + 26) != e->raw_n || at + 30 + e->raw_n > src->zip_n || memcmp(z + at + 30, e->raw, e->raw_n))
        return "zip entry names differ";
    if (e->flags & 1) return "encrypted zip entries are not supported";
    if (data > src->zip_n) return "truncated zip entry";
    available = src->zip_n - data;
    if (e->compressed < available) available = (size_t)e->compressed;
    if (e->method == 0) {
        if (available < e->compressed && available < e->size) return "truncated zip entry";
        e->data = z + data;
        e->data_n = available < e->size ? available : (size_t)e->size;
    } else if (e->method == 8) {
        vmax_buf b = {0, 0, 0};
        size_t used;
        int ended;
        if ((error = vmax_inflate(z + data, available, &b, (size_t)e->size, &used, &ended)) ||
            (!ended && b.n < e->size && available < e->compressed && (error = "truncated zip entry"))) {
            free(b.p);
            return error;
        }
        if ((error = vmax_keep(c, &b, &e->data, &e->data_n))) return error;
    } else return "unsupported zip compression method";
    if (!VMAX_CHECKSUM_OK(vmax_crc32(e->data, e->data_n, 0), e->crc)) return "zip entry checksum mismatch";
    src->used += e->data_n;
    return NULL;
}

static vmax_zip_entry *vmax_zip_find(const vmax_source *src, const uint8_t *name, size_t name_n) {
    size_t lo = 0, hi = src->entry_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const vmax_zip_entry *e = src->sorted[mid];
        if (vmax_bytes_cmp(e->name, e->name_n, name, name_n) <= 0) lo = mid + 1;
        else hi = mid;
    }
    return lo && !vmax_bytes_cmp(src->sorted[lo - 1]->name, src->sorted[lo - 1]->name_n, name, name_n) ? src->sorted[lo - 1]
                                                                                                        : NULL;
}

static int vmax_zip_listed(const vmax_source *src, const vmax_zip_entry *e) {
    return e->name_n && e->name[e->name_n - 1] != '/' && e->name_n >= src->prefix_n &&
           !memcmp(e->name, src->prefix, src->prefix_n) && !(e->name_n >= 9 && !memcmp(e->name, "__MACOSX/", 9));
}

static const char *vmax_zip_open(vmax_ctx *c, const uint8_t *z, size_t n, vmax_source *src) {
    const char *error;
    size_t i;
    if ((error = vmax_zip_index(c, z, n, src))) return error;
    src->prefix = (const uint8_t *)"";
    src->prefix_n = 0;
    if (!vmax_zip_find(src, (const uint8_t *)"scene.json", 10))
        for (i = 0; i < src->entry_count; ++i) {
            const vmax_zip_entry *e = &src->entries[i];
            const uint8_t *slash = e->name_n ? (const uint8_t *)memchr(e->name, '/', e->name_n) : NULL;
            size_t root = slash ? (size_t)(slash - e->name) : 0;
            if (slash && e->name[e->name_n - 1] != '/' && root >= 5 && !memcmp(slash - 5, ".vmax", 5) &&
                (!src->prefix_n || vmax_bytes_cmp(e->name, root, src->prefix, src->prefix_n - 1) < 0)) {
                src->prefix = e->name;
                src->prefix_n = root + 1;
            }
        }
    return NULL;
}

static const char vmax_too_large[] = "scene files exceed the reader's budget";

/* Follows symbolic links. 0 read, 1 missing or not a regular file, -1 read or memory error, -2 larger than limit */
static int vmax_read_regular(const char *path, size_t limit, uint8_t **data, size_t *size) {
    vmax_buf b = {0, 0, 0};
    int r = 0;
    *data = NULL;
    *size = 0;
#ifdef VMAX_POSIX
    struct stat st;
    long got = 1;
    int f = open(path, O_RDONLY | O_NONBLOCK);
    if (f < 0) return 1;
    if (fstat(f, &st) || !S_ISREG(st.st_mode)) r = 1;
    else if ((uint64_t)st.st_size > limit) r = -2;
    while (!r && got > 0) {
        if (b.n > limit) r = -2;
        else if (!vmax_reserve(&b, 65536) || (got = (long)read(f, b.p + b.n, 65536)) < 0) r = -1;
        else b.n += (size_t)got;
    }
    close(f);
#else
    size_t got = 1;
    FILE *f = fopen(path, "rb");
    if (!f) return 1;
    while (!r && got) {
        if (b.n > limit) r = -2;
        else if (!vmax_reserve(&b, 65536)) r = -1;
        else b.n += got = fread(b.p + b.n, 1, 65536, f);
    }
    if (!r && ferror(f)) r = -1;
    fclose(f);
#endif
    if (!r && b.n > limit) r = -2;
    if (!r && !b.p && !(b.p = (uint8_t *)malloc(1))) r = -1;
    if (r) {
        free(b.p);
        b.p = NULL;
        b.n = 0;
    }
    *data = b.p;
    *size = b.n;
    return r;
}

/* A directory file. 1 found, 0 missing or not a regular file, -1 error */
static int vmax_dir_read(vmax_ctx *c, vmax_source *src, const uint8_t *name, size_t name_n, const char **error) {
    size_t dir_n = strlen(src->dir), n;
    char *path = (char *)vmax_alloc(c->a, dir_n + name_n + 2);
    vmax_file *f = (vmax_file *)vmax_alloc(c->a, sizeof *f);
    uint8_t *data;
    int r;
    if (!path || !f) {
        *error = "out of memory";
        return -1;
    }
    memcpy(path, src->dir, dir_n);
    path[dir_n] = '/';
    memcpy(path + dir_n + 1, name, name_n);
    path[dir_n + 1 + name_n] = 0;
    if ((r = vmax_read_regular(path, VMAX_BUDGET - src->used, &data, &n)) == -2) {
        *error = vmax_too_large;
        return -1;
    }
    if (r) return 0;
    if (!vmax_adopt(c->a, data)) {
        *error = "out of memory";
        return -1;
    }
    src->used += n;
    f->name = (const uint8_t *)path + dir_n + 1;
    f->name_n = name_n;
    f->data = data;
    f->data_n = n;
    f->next = src->files;
    src->files = f;
    return 1;
}

/* 1 found, 0 missing, -1 error */
static int vmax_source_read(vmax_ctx *c, vmax_source *src, const uint8_t *name, size_t name_n, const uint8_t **out,
                            size_t *n, const char **error) {
    if (memchr(name, 0, name_n)) return 0;
    if (src->dir) {
        vmax_file *f;
        int r;
        for (f = src->files; f && (f->name_n != name_n || memcmp(f->name, name, name_n)); f = f->next) continue;
        if (!f && (r = vmax_dir_read(c, src, name, name_n, error)) <= 0) return r;
        f = f ? f : src->files;
        *out = f->data;
        *n = f->data_n;
        return 1;
    } else {
        uint8_t *full = (uint8_t *)malloc(src->prefix_n + name_n + 1);
        vmax_zip_entry *e;
        if (!full) {
            *error = "out of memory";
            return -1;
        }
        memcpy(full, src->prefix, src->prefix_n);
        memcpy(full + src->prefix_n, name, name_n);
        e = vmax_zip_find(src, full, src->prefix_n + name_n);
        free(full);
        if (!e || !vmax_zip_listed(src, e)) return 0;
        if (!e->data) {
            const char *failure = e->size > VMAX_BUDGET - src->used ? vmax_too_large : vmax_zip_read(c, src, e);
            if (failure) {
                e->data = NULL;
                *error = failure;
                return -1;
            }
        }
        *out = e->data;
        *n = e->data_n;
        return 1;
    }
}

/* Palettes (docs/palette.md "Reading") */

static int vmax_text_is(const vmax_value *v, const char *s) { return vmax_is(v, VMAX_STRING) && vmax_is_key(v, s); }

static int vmax_number(const vmax_value *v, double *out) {
    if (!v || (v->type != VMAX_INT && v->type != VMAX_REAL)) return 0;
    if (v->type == VMAX_INT && v->s) *out = v->d;
    else vmax_real_value(v, out);
    return 1;
}

static int vmax_settings_count(const vmax_value *root) {
    static const char *const mixes[] = {"n",  "r",  "v",  "w",  "p",   "ng",  "rg",  "vg",  "wg",  "pg", "nd", "rd",
                                        "vd", "wd", "pd", "ndg", "rdg", "vdg", "wdg", "pdg", "u",  "dg", "dr"};
    const vmax_value *cmt = vmax_dict_get(root, "cmt");
    double ignored;
    size_t i;
    if (!vmax_is(root, VMAX_DICT) || !vmax_is(vmax_dict_get(root, "indices"), VMAX_ARRAY) ||
        !vmax_is(vmax_dict_get(root, "current"), VMAX_INT) || !vmax_is(vmax_dict_get(root, "name"), VMAX_STRING) ||
        !vmax_is(vmax_dict_get(root, "type"), VMAX_INT) || !vmax_number(vmax_dict_get(root, "transparency"), &ignored))
        return 0;
    if (!cmt) return 1;
    for (i = 0; i < sizeof mixes / sizeof *mixes; ++i)
        if (vmax_text_is(cmt, mixes[i])) return 1;
    return 0;
}

/* A file name the scene may use: a non-empty string other than . and .. without / or \. */
static int vmax_plain_name(const vmax_value *v) {
    return vmax_is(v, VMAX_STRING) && v->n && !(v->n == 1 && v->s[0] == '.') && !(v->n == 2 && !memcmp(v->s, "..", 2)) &&
           !memchr(v->s, '/', v->n) && !memchr(v->s, '\\', v->n);
}

static const char *vmax_read_palette(vmax_ctx *c, vmax_source *src, const vmax_value *pal, vmax_palette *p) {
    const uint8_t *data, *png = NULL;
    size_t n, png_n = 0;
    const char *error = NULL;
    vmax_value *root;
    int r, strip;
    memset(p, 0, sizeof *p);
    if (!vmax_plain_name(pal)) return NULL;
    if (pal->n >= 4 && !memcmp(pal->s + pal->n - 4, ".png", 4)) {
        uint8_t *name = (uint8_t *)malloc(pal->n + 13);
        if (!name) return "out of memory";
        memcpy(name, pal->s, pal->n - 4);
        memcpy(name + pal->n - 4, ".settings.vmaxpsb", 17);
        r = vmax_source_read(c, src, name, pal->n + 13, &data, &n, &error);
        free(name);
    } else r = vmax_source_read(c, src, pal->s, pal->n, &data, &n, &error);
    if (r < 0) return error;
    if (r && !vmax_bplist_parse(data, n, c->a, &root) && vmax_settings_count(root)) p->settings = root;
    r = vmax_source_read(c, src, pal->s, pal->n, &png, &png_n, &error);
    if (r < 0) return error;
    strip = r && vmax_png_strip(png, png_n, p->colors, &p->color_count);
    if (!strip) p->color_count = 0;
    if (p->settings) {
        const vmax_value *colors = vmax_dict_get(p->settings, "colors");
        p->source = VMAX_PALETTE_SETTINGS;
        if (vmax_is(colors, VMAX_DATA) && !(colors->n >= 8 && !memcmp(colors->s, "bplist00", 8)) && colors->n % 4 == 0) {
            p->color_count = colors->n / 4 < 255 ? colors->n / 4 : 255;
            if (p->color_count) memcpy(p->colors, colors->s, 4 * p->color_count);
        } else if (strip) p->source = VMAX_PALETTE_SETTINGS_PNG;
        else p->color_count = 0;
        return NULL;
    }
    p->source = strip ? VMAX_PALETTE_PNG : r ? VMAX_PALETTE_PICTURE : VMAX_PALETTE_DEFAULT;
    return NULL;
}

/* Scenes (SPEC §1, docs/scene-json.md, interop/vectors/README.md "Scene summary") */

static const char *vmax_scene_contents(vmax_ctx *c, vmax_source *src, vmax_scene_object *o) {
    const vmax_value *name = vmax_dict_get(o->json, "data");
    const uint8_t *data;
    size_t n;
    const char *error = NULL;
    vmax_buf b = {0, 0, 0};
    uint64_t file = 0;
    int r;
    if (!vmax_plain_name(name)) {
        o->contents_state = VMAX_CONTENTS_ERROR;
        o->contents_error = "the data value names no file";
        return NULL;
    }
    if ((r = vmax_source_read(c, src, name->s, name->n, &data, &n, &error)) < 0) return error;
    if (!r) {
        o->contents_state = VMAX_CONTENTS_MISSING;
        return NULL;
    }
    if (name->n >= 8 && !memcmp(name->s + name->n - 8, ".scndata", 8)) {
        int voxels = n >= 5 && !memcmp(data, "VXC\032", 4) && (data[4] & 0xc0) == 0x80;
        size_t end, i;
        if (!voxels && n >= 3 && !memcmp(data, "bvx", 3) &&
            !vmax_unsized_lzfse(c, data, n, c->budget < VMAX_LIMIT ? c->budget : VMAX_LIMIT, &b, &end)) {
            for (voxels = 1, i = 0; b.n >= 15 && i <= b.n - 15 && voxels; ++i)
                if (!memcmp(b.p + i, "NSKeyedArchiver", 15)) voxels = 0;
            c->inflated += b.n;
            data = b.p;
            n = b.n;
        }
        if (!voxels) o->contents_state = VMAX_CONTENTS_MESH;
    }
    if (o->contents_state != VMAX_CONTENTS_MESH &&
        (o->contents_error = vmax_object_load(data, n, VMAX_CONTENTS, &o->contents,
                                              c->inflated < VMAX_BUDGET ? VMAX_BUDGET - c->inflated : 0, &file)))
        o->contents_state = VMAX_CONTENTS_ERROR;
    free(b.p);
    c->inflated += file;
    return c->inflated > VMAX_BUDGET ? "scene data inflates past 1 GiB" : NULL;
}

/* For each object, the first object whose key names the same file: a package file is decoded once per scene. */
static size_t *vmax_first_use(const vmax_scene *s, const char *key) {
    size_t i, k = 0, n = s->object_count ? s->object_count : 1, *first = (size_t *)malloc(n * sizeof *first);
    vmax_key_ref *refs = (vmax_key_ref *)malloc(n * sizeof *refs);
    if (!first || !refs) {
        free(first);
        free(refs);
        return NULL;
    }
    for (i = 0; i < s->object_count; ++i) {
        const vmax_value *v = vmax_dict_get(s->objects[i].json, key);
        first[i] = i;
        if (vmax_is(v, VMAX_STRING)) {
            refs[k].s = v->s;
            refs[k].n = v->n;
            refs[k++].index = i;
        }
    }
    qsort(refs, k, sizeof *refs, vmax_key_cmp);
    for (i = 1; i < k; ++i)
        if (!vmax_bytes_cmp(refs[i].s, refs[i].n, refs[i - 1].s, refs[i - 1].n)) first[refs[i].index] = first[refs[i - 1].index];
    free(refs);
    return first;
}

static const char *vmax_scene_read(vmax_ctx *c, vmax_source *src, vmax_scene *s) {
    const uint8_t *data;
    size_t n, i, *data_first = NULL, *pal_first = NULL;
    const char *error = NULL;
    vmax_value *root;
    const vmax_value *version, *objects, *groups;
    int r = vmax_source_read(c, src, (const uint8_t *)"scene.json", 10, &data, &n, &error), pairs;
    if (r < 0) return error;
    if (!r) return "scene.json is missing";
    if ((error = vmax_json_parse(data, n, c->a, &root))) return error;
    s->json = root;
    version = vmax_dict_get(root, "v");
    objects = vmax_dict_get(root, "objects");
    groups = vmax_dict_get(root, "groups");
    if (!vmax_is(root, VMAX_DICT) || !vmax_is(version, VMAX_INT) || !vmax_is(objects, VMAX_ARRAY)) return "scene.json needs v and objects";
    if (groups && !vmax_is(groups, VMAX_ARRAY)) return "scene.json groups is not an array";
    if (version->width != 8) return "scene version out of range";
    s->version = (int64_t)version->u;
    pairs = s->version == 2 && objects->n && objects->items[0].type == VMAX_STRING;
    if (pairs) {
        if (objects->n % 2) return "version 2 objects must alternate an ID string and an object";
        for (i = 0; i < objects->n; i += 2)
            if (objects->items[i].type != VMAX_STRING || objects->items[i + 1].type != VMAX_DICT)
                return "version 2 objects must alternate an ID string and an object";
    }
    n = pairs ? objects->n / 2 : objects->n;
    if (n && !(s->objects = (vmax_scene_object *)vmax_alloc_array(c->a, n, sizeof(vmax_scene_object)))) return "out of memory";
    if (n) memset(s->objects, 0, n * sizeof(vmax_scene_object));
    s->object_count = n;
    for (i = 0; i < n; ++i) {
        vmax_scene_object *o = &s->objects[i];
        o->json = &objects->items[pairs ? 2 * i + 1 : i];
        o->id = pairs ? &objects->items[2 * i] : vmax_dict_get(o->json, "id");
        if (!vmax_is(o->id, VMAX_STRING)) return "scene node without id";
    }
    if (groups) {
        for (i = 0; i < groups->n; ++i)
            if (!vmax_is(vmax_dict_get(&groups->items[i], "id"), VMAX_STRING)) return "scene node without id";
        s->groups = groups->items;
        s->group_count = groups->n;
    }
    if (!(data_first = vmax_first_use(s, "data")) || !(pal_first = vmax_first_use(s, "pal"))) error = "out of memory";
    for (i = 0; i < n && !error; ++i) {
        vmax_scene_object *o = &s->objects[i], *d = &s->objects[data_first[i]];
        if (d == o) error = vmax_scene_contents(c, src, o);
        else {
            o->contents_state = d->contents_state;
            o->contents_error = d->contents_error;
            o->contents = d->contents;
            o->contents.owner = NULL;
        }
        if (error) break;
        if (pal_first[i] == i) error = vmax_read_palette(c, src, vmax_dict_get(o->json, "pal"), &o->palette);
        else o->palette = s->objects[pal_first[i]].palette;
    }
    free(data_first);
    free(pal_first);
    if (error) return error;
    r = vmax_source_read(c, src, (const uint8_t *)"animations.vmaxa", 16, &data, &n, &error);
    if (r < 0) s->animation_error = 1;
    else if (r) {
        if (vmax_json_parse(data, n, c->a, &root) || !vmax_is(root, VMAX_DICT)) s->animation_error = 1;
        else s->animation = root;
    }
    return NULL;
}

static const char *vmax_scene_finish(vmax_ctx *c, vmax_source *src, vmax_scene *out) {
    const char *error = vmax_scene_read(c, src, out);
    if (error) vmax_scene_free(out);
    return error;
}

static const char *vmax_scene_zip(vmax_ctx *c, const uint8_t *data, size_t size, vmax_scene *out) {
    vmax_source src;
    const char *error;
    memset(&src, 0, sizeof src);
    if (size < 4 || memcmp(data, "PK\003\004", 4)) error = "not a scene directory or zip archive";
    else error = vmax_zip_open(c, data, size, &src);
    if (error) {
        vmax_scene_free(out);
        return error;
    }
    return vmax_scene_finish(c, &src, out);
}

static const char *vmax_scene_begin(vmax_scene *out, vmax_ctx *c) {
    memset(out, 0, sizeof *out);
    if (!(c->a = vmax_arena_new())) return "out of memory";
    c->budget = VMAX_BUDGET;
    c->inflated = 0;
    c->room = VMAX_BUDGET;
    out->owner = c->a;
    return NULL;
}

const char *vmax_scene_read_zip(const uint8_t *data, size_t size, vmax_scene *out) {
    vmax_ctx c;
    uint8_t *copy;
    const char *error = vmax_scene_begin(out, &c);
    if (error) return error;
    if (!(copy = (uint8_t *)vmax_alloc(c.a, size))) {
        vmax_scene_free(out);
        return "out of memory";
    }
    if (size) memcpy(copy, data, size);
    return vmax_scene_zip(&c, copy, size, out);
}

const char *vmax_scene_open(const char *path, vmax_scene *out) {
    vmax_ctx c;
    size_t size;
    uint8_t *data;
    int r;
    const char *error = vmax_scene_begin(out, &c);
    if (error) return error;
    if ((r = vmax_read_regular(path, VMAX_BUDGET, &data, &size)) == 1) {
        vmax_source src;
        memset(&src, 0, sizeof src);
        src.dir = path;
        return vmax_scene_finish(&c, &src, out);
    }
    if (r || !vmax_adopt(c.a, data)) {
        vmax_scene_free(out);
        return r == -2 ? vmax_too_large : "cannot read the scene";
    }
    return vmax_scene_zip(&c, data, size, out);
}

void vmax_scene_free(vmax_scene *scene) {
    size_t i;
    if (!scene) return;
    for (i = 0; i < scene->object_count; ++i) vmax_object_free(&scene->objects[i].contents);
    vmax_owner_free(scene->owner);
    memset(scene, 0, sizeof *scene);
}

int vmax_read_file(const char *path, uint8_t **data, size_t *size) {
    int r = vmax_read_regular(path, VMAX_BUDGET, data, size);
    return r < -1 ? -1 : r;
}

/* Scene summary (interop/vectors/README.md): a missing value, or one of the wrong type, prints "-". */

static int vmax_put_text(vmax_buf *b, const vmax_value *s) {
    size_t i;
    if (!vmax_is(s, VMAX_STRING)) return vmax_putc(b, '-');
    for (i = 0; i < s->n; ++i)
        if (!vmax_putc(b, s->s[i] < 0x20 ? '?' : s->s[i])) return 0;
    return 1;
}

static int vmax_put_g(vmax_buf *b, double d) { return d != d ? vmax_printf(b, "nan") : vmax_printf(b, "%.17g", d); }

static int vmax_put_num(vmax_buf *b, const vmax_value *v, const char *otherwise) {
    double d;
    return vmax_number(v, &d) ? vmax_put_g(b, d) : vmax_printf(b, "%s", otherwise);
}

static int vmax_put_nums(vmax_buf *b, const vmax_value *v, size_t n) {
    size_t i;
    double d;
    if (!vmax_is(v, VMAX_ARRAY) || v->n != n) return vmax_putc(b, '-');
    for (i = 0; i < n; ++i)
        if (!vmax_number(&v->items[i], &d)) return vmax_putc(b, '-');
    for (i = 0; i < n; ++i)
        if ((i && !vmax_putc(b, ',')) || (vmax_number(&v->items[i], &d), !vmax_put_g(b, d))) return 0;
    return 1;
}

/* Python's str(int(v)) for a JSON number equal to an integer. */
static int vmax_put_int_text(vmax_buf *b, const vmax_value *v) {
    if (vmax_is(v, VMAX_INT) && v->s) {
        if (v->n == 2 && !memcmp(v->s, "-0", 2)) return vmax_putc(b, '0');
        return vmax_put(b, v->s, v->n);
    }
    if (vmax_is(v, VMAX_REAL) && v->d - v->d == 0) {
        double whole = v->d < 0 ? -v->d : v->d;
        if (whole < 4503599627370496.0 && (double)(int64_t)whole != whole) return vmax_putc(b, '-');
        return v->d == 0 ? vmax_putc(b, '0') : vmax_printf(b, "%.0f", v->d);
    }
    return vmax_putc(b, '-');
}

static void vmax_contents_text(const vmax_scene_object *o, char text[88]) {
    vmax_geometry_hash g;
    char hex[65];
    if (o->contents_state == VMAX_CONTENTS_MESH) strcpy(text, "mesh");
    else if (o->contents_state == VMAX_CONTENTS_MISSING) strcpy(text, "missing");
    else {
        vmax_sha256_init(&g.sha);
        g.count = 0;
        if (o->contents_state == VMAX_CONTENTS_ERROR || vmax_object_voxels(&o->contents, vmax_hash_voxel, &g))
            strcpy(text, "error");
        else {
            vmax_sha256_hex(&g.sha, hex);
            snprintf(text, 88, "%lu %s", (unsigned long)g.count, hex);
        }
    }
}

static int vmax_put_scene_object(vmax_buf *b, size_t i, const vmax_scene_object *o, const char *contents) {
    static const char *const sources[] = {"default", "settings", "settings+png", "png", "picture"};
    const vmax_palette *p = &o->palette;
    const vmax_value *f = o->json, *h = vmax_dict_get(f, "h"), *t_r = vmax_dict_get(f, "t_r"), *materials;
    char hex[65];
    size_t k;
    unsigned long index = (unsigned long)i;
    if (!vmax_printf(b, "object %lu id ", index) || !vmax_put_text(b, o->id) || !vmax_printf(b, " name ") ||
        !vmax_put_text(b, vmax_dict_get(f, "n")) || !vmax_printf(b, " parent ") || !vmax_put_text(b, vmax_dict_get(f, "pid")) ||
        !vmax_printf(b, " data ") || !vmax_put_text(b, vmax_dict_get(f, "data")) || !vmax_printf(b, " pal ") ||
        !vmax_put_text(b, vmax_dict_get(f, "pal")) || !vmax_printf(b, " hist ") || !vmax_put_text(b, vmax_dict_get(f, "hist")) ||
        !vmax_printf(b, " hidden %d\n", vmax_is(h, VMAX_BOOL) && h->u ? 1 : 0))
        return 0;
    if (!vmax_printf(b, "object %lu transform ", index) || !vmax_put_nums(b, vmax_dict_get(f, "t_p"), 3) || !vmax_putc(b, ' ') ||
        !(t_r ? vmax_put_nums(b, t_r, 4) : vmax_printf(b, "euler ") && vmax_put_nums(b, vmax_dict_get(f, "t_a"), 3)) ||
        !vmax_putc(b, ' ') || !vmax_put_nums(b, vmax_dict_get(f, "t_s"), 3) || !vmax_putc(b, '\n'))
        return 0;
    if (!vmax_printf(b, "object %lu contents %s\n", index, contents)) return 0;
    vmax_sha256_of(p->colors, 4 * p->color_count, hex);
    if (!vmax_printf(b, "object %lu palette %s colors %lu %s\n", index, sources[p->source], (unsigned long)p->color_count, hex))
        return 0;
    materials = vmax_dict_get(p->settings, "materials");
    if ((p->source != VMAX_PALETTE_SETTINGS && p->source != VMAX_PALETTE_SETTINGS_PNG) || !vmax_is(materials, VMAX_ARRAY))
        return 1;
    for (k = 0; k < materials->n; ++k) {
        const vmax_value *m = &materials->items[k], *sh = vmax_dict_get(m, "sh"), *md = vmax_dict_get(m, "md");
        double d;
        int medium = vmax_number(vmax_dict_get(md, "t"), &d) && vmax_number(vmax_dict_get(md, "i"), &d) &&
                     vmax_number(vmax_dict_get(md, "a"), &d);
        if (m->type != VMAX_DICT) continue;
        if (!vmax_printf(b, "object %lu material ", index) || !vmax_put_text(b, vmax_dict_get(m, "mi")) ||
            !vmax_printf(b, " sic ") || !vmax_put_num(b, vmax_dict_get(m, "sic"), "-") || !vmax_printf(b, " mc ") ||
            !vmax_put_num(b, vmax_dict_get(m, "mc"), "-") || !vmax_printf(b, " rc ") ||
            !vmax_put_num(b, vmax_dict_get(m, "rc"), "-") ||
            !vmax_printf(b, " shadows %d medium ", vmax_is(sh, VMAX_BOOL) && !sh->u ? 0 : 1))
            return 0;
        if (medium) {
            if (!vmax_put_num(b, vmax_dict_get(md, "t"), "") || !vmax_putc(b, ',') || !vmax_put_num(b, vmax_dict_get(md, "i"), "") ||
                !vmax_putc(b, ',') || !vmax_put_num(b, vmax_dict_get(md, "a"), ""))
                return 0;
        } else if (!vmax_printf(b, "none")) return 0;
        if (!vmax_printf(b, " name ") || !vmax_put_text(b, vmax_dict_get(m, "nm")) || !vmax_putc(b, '\n')) return 0;
    }
    return 1;
}

static size_t vmax_list_n(const vmax_value *v) { return vmax_is(v, VMAX_ARRAY) ? v->n : 0; }

static int vmax_put_key(vmax_buf *b, size_t c, size_t t, size_t k, const vmax_value *key) {
    const vmax_value *value = vmax_dict_get(key, "value"), *kind = vmax_dict_get(value, "kind"), *body;
    body = vmax_is(kind, VMAX_STRING) ? vmax_dict_find(value, kind->s, kind->n) : NULL;
    if (!vmax_printf(b, "key %lu %lu %lu time ", (unsigned long)c, (unsigned long)t, (unsigned long)k) ||
        !vmax_put_num(b, vmax_dict_get(key, "time"), "-") || !vmax_printf(b, " interpolation ") ||
        !vmax_put_text(b, vmax_dict_get(key, "interpolation")) || !vmax_printf(b, " value ") || !vmax_put_text(b, kind) ||
        !vmax_putc(b, ' '))
        return 0;
    if ((vmax_text_is(kind, "vector3") || vmax_text_is(kind, "quaternion")) && vmax_is(body, VMAX_DICT)) {
        static const char *const axes[4] = {"x", "y", "z", "w"};
        size_t i, n = vmax_text_is(kind, "vector3") ? 3 : 4;
        for (i = 0; i < n; ++i)
            if ((i && !vmax_putc(b, ',')) || !vmax_put_num(b, vmax_dict_get(body, axes[i]), "-")) return 0;
    } else if (vmax_text_is(kind, "scalar")) {
        if (!vmax_put_num(b, body, "-")) return 0;
    } else if (vmax_text_is(kind, "boolean") && vmax_is(body, VMAX_BOOL)) {
        if (!vmax_printf(b, body->u ? "true" : "false")) return 0;
    } else if (!vmax_putc(b, '-')) return 0;
    return vmax_putc(b, '\n');
}

static int vmax_put_animation(vmax_buf *b, const vmax_scene *s) {
    const vmax_value *a = s->animation, *clips = vmax_dict_get(a, "clips"), *plays = vmax_dict_get(a, "scene_composition");
    size_t c, t, k;
    if (s->animation_error) return vmax_printf(b, "animation error\n");
    if (!a) return vmax_printf(b, "animation none\n");
    if (!vmax_printf(b, "animation ") || !vmax_put_int_text(b, vmax_dict_get(a, "format_version")) ||
        !vmax_printf(b, " clips %lu plays %lu\n", (unsigned long)vmax_list_n(clips), (unsigned long)vmax_list_n(plays)))
        return 0;
    for (c = 0; c < vmax_list_n(clips); ++c) {
        const vmax_value *clip = &clips->items[c], *tracks = vmax_dict_get(clip, "tracks"), *markers = vmax_dict_get(clip, "markers");
        if (!vmax_printf(b, "clip %lu id ", (unsigned long)c) || !vmax_put_text(b, vmax_dict_get(clip, "id")) ||
            !vmax_printf(b, " name ") || !vmax_put_text(b, vmax_dict_get(clip, "name")) || !vmax_printf(b, " duration ") ||
            !vmax_put_num(b, vmax_dict_get(clip, "duration"), "-") || !vmax_printf(b, " fps ") ||
            !vmax_put_num(b, vmax_dict_get(clip, "frameRate"), "-") || !vmax_printf(b, " loop ") ||
            !vmax_put_text(b, vmax_dict_get(clip, "loopMode")) ||
            !vmax_printf(b, " tracks %lu markers %lu\n", (unsigned long)vmax_list_n(tracks), (unsigned long)vmax_list_n(markers)))
            return 0;
        for (t = 0; t < vmax_list_n(tracks); ++t) {
            const vmax_value *track = &tracks->items[t], *keys = vmax_dict_get(track, "keyframes");
            if (!vmax_printf(b, "track %lu %lu id ", (unsigned long)c, (unsigned long)t) ||
                !vmax_put_text(b, vmax_dict_get(track, "id")) || !vmax_printf(b, " target ") ||
                !vmax_put_text(b, vmax_dict_get(track, "targetID")) || !vmax_printf(b, " channel ") ||
                !vmax_put_text(b, vmax_dict_get(track, "channel")) || !vmax_printf(b, " keys %lu\n", (unsigned long)vmax_list_n(keys)))
                return 0;
            for (k = 0; k < vmax_list_n(keys); ++k)
                if (!vmax_put_key(b, c, t, k, &keys->items[k])) return 0;
        }
        for (t = 0; t < vmax_list_n(markers); ++t) {
            const vmax_value *m = &markers->items[t];
            if (!vmax_printf(b, "marker %lu %lu time ", (unsigned long)c, (unsigned long)t) ||
                !vmax_put_num(b, vmax_dict_get(m, "time"), "-") || !vmax_printf(b, " name ") ||
                !vmax_put_text(b, vmax_dict_get(m, "name")) || !vmax_printf(b, " color ") ||
                !vmax_put_int_text(b, vmax_dict_get(m, "color")) || !vmax_putc(b, '\n'))
                return 0;
        }
    }
    for (c = 0; c < vmax_list_n(plays); ++c) {
        const vmax_value *p = &plays->items[c];
        if (!vmax_printf(b, "play %lu element ", (unsigned long)c) || !vmax_put_text(b, vmax_dict_get(p, "element_id")) ||
            !vmax_printf(b, " clip ") || !vmax_put_text(b, vmax_dict_get(p, "clip_id")) || !vmax_printf(b, " start ") ||
            !vmax_put_num(b, vmax_dict_get(p, "start_time"), "0") || !vmax_printf(b, " speed ") ||
            !vmax_put_num(b, vmax_dict_get(p, "playback_speed"), "1") || !vmax_printf(b, " repeat ") ||
            !vmax_put_int_text(b, vmax_dict_get(p, "repeat_count")) || !vmax_putc(b, '\n'))
            return 0;
    }
    return 1;
}

const char *vmax_scene_summary(const vmax_scene *s, char **text, size_t *size) {
    vmax_buf b = {0, 0, 0};
    size_t i, *first = vmax_first_use(s, "data");
    char (*contents)[88] = (char (*)[88])malloc((s->object_count ? s->object_count : 1) * sizeof *contents);
    int ok = first && contents && vmax_printf(&b, "scene %lld objects %lu groups %lu\n", (long long)s->version,
                                              (unsigned long)s->object_count, (unsigned long)s->group_count);
    *text = NULL;
    for (i = 0; i < s->group_count && ok; ++i) {
        const vmax_value *g = &s->groups[i], *type = vmax_dict_get(g, "groupType");
        ok = vmax_printf(&b, "group %lu id ", (unsigned long)i) && vmax_put_text(&b, vmax_dict_get(g, "id")) &&
             vmax_printf(&b, " name ") && vmax_put_text(&b, vmax_dict_get(g, "name")) && vmax_printf(&b, " parent ") &&
             vmax_put_text(&b, vmax_dict_get(g, "pid")) &&
             vmax_printf(&b, " type %s\n", vmax_text_is(type, "geometry") ? "geometry" : vmax_text_is(type, "bone") ? "bone" : "group");
    }
    for (i = 0; i < s->object_count && ok; ++i) {
        if (first[i] == i) vmax_contents_text(&s->objects[i], contents[i]);
        else memcpy(contents[i], contents[first[i]], sizeof *contents);
        ok = vmax_put_scene_object(&b, i, &s->objects[i], contents[i]);
    }
    free(first);
    free(contents);
    ok = ok && vmax_put_animation(&b, s) && vmax_putc(&b, 0);
    if (!ok) {
        free(b.p);
        return "out of memory";
    }
    *text = (char *)b.p;
    if (size) *size = b.n - 1;
    return NULL;
}

#endif
#endif
