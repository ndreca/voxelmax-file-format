/* Reader limits on hostile input: shared and nested values, run sizes, package reads, chunk ids, CBOR keys, scene
 * structure and the re-encoded metadata of original objects. */
#define _POSIX_C_SOURCE 200809L
#define VMAX_IMPLEMENTATION
#include "vmax.h"

static int failures;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, fprintf(stderr, "reader_test.c:%d: %s\n", __LINE__, #x)))

static int same(const char *error, const char *expected) { return error && !strcmp(error, expected); }

static void put_le(uint8_t *p, uint64_t v, unsigned n) {
    unsigned i;
    for (i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

/* Binary property lists with one-byte references and two-byte offsets; object 0 is the top. */
typedef struct { uint8_t b[65536]; size_t n, count, off[256]; } plist;

static void add(plist *p, const void *bytes, size_t n) {
    if (!p->n) memcpy(p->b, "bplist00", p->n = 8);
    p->off[p->count++] = p->n;
    memcpy(p->b + p->n, bytes, n);
    p->n += n;
}

static void add_text(plist *p, const char *s) {
    uint8_t b[16];
    b[0] = (uint8_t)(0x50 | strlen(s));
    memcpy(b + 1, s, strlen(s));
    add(p, b, 1 + strlen(s));
}

static void add_real(plist *p, uint64_t bits, int width) {
    uint8_t b[9];
    int i;
    b[0] = width == 4 ? 0x22 : 0x23;
    for (i = 0; i < width; ++i) b[1 + i] = (uint8_t)(bits >> (8 * (width - 1 - i)));
    add(p, b, 1 + (size_t)width);
}

static void finish(plist *p) {
    size_t i, table = p->n;
    for (i = 0; i < p->count; ++i) {
        p->b[p->n++] = (uint8_t)(p->off[i] >> 8);
        p->b[p->n++] = (uint8_t)p->off[i];
    }
    memset(p->b + p->n, 0, 32);
    p->b[p->n + 6] = 2;
    p->b[p->n + 7] = 1;
    p->b[p->n + 15] = (uint8_t)p->count;
    p->b[p->n + 30] = (uint8_t)(table >> 8);
    p->b[p->n + 31] = (uint8_t)table;
    p->n += 32;
}

static const char *parse(plist *p) {
    vmax_arena *a = vmax_arena_new();
    vmax_value *root;
    const char *error;
    finish(p);
    error = vmax_bplist_parse(p->b, p->n, a, &root);
    vmax_owner_free(a);
    return error;
}

/* Objects 1..head-1 chain down to an integer at head. With wrappers, the top also holds a chain of that many arrays
 * that ends at object 1, so object 1 is reached again, already decoded, deeper down. */
static const char *plist_chain(size_t head, size_t wrappers) {
    static plist p;
    uint8_t top[3] = {0xA2, 1, 0}, link[2] = {0xA1, 0};
    size_t k;
    p.n = p.count = 0;
    top[0] = wrappers ? 0xA2 : 0xA1;
    top[2] = (uint8_t)(head + 1);
    add(&p, top, wrappers ? 3 : 2);
    for (k = 1; k < head; ++k) add(&p, (link[1] = (uint8_t)(k + 1), link), 2);
    add(&p, "\x10\x07", 2);
    for (k = 0; k < wrappers; ++k) add(&p, (link[1] = (uint8_t)(k + 1 < wrappers ? head + 2 + k : 1), link), 2);
    return parse(&p);
}

/* Objects 0..k-1 are [next, next], so the 60000-byte data at k is reached 2^k times. */
static const char *data_chain(size_t k) {
    static plist p;
    static uint8_t data[4 + 60000] = {0x4F, 0x11, 0xEA, 0x60};
    size_t i;
    p.n = p.count = 0;
    for (i = 0; i < k; ++i) {
        uint8_t b[3] = {0xA2, 0, 0};
        b[1] = b[2] = (uint8_t)(i + 1);
        add(&p, b, 3);
    }
    add(&p, data, sizeof data);
    return parse(&p);
}

static void test_plist(void) {
    static plist p;
    size_t k;
    for (k = 0; k < 30; ++k) {
        uint8_t b[3] = {0xA2, 0, 0};
        b[1] = b[2] = (uint8_t)(k + 1);
        add(&p, b, 3);
    }
    add(&p, "\x10\x07", 2);
    CHECK(same(parse(&p), "property list expands to more values than it has bytes"));
    p.n = p.count = 0;
    add(&p, "\xA2\x01\x01", 3);
    add(&p, "\x10\x07", 2);
    CHECK(!parse(&p));
    CHECK(!plist_chain(100, 0));
    CHECK(same(plist_chain(101, 0), "property list nested too deeply"));
    CHECK(!plist_chain(50, 50));
    CHECK(!data_chain(10));
    CHECK(same(data_chain(11), "property list strings and data expand past 64 times its size plus 64 MiB"));
    p.n = p.count = 0;
    add(&p, "\xD2\x01\x02\x03\x04", 5);
    add_text(&p, "a");
    add_text(&p, "a");
    add(&p, "\x10\x01", 2);
    add(&p, "\x10\x02", 2);
    CHECK(same(parse(&p), "property list dictionary repeats a key"));
    p.n = p.count = 0;
    add(&p, "\xD2\x01\x02\x03\x04", 5);
    add_text(&p, "a");
    add_text(&p, "b");
    add(&p, "\x10\x01", 2);
    add(&p, "\x10\x02", 2);
    CHECK(!parse(&p));
    p.n = p.count = 0;
    add(&p, "\x51\x80", 2);
    CHECK(same(parse(&p), "property list ASCII string holds a byte above 0x7F"));
    p.n = p.count = 0;
    add(&p, "\x51\x41", 2);
    CHECK(!parse(&p));
    CHECK(same(plist_chain(50, 51), "property list nested too deeply"));
}

static char *repeat(char *out, const char *s, size_t times, const char *end) {
    size_t i, n = strlen(s);
    for (i = 0; i < times; ++i) memcpy(out + i * n, s, n);
    strcpy(out + times * n, end);
    return out;
}

static const char *cbor(const char *s, size_t times, const char *end) {
    char b[1024];
    vmax_arena *a = vmax_arena_new();
    vmax_value v;
    const char *error;
    repeat(b, s, times, end);
    error = vmax_cbor_decode((const uint8_t *)b, strlen(b), a, &v);
    vmax_owner_free(a);
    return error;
}

static void test_cbor(void) {
    vmax_ctx c = {0, 0, 0, UINT64_MAX, NULL};
    vmax_snapshot snaps[2];
    vmax_rec smsk;
    CHECK(!cbor("\x81", 100, "\x01"));
    CHECK(cbor("\x81", 101, "\x01"));
    CHECK(!cbor("\xC1", 100, "\x01"));
    CHECK(cbor("\xC1", 101, "\x01"));
    CHECK(!cbor("\x81", 99, "\x5F\x41\x61\xFF"));
    CHECK(cbor("\x81", 100, "\x5F\x41\x61\xFF"));
    CHECK(!cbor("\xA2\x81\x01\x01\xA1\x01\x01", 1, "\x02"));
    c.a = vmax_arena_new();
    c.budget = VMAX_BUDGET;
    memset(snaps, 0, sizeof snaps);
    CHECK(!vmax_read_extensions(&c, (const uint8_t *)"\xA1\xF9\x3C\x00\xA0", 5, snaps, 2) && snaps[1].extras);
    memset(snaps, 0, sizeof snaps);
    CHECK(vmax_read_extensions(&c, (const uint8_t *)"\xA1\xF9\x3E\x00\xA0", 5, snaps, 2));
    CHECK(vmax_read_extensions(&c, (const uint8_t *)"\xA1\x61\x61\xA0", 4, snaps, 2));
    CHECK(vmax_read_extensions(&c, (const uint8_t *)"\xA1\x81\x00\xA0", 4, snaps, 2));
    CHECK(vmax_read_extensions(&c, (const uint8_t *)"\xA1\xF5\xA0", 3, snaps, 2));
    memset(&smsk, 0, sizeof smsk);
    smsk.p = (const uint8_t *)"\xA1\x01\x82\x40\xF6";
    smsk.n = 5;
    CHECK(!vmax_read_masks(&c, &smsk, 0, snaps, 2) && snaps[1].mask[0] == VMAX_MASK_EMPTY);
    smsk.p = (const uint8_t *)"\xA1\xF9\x3C\x00\x82\x40\xF6";
    smsk.n = 7;
    CHECK(vmax_read_masks(&c, &smsk, 0, snaps, 2));
    smsk.p = (const uint8_t *)"\xA1\xA0\x82\x40\xF6";
    smsk.n = 5;
    CHECK(vmax_read_masks(&c, &smsk, 0, snaps, 2));
    vmax_owner_free(c.a);
}

static size_t compact_record(uint8_t *out, unsigned type, unsigned codec, unsigned more, uint32_t raw, const char *s,
                             size_t n) {
    vmax_record r;
    r.kind = VMAX_HISTORY;
    r.type = type;
    r.codec = codec;
    r.more = more;
    r.decoded_size = raw;
    r.stored = (const uint8_t *)s;
    r.size = n;
    return vmax_write_record(out, 64, &r);
}

static size_t vxc_record(uint8_t *out, const char *type, uint32_t flags, uint64_t raw, const char *s, size_t n) {
    size_t pad = (8 - n % 8) % 8;
    memcpy(out, type, 4);
    put_le(out + 4, flags, 4);
    put_le(out + 8, n, 8);
    put_le(out + 16, raw, 8);
    put_le(out + 24, vmax_crc32c((const uint8_t *)s, n, 0), 4);
    put_le(out + 28, 0, 4);
    memcpy(out + 32, s, n);
    memset(out + 32 + n, 0, pad);
    return 32 + n + pad;
}

static const char *object(const uint8_t *b, size_t n, unsigned kind) {
    vmax_object o;
    const char *error = vmax_object_read(b, n, kind, &o);
    vmax_object_free(&o);
    return error;
}

static const char *history(const uint8_t *b, size_t n) { return object(b, n, VMAX_HISTORY); }

static size_t vxc_header(uint8_t *b, const char *kind, uint32_t count) {
    memset(b, 0, 32);
    memcpy(b, "VXC\032", 4);
    memcpy(b + 8, kind, 4);
    put_le(b + 24, count, 4);
    put_le(b + 28, vmax_crc32c(b, 28, 0), 4);
    return 32;
}

/* An implicit-length META stream must end where its record ends. */
static void test_metadata_stream(void) {
    uint8_t b[64];
    vmax_record r;
    memset(&r, 0, sizeof r);
    r.kind = VMAX_CONTENTS;
    r.type = VMAX_META;
    r.codec = VMAX_LZFSE;
    r.stored = (const uint8_t *)"bvx-\0\0\0\0bvx$X";
    r.size = 13;
    memcpy(b, "VXC\032", 4);
    CHECK(same(object(b, 4 + vmax_write_record(b + 4, 60, &r), VMAX_CONTENTS), "metadata stream length"));
    r.size = 12;
    CHECK(!same(object(b, 4 + vmax_write_record(b + 4, 60, &r), VMAX_CONTENTS), "metadata stream length"));
}

/* An index with no snapshots and one SDAT run whose stored bytes are not a valid stream. */
static void test_runs(void) {
    uint8_t b[256];
    size_t n;
    memcpy(b, "VXC\032", 4);
    n = 4 + compact_record(b + 4, VMAX_SIDX, VMAX_RAW, 1, 4, "\0\0\0\0", 4);
    CHECK(same(history(b, n + compact_record(b + n, VMAX_SDAT, VMAX_LZ4, 0, 2u << 20, "garbage!", 8)),
               "invalid snapshot run length"));
    CHECK(same(history(b, n + compact_record(b + n, VMAX_SDAT, VMAX_LZFSE, 0, 100, "garbage!", 8)),
               "unreferenced snapshot payload"));
    CHECK(same(history(b, n + compact_record(b + n, VMAX_SIDX, VMAX_LZ4, 0, 4, "garbage!", 8)), "duplicate record"));
    CHECK(same(history(b, n + compact_record(b + n, VMAX_MASK, VMAX_LZ4, 0, 1025, "garbage!", 8)),
               "layer mask record larger than its snapshots need"));
    CHECK(history(b, n + compact_record(b + n, VMAX_MASK, VMAX_LZ4, 0, 1024, "garbage!", 8)) &&
          !same(history(b, n + compact_record(b + n, VMAX_MASK, VMAX_LZ4, 0, 1024, "garbage!", 8)),
                "layer mask record larger than its snapshots need"));
    n = vxc_header(b, "OBJC", 1);
    CHECK(same(object(b, n + vxc_record(b + n, "META", 2 | VMAX_LZ4 << 8, (1u << 30) + 1, "garbage!", 8), VMAX_CONTENTS),
               "records inflate past 1 GiB"));
    n = vxc_header(b, "OSNP", 2);
    n += vxc_record(b + n, "SIDX", 0, 4, "\0\0\0\0", 4);
    CHECK(!history(b, n + vxc_record(b + n, "ABCD", 2 | VMAX_LZ4 << 8, 1000, "garbage!", 8)));
    CHECK(same(history(b, n + vxc_record(b + n, "SDAT", 2 | VMAX_LZ4 << 8, 2u << 20, "garbage!", 8)),
               "invalid snapshot run length"));
    CHECK(same(history(b, n + vxc_record(b + n, "SDAT", 2 | VMAX_LZFSE << 8, 100, "garbage!", 8)),
               "unreferenced snapshot payload"));
    memcpy(b, "VXC\032", 4);
    CHECK(same(history(b, 4 + compact_record(b + 4, VMAX_SIDX, VMAX_RAW, 0, 0, "\1\0\0\0" "0123456789012345678901234\0", 30)),
               "malformed snapshot descriptor count"));
}

/* An LZ4 SIDX whose count needs more snapshot memory than the budget, though it has the 35 bytes each needs. */
static void test_snapshot_budget(void) {
    size_t count = VMAX_BUDGET / sizeof(vmax_snapshot) + 1, raw = 4 + 35 * count, extra = raw - 24, n = 0;
    uint8_t *lz4 = (uint8_t *)malloc(extra / 255 + 16), *b = (uint8_t *)malloc(extra / 255 + 64);
    vmax_record r;
    lz4[n++] = 0x5F;
    put_le(lz4 + n, count, 4);
    n += 4;
    lz4[n++] = 0;
    lz4[n++] = 1;
    lz4[n++] = 0;
    memset(lz4 + n, 0xFF, extra / 255);
    n += extra / 255;
    lz4[n++] = (uint8_t)(extra % 255);
    lz4[n++] = 0;
    memset(&r, 0, sizeof r);
    r.kind = VMAX_HISTORY;
    r.type = VMAX_SIDX;
    r.codec = VMAX_LZ4;
    r.decoded_size = (uint32_t)raw;
    r.stored = lz4;
    r.size = n;
    memcpy(b, "VXC\032", 4);
    CHECK(same(history(b, 4 + vmax_write_record(b + 4, extra / 255 + 60, &r)), "decoded size exceeds the reader's budget"));
    free(lz4);
    free(b);
}

/* In the conversion extension a plist integer is NSNumber.int64Value: a 16-byte one wraps its low 64 bits to signed
 * (V1Values.swift). 2^64 - 1 is -1, 2^63 is -2^63. */
static void test_wide_integers(void) {
    static plist p;
    static const char *const ints[3] = {"\x14\0\0\0\0\0\0\0\0\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF",
                                        "\x14\0\0\0\0\0\0\0\0\x80\0\0\0\0\0\0\0",
                                        "\x14\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\x07"};
    static const int type[3] = {VMAX_NEGATIVE, VMAX_NEGATIVE, VMAX_UNSIGNED};
    static const uint64_t value[3] = {0, INT64_MAX, 7};
    vmax_arena *a = vmax_arena_new();
    vmax_value *root, out;
    int i;
    for (i = 0; i < 3; ++i) {
        p.n = p.count = 0;
        add(&p, ints[i], 17);
        finish(&p);
        CHECK(!vmax_bplist_parse(p.b, p.n, a, &root) && !vmax_plist_cbor(a, root, &out, 0));
        CHECK(out.type == type[i] && out.u == value[i]);
    }
    vmax_owner_free(a);
}

/* A plist date is not a number: an id field falls back to its default, a stats integer is an error
 * (V1Snapshot.swift, V1SnapshotStats.swift). */
static void test_dates(void) {
    static plist p;
    vmax_arena *a = vmax_arena_new();
    vmax_value *date;
    int64_t out;
    p.n = p.count = 0;
    add(&p, "\x33\x41\xC0\0\0\0\0\0\0", 9);
    finish(&p);
    CHECK(!vmax_bplist_parse(p.b, p.n, a, &date) && date->type == VMAX_DATE);
    CHECK(vmax_number_or(date, 0) == 0 && vmax_number_or(date, -1) == -1);
    CHECK(same(vmax_stats_int(date, &out), "invalid snapshot statistic integer"));
    vmax_owner_free(a);
}

/* NSNumber.intValue for a real: truncate toward zero, saturate, NaN is 0. */
static void test_int_value(void) {
    double inf = 1e308, in[7];
    int64_t expected[7] = {INT64_MAX, INT64_MIN, INT64_MAX, INT64_MIN, 2, -2, 0}, out;
    vmax_value v;
    int i;
    inf *= 10;
    in[0] = 1e19, in[1] = -1e19, in[2] = inf, in[3] = -inf, in[4] = 2.9, in[5] = -2.9, in[6] = inf - inf;
    memset(&v, 0, sizeof v);
    v.type = VMAX_REAL;
    for (i = 0; i < 7; ++i) {
        v.d = in[i];
        CHECK(vmax_int_value(&v, &out) && out == expected[i]);
    }
}

static uint32_t crc32c_bitwise(const uint8_t *p, size_t n, uint32_t seed) {
    uint32_t v = ~seed;
    unsigned i;
    while (n--)
        for (v ^= *p++, i = 0; i < 8; ++i) v = (v >> 1) ^ ((0u - (v & 1u)) & UINT32_C(0x82f63b78));
    return ~v;
}

/* vmax_crc32c, with or without CRC instructions, and the slicing-by-8 fallback agree with a bitwise CRC-32C at every
 * length and alignment. */
static void test_crc32c(void) {
    static uint8_t b[1108];
    uint32_t x = 1, seed, want;
    size_t n, k, wrong = 0;
    for (n = 0; n < sizeof b; ++n) b[n] = (uint8_t)((x = x * 1103515245u + 12345u) >> 24);
    CHECK(vmax_crc32c((const uint8_t *)"123456789", 9, 0) == UINT32_C(0xe3069283));
    CHECK(vmax_crc32c_portable((const uint8_t *)"123456789", 9, 0) == UINT32_C(0xe3069283));
    for (n = 0; n <= 1100; ++n)
        for (k = 0; k < 8; ++k) {
            seed = (x = x * 1103515245u + 12345u) | 1u;
            want = crc32c_bitwise(b + k, n, seed);
            wrong += vmax_crc32c(b + k, n, seed) != want || vmax_crc32c_portable(b + k, n, seed) != want;
        }
    CHECK(!wrong);
}

/* A bvx2 block must decode to exactly the raw size in its header. Run from the repository root. */
static void test_lzfse_block_size(void) {
    uint8_t *data;
    size_t n;
    uint32_t raw, k;
    CHECK(!vmax_read_file("interop/vectors/contents-metadata.original.vmaxb", &data, &n) && n > 8);
    if (n <= 8) return;
    CHECK(!memcmp(data, "bvx2", 4));
    raw = (uint32_t)vmax_le32(data + 4);
    for (k = 0; k < 3; ++k) {
        vmax_buf b = {0, 0, 0};
        put_le(data + 4, raw - 1 + k, 4);
        CHECK(!vmax_lzfse(data, n, &b, VMAX_BUDGET) == (k == 1));
        free(b.p);
    }
    free(data);
}

/* Stored zip entries without the UTF-8 name flag; size declares a different uncompressed size, crc_flip damages the
 * checksum, length gives the data's length when it holds zero bytes. */
typedef struct { const char *name, *data; uint32_t size, crc_flip; unsigned method; size_t length; } entry;

static size_t zip(const entry *e, int count, uint8_t *z) {
    size_t at = 0, cd, offset[4];
    int i;
    for (i = 0; i < count; ++i) {
        size_t name = strlen(e[i].name), n = e[i].length ? e[i].length : strlen(e[i].data);
        offset[i] = at;
        memset(z + at, 0, 30);
        put_le(z + at, 0x04034b50, 4);
        put_le(z + at + 4, 20, 2);
        put_le(z + at + 8, e[i].method, 2);
        put_le(z + at + 14, vmax_crc32((const uint8_t *)e[i].data, n, 0) ^ e[i].crc_flip, 4);
        put_le(z + at + 18, n, 4);
        put_le(z + at + 22, e[i].size ? e[i].size : n, 4);
        put_le(z + at + 26, name, 2);
        memcpy(z + at + 30, e[i].name, name);
        memcpy(z + at + 30 + name, e[i].data, n);
        at += 30 + name + n;
    }
    cd = at;
    for (i = 0; i < count; ++i) {
        size_t name = strlen(e[i].name);
        memset(z + at, 0, 46);
        put_le(z + at, 0x02014b50, 4);
        put_le(z + at + 4, 20, 2);
        put_le(z + at + 6, 20, 2);
        memcpy(z + at + 10, z + offset[i] + 8, 22);
        put_le(z + at + 42, offset[i], 4);
        memcpy(z + at + 46, e[i].name, name);
        at += 46 + name;
    }
    memset(z + at, 0, 22);
    put_le(z + at, 0x06054b50, 4);
    put_le(z + at + 8, (uint64_t)count, 2);
    put_le(z + at + 10, (uint64_t)count, 2);
    put_le(z + at + 12, at - cd, 4);
    put_le(z + at + 16, cd, 4);
    return at + 22;
}

static const char *scene(const entry *e, int count, vmax_scene *s) {
    static uint8_t z[8192];
    return vmax_scene_read_zip(z, zip(e, count, z), s);
}

/* The central directory starts at the end record's offset, holds its entry count and ends where it starts. */
static void test_central_directory(void) {
    static uint8_t z[8192];
    entry e[2] = {{"scene.json", "{\"v\":1,\"objects\":[]}", 0, 0, 0, 0}, {"a.vmaxb", "x", 0, 0, 0, 0}};
    vmax_scene s;
    size_t n = zip(e, 2, z);
    CHECK(!vmax_scene_read_zip(z, n, &s));
    vmax_scene_free(&s);
    z[n - 12] = 3;
    CHECK(same(vmax_scene_read_zip(z, n, &s), "truncated zip central directory"));
    z[n - 12] = 1;
    CHECK(same(vmax_scene_read_zip(z, n, &s), "zip central directory holds more than its entry count"));
    z[n - 12] = 2;
    ++z[n - 10];
    CHECK(same(vmax_scene_read_zip(z, n, &s), "zip central directory does not end at its end record"));
    --z[n - 10];
    memmove(z + 4, z, n);
    CHECK(same(vmax_scene_read_zip(z, n + 4, &s), "zip central directory does not end at its end record"));
}

/* Charged before inflating: an LZ4 META declaring 600 MiB, then a SIDX. Two such files pass the scene's 1 GiB. */
static void test_scene_budget(void) {
    static uint8_t data[128];
    static const char one[] = "{\"v\":1,\"objects\":[{\"id\":\"a\",\"data\":\"a.vmaxb\"},{\"id\":\"b\",\"data\":\"a.vmaxb\"}]}";
    static const char two[] = "{\"v\":1,\"objects\":[{\"id\":\"a\",\"data\":\"a.vmaxb\"},{\"id\":\"b\",\"data\":\"b.vmaxb\"}]}";
    entry e[3] = {{"scene.json", one, 0, 0, 0, 0}, {"a.vmaxb", NULL, 0, 0, 0, 0}, {"b.vmaxb", NULL, 0, 0, 0, 0}};
    vmax_record r;
    vmax_scene s;
    size_t n = 4;
    memcpy(data, "VXC\032", 4);
    memset(&r, 0, sizeof r);
    r.kind = VMAX_CONTENTS;
    r.type = VMAX_META;
    r.codec = VMAX_LZ4;
    r.more = 1;
    r.decoded_size = 600u << 20;
    r.stored = (const uint8_t *)"garbage!";
    r.size = 8;
    n += vmax_write_record(data + n, sizeof data - n, &r);
    r.type = VMAX_SIDX;
    r.codec = VMAX_RAW;
    r.more = 0;
    r.decoded_size = 0;
    r.stored = (const uint8_t *)"\0\0\0\0";
    r.size = 4;
    n += vmax_write_record(data + n, sizeof data - n, &r);
    e[1].data = e[2].data = (const char *)data;
    e[1].length = e[2].length = n;
    CHECK(!scene(e, 3, &s) && s.object_count == 2 && s.objects[0].contents_state == VMAX_CONTENTS_ERROR &&
          s.objects[1].contents_state == VMAX_CONTENTS_ERROR);
    vmax_scene_free(&s);
    e[0].data = two;
    CHECK(same(scene(e, 3, &s), "scene data inflates past 1 GiB"));
    CHECK(!same(object(data, n, VMAX_CONTENTS), "scene data inflates past 1 GiB"));
}

static int scene_ok(const char *json) {
    entry e[1] = {{"scene.json", NULL, 0, 0, 0, 0}};
    vmax_scene s;
    const char *error;
    e[0].data = json;
    error = scene(e, 1, &s);
    vmax_scene_free(&s);
    return !error;
}

static char *deep(char *out, const char *head, size_t depth, const char *tail) {
    char open[256], close[256];
    snprintf(out, 1024, "%s%s%s%s", head, repeat(open, "[", depth, ""), repeat(close, "]", depth, ""), tail);
    return out;
}

static void test_scenes(void) {
    char json[1024];
    entry e[3] = {{"scene.json", "{\"v\":1,\"objects\":[]}", 0, 0, 0, 0}, {"junk.bin", "junk", 0, 1, 0, 0},
                  {"a.vmaxb", "x", 0, 0, 0, 0}};
    vmax_scene s;
    CHECK(!scene(e, 2, &s));
    vmax_scene_free(&s);
    e[0].data = "{\"v\":1,\"objects\":[{\"id\":\"a\",\"data\":\"a.vmaxb\"}]}";
    CHECK(!scene(e, 3, &s) && s.objects[0].contents_state == VMAX_CONTENTS_ERROR);
    vmax_scene_free(&s);
    e[2].crc_flip = 1;
    CHECK(scene(e, 3, &s));
    e[2].crc_flip = 0;
    e[2].method = 8;
    e[2].size = 0x7fffffff;
    CHECK(scene(e, 3, &s) == vmax_too_large);

    CHECK(scene_ok(deep(json, "{\"v\":1,\"objects\":[],\"x\":", 100, "}")));
    CHECK(!scene_ok(deep(json, "{\"v\":1,\"objects\":[],\"x\":", 101, "}")));
    e[0].data = "{\"v\":1,\"objects\":[]}";
    e[1].name = "animations.vmaxa";
    e[1].crc_flip = 0;
    e[1].data = deep(json, "{\"x\":", 101, "}");
    CHECK(!scene(e, 2, &s) && s.animation_error);
    vmax_scene_free(&s);
    e[1].data = deep(json, "{\"x\":", 100, "}");
    CHECK(!scene(e, 2, &s) && !s.animation_error && s.animation);
    vmax_scene_free(&s);
    e[1].crc_flip = 1;
    CHECK(!scene(e, 2, &s) && s.animation_error);
    vmax_scene_free(&s);
    e[1].crc_flip = 0;
    e[1].data = "{\"x\":1e400}";
    CHECK(!scene(e, 2, &s) && s.animation_error);
    vmax_scene_free(&s);
    e[1].data = "{\"x\":1e308}";
    CHECK(!scene(e, 2, &s) && !s.animation_error);
    vmax_scene_free(&s);

    CHECK(scene_ok("{\"v\":2,\"objects\":[\"a\",{}]}"));
    CHECK(!scene_ok("{\"v\":2,\"objects\":[\"a\",{},\"b\"]}"));
    CHECK(!scene_ok("{\"v\":2,\"objects\":[\"a\",{},{}]}"));
    CHECK(!scene_ok("{\"v\":1,\"objects\":[{}]}"));
    CHECK(!scene_ok("{\"v\":1,\"objects\":[3]}"));
    CHECK(!scene_ok("{\"v\":1,\"objects\":[],\"groups\":{}}"));
    CHECK(!scene_ok("{\"v\":1,\"objects\":[],\"groups\":[{\"id\":1}]}"));
    CHECK(!scene_ok("{\"v\":\"1\",\"objects\":[]}"));
    CHECK(!scene_ok("{\"v\":9223372036854775808,\"objects\":[]}"));
    CHECK(scene_ok("{\"v\":-9223372036854775808,\"objects\":[]}"));
    CHECK(!scene_ok("[]"));
    CHECK(scene_ok("{\"v\":1,\"objects\":[{\"id\":\"a\",\"materials\":5,\"data\":7}]}"));

    CHECK(scene_ok("{\"v\":1,\"objects\":[],\"x\":[1e308,-1e308,1e-400]}"));
    CHECK(!scene_ok("{\"v\":1,\"objects\":[],\"x\":1e400}"));
    CHECK(!scene_ok("{\"v\":1,\"objects\":[],\"x\":-1e400}"));
    CHECK(!scene_ok("{\"v\":1,\"objects\":[],\"x\":NaN}"));
    CHECK(!scene_ok("{\"v\":1,\"objects\":[],\"x\":-Infinity}"));
    strcpy(json, "{\"v\":1,\"objects\":[],\"x\":");
    repeat(json + strlen(json), "1", 300, "}");
    CHECK(scene_ok(json));
    strcpy(json, "{\"v\":1,\"objects\":[],\"x\":");
    repeat(json + strlen(json), "1", 400, "}");
    CHECK(!scene_ok(json));
}

/* A stream with no declared size stops at the scene budget left, which it then spends: 1 GiB + 1, not
 * 1 GiB - 16 plus the stream's size. Run from the repository root. */
static void test_unsized_budget(void) {
    static const char json[] = "{\"data\":\"contents-many.original.vmaxb\"}";
    vmax_ctx c = {0, VMAX_BUDGET, VMAX_BUDGET - 16, VMAX_BUDGET, NULL};
    vmax_source src;
    vmax_scene_object o;
    vmax_value *root;
    void *owner = NULL;
    memset(&src, 0, sizeof src);
    memset(&o, 0, sizeof o);
    src.dir = "interop/vectors";
    c.a = vmax_arena_new();
    CHECK(!vmax_json_read((const uint8_t *)json, strlen(json), &root, &owner));
    o.json = root;
    CHECK(same(vmax_scene_contents(&c, &src, &o), "scene data inflates past 1 GiB"));
    CHECK(o.contents_state == VMAX_CONTENTS_ERROR && c.inflated == (uint64_t)VMAX_BUDGET + 1);
    vmax_object_free(&o.contents);
    vmax_owner_free(owner);
    vmax_owner_free(c.a);
}

/* A declared record size past the scene budget left fails the object before anything inflates. */
static void test_declared_budget(void) {
    static const char json[] = "{\"data\":\"contents-many.compact.vmaxb\"}";
    vmax_ctx c = {0, VMAX_BUDGET, VMAX_BUDGET - 16, VMAX_BUDGET, NULL};
    vmax_source src;
    vmax_scene_object o;
    vmax_value *root;
    void *owner = NULL;
    memset(&src, 0, sizeof src);
    memset(&o, 0, sizeof o);
    src.dir = "interop/vectors";
    c.a = vmax_arena_new();
    CHECK(!vmax_json_read((const uint8_t *)json, strlen(json), &root, &owner));
    o.json = root;
    CHECK(same(vmax_scene_contents(&c, &src, &o), "scene data inflates past 1 GiB"));
    CHECK(o.contents_state == VMAX_CONTENTS_ERROR && same(o.contents_error, "scene data inflates past 1 GiB"));
    vmax_object_free(&o.contents);
    vmax_owner_free(owner);
    vmax_owner_free(c.a);
}

/* vmax_object_read_owned reads like vmax_object_read and frees the buffer on every error. */
static void test_owned(void) {
    uint8_t *data = NULL, *copy;
    size_t n = 0;
    vmax_object a, b;
    char *x = NULL, *y = NULL;
    CHECK(!vmax_read_file("interop/vectors/contents-many.compact.vmaxb", &data, &n) && n > 1);
    if (!data || n < 2) return;
    CHECK(!vmax_object_read(data, n, VMAX_CONTENTS, &a));
    copy = (uint8_t *)malloc(n);
    memcpy(copy, data, n);
    CHECK(!vmax_object_read_owned(copy, n, VMAX_CONTENTS, &b));
    CHECK(!vmax_object_summary(&a, &x, NULL) && !vmax_object_summary(&b, &y, NULL) && x && y && !strcmp(x, y));
    free(x);
    free(y);
    vmax_object_free(&a);
    vmax_object_free(&b);
    copy = (uint8_t *)malloc(n);
    memcpy(copy, data, n);
    CHECK(same(vmax_object_read_owned(copy, n, 99, &b), "unknown object kind"));
    copy = (uint8_t *)malloc(n);
    memcpy(copy, data, n);
    CHECK(vmax_object_read_owned(copy, n - 1, VMAX_CONTENTS, &b) != NULL);
    CHECK(vmax_object_read_owned(NULL, 0, VMAX_CONTENTS, &b) != NULL);
    free(data);
}

/* Objects naming one file share its decode; entry names without the UTF-8 flag are CP437. */
static void test_shared_files(void) {
    static plist p;
    static uint8_t contents[256];
    entry e[4] = {{"scene.json",
                   "{\"v\":1,\"objects\":[{\"id\":\"a\",\"data\":\"c.vmaxb\"},{\"id\":\"b\",\"data\":\"c.vmaxb\"},"
                   "{\"id\":\"c\",\"data\":\"Caf\xC3\xA9.vmaxb\"},{\"id\":\"d\",\"data\":\"Bad\xC3\xA9.vmaxb\"},"
                   "{\"id\":\"e\",\"data\":\"Bad\xE2\x94\x9C\xE2\x8C\x90.vmaxb\"}]}",
                   0, 0, 0, 0},
                  {"c.vmaxb", NULL, 0, 0, 0, 0},
                  {"Caf\x82.vmaxb", "x", 0, 0, 0, 0},
                  {"Bad\xC3\xA9.vmaxb", "x", 0, 0, 0, 0}};
    static const char empty[] = "contents 0 e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    vmax_record r;
    vmax_scene s;
    char *text = NULL, line[128];
    p.n = p.count = 0;
    add(&p, "\xD1\x01\x02", 3);
    add_text(&p, "v");
    add(&p, "\x10\x04", 2);
    finish(&p);
    memset(&r, 0, sizeof r);
    r.kind = VMAX_CONTENTS;
    r.type = VMAX_META;
    r.stored = p.b;
    r.size = p.n;
    memcpy(contents, "VXC\032", 4);
    e[1].data = (const char *)contents;
    e[1].length = 4 + vmax_write_record(contents + 4, sizeof contents - 4, &r);
    CHECK(!scene(e, 4, &s) && s.object_count == 5);
    if (s.object_count == 5) {
        CHECK(s.objects[0].contents_state == VMAX_CONTENTS_VOXELS && s.objects[1].contents_state == VMAX_CONTENTS_VOXELS);
        CHECK(s.objects[0].contents.metadata && s.objects[1].contents.metadata == s.objects[0].contents.metadata);
        CHECK(s.objects[2].contents_state == VMAX_CONTENTS_ERROR);
        CHECK(s.objects[3].contents_state == VMAX_CONTENTS_MISSING);
        CHECK(s.objects[4].contents_state == VMAX_CONTENTS_ERROR);
        CHECK(!vmax_scene_summary(&s, &text, NULL));
        snprintf(line, sizeof line, "object 0 %s\n", empty);
        CHECK(text && strstr(text, line));
        snprintf(line, sizeof line, "object 1 %s\n", empty);
        CHECK(text && strstr(text, line));
        free(text);
    }
    vmax_scene_free(&s);
}

/* In a directory scene a FIFO or a link to a device is not a regular file, so it is missing. */
static void test_special_files(void) {
#if defined(__unix__) || defined(__APPLE__)
    static const char *const names[3] = {"scene.json", "pipe", "zero"};
    const char *tmp = getenv("TMPDIR");
    char dir[512], path[600];
    FILE *f;
    vmax_scene s;
    int i;
    snprintf(dir, sizeof dir, "%s/vmax-reader-%ld", tmp && *tmp ? tmp : "/tmp", (long)getpid());
    if (mkdir(dir, 0700)) {
        CHECK(!"mkdir");
        return;
    }
    snprintf(path, sizeof path, "%s/scene.json", dir);
    if ((f = fopen(path, "w"))) {
        fputs("{\"v\":1,\"objects\":[{\"id\":\"a\",\"data\":\"pipe\"},{\"id\":\"b\",\"data\":\"zero\"}]}", f);
        fclose(f);
    }
    snprintf(path, sizeof path, "%s/pipe", dir);
    CHECK(!mkfifo(path, 0600));
    snprintf(path, sizeof path, "%s/zero", dir);
    CHECK(!symlink("/dev/zero", path));
    CHECK(!vmax_scene_open(dir, &s) && s.object_count == 2);
    if (s.object_count == 2)
        CHECK(s.objects[0].contents_state == VMAX_CONTENTS_MISSING && s.objects[1].contents_state == VMAX_CONTENTS_MISSING);
    vmax_scene_free(&s);
    for (i = 0; i < 3; ++i) {
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
#endif
}

/* An original object whose one snapshot entry has an empty st and the id {c: chunk}, no c when chunk < 0. The
 * contents root also holds a: 0.0, b: -0.0, c: -0.0 (4 bytes), d: 0.0 (4 bytes) and e: NaN. */
static const char *original(int chunk, int contents, vmax_object *o) {
    static const char *const stats[] = {"count", "scount", "min", "max", "smin", "smax", "extent"};
    static plist p;
    uint8_t b[16];
    size_t e, i;
    p.n = p.count = 0;
    if (contents) {
        add(&p, "\xD7\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0A\x0B\x0C\x0D\x0E", 15);
        add_text(&p, "v");
        add_text(&p, "snapshots");
        add_text(&p, "a");
        add_text(&p, "b");
        add_text(&p, "c");
        add_text(&p, "d");
        add_text(&p, "e");
        add(&p, "\x10\x04", 2);
        add(&p, "\xA1\x0F", 2);
        add_real(&p, 0, 8);
        add_real(&p, UINT64_C(1) << 63, 8);
        add_real(&p, UINT64_C(1) << 31, 4);
        add_real(&p, 0, 4);
        add_real(&p, UINT64_C(0x7ff8000000000000), 8);
    } else add(&p, "\xA1\x01", 2);
    e = p.count;
    b[0] = 0xD1, b[1] = (uint8_t)(e + 1), b[2] = (uint8_t)(e + 2);
    add(&p, b, 3);
    add_text(&p, "s");
    b[0] = 0xD2, b[1] = (uint8_t)(e + 3), b[2] = (uint8_t)(e + 4), b[3] = (uint8_t)(e + 5), b[4] = (uint8_t)(e + 6);
    add(&p, b, 5);
    add_text(&p, "id");
    add_text(&p, "st");
    b[0] = chunk < 0 ? 0xD0 : 0xD1, b[1] = (uint8_t)(e + 7), b[2] = (uint8_t)(e + 8);
    add(&p, b, chunk < 0 ? 1 : 3);
    b[0] = 0xD7;
    for (i = 0; i < 7; ++i) b[1 + i] = (uint8_t)(e + 9 + i);
    for (i = 0; i < 7; ++i) b[8 + i] = (uint8_t)(e + (i < 2 ? 16 : i < 6 ? 17 : 18));
    add(&p, b, 15);
    add_text(&p, "c");
    b[0] = 0x11, b[1] = (uint8_t)(chunk >> 8), b[2] = (uint8_t)chunk;
    add(&p, b, 3);
    for (i = 0; i < 7; ++i) add_text(&p, stats[i]);
    add(&p, "\x10\x00", 2);
    b[0] = 0xA4, b[1] = b[2] = b[3] = b[4] = (uint8_t)(e + 16);
    add(&p, b, 5);
    b[0] = 0xD1, b[1] = (uint8_t)(e + 19), b[2] = (uint8_t)(e + 16);
    add(&p, b, 3);
    add_text(&p, "o");
    finish(&p);
    return vmax_object_read(p.b, p.n, contents ? VMAX_CONTENTS : VMAX_HISTORY, o);
}

static int negative(const vmax_value *v) {
    uint64_t bits;
    memcpy(&bits, &v->d, 8);
    return (int)(bits >> 63);
}

static void test_original(void) {
    vmax_object o;
    const vmax_value *m;
    CHECK(!original(4095, 0, &o) && o.snapshot_count == 1 && o.snapshots[0].chunk == 4095);
    vmax_object_free(&o);
    CHECK(same(original(4096, 0, &o), "snapshot chunk out of range"));
    vmax_object_free(&o);
    CHECK(same(original(-1, 0, &o), "snapshot chunk out of range"));
    vmax_object_free(&o);
    CHECK(!original(0, 1, &o) && (m = o.metadata) != NULL);
    if (o.metadata) {
        CHECK(!negative(vmax_dict_get(m, "a")) && !negative(vmax_dict_get(m, "b")));
        CHECK(negative(vmax_dict_get(m, "c")) && negative(vmax_dict_get(m, "d")));
        CHECK(vmax_dict_get(m, "e")->d != vmax_dict_get(m, "e")->d);
        CHECK(vmax_is(vmax_dict_get(m, "snapshots"), VMAX_ARRAY) && !vmax_dict_get(m, "snapshots")->n);
    }
    vmax_object_free(&o);
}

int main(void) {
    test_plist();
    test_cbor();
    test_runs();
    test_snapshot_budget();
    test_wide_integers();
    test_int_value();
    test_dates();
    test_metadata_stream();
    test_lzfse_block_size();
    test_crc32c();
    test_scenes();
    test_central_directory();
    test_scene_budget();
    test_unsized_budget();
    test_declared_budget();
    test_shared_files();
    test_special_files();
    test_original();
    test_owned();
    if (failures) return 1;
    printf("reader_test: all checks pass\n");
    return 0;
}
