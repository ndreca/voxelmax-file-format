/* Writer checks: refusals of the write API, and every allocation of a conversion failing in turn, which must end in an
 * error with nothing leaked and no output left, or in the same output.
 * writer_test SCENE_DIR TEMP_DIR FILE... (a FILE ending in .vmaxhvsb is a history, any other is contents) */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static long fail_at = -1, calls, live, forced, sweeps;

static void *test_malloc(size_t n) {
    void *p;
    if (calls++ == fail_at) return NULL;
    if ((p = malloc(n))) ++live;
    return p;
}

static void *test_calloc(size_t count, size_t n) {
    void *p;
    if (calls++ == fail_at) return NULL;
    if ((p = calloc(count, n))) ++live;
    return p;
}

static void *test_realloc(void *p, size_t n) {
    void *q;
    if (calls++ == fail_at) return NULL;
    if ((q = realloc(p, n)) && !p) ++live;
    return q;
}

static void test_free(void *p) {
    if (p) --live;
    free(p);
}

#define malloc test_malloc
#define calloc test_calloc
#define realloc test_realloc
#define free test_free
#define VMAX_IMPLEMENTATION
#include "vmax.h"

static int failures;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, fprintf(stderr, "writer_test.c:%d: %s\n", __LINE__, #x)))

static const char *write_one(const vmax_snapshot *s, size_t count, unsigned kind) {
    static const uint8_t meta[] = "bplist00\xd0\x08\0\0\0\0\0\0\x01\x01\0\0\0\0\0\0\0\x01\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\x09";
    uint8_t *out;
    size_t size;
    const char *error = kind == VMAX_HISTORY ? vmax_write_history(s, count, VMAX_COMPACT_FILE, &out, &size)
                                             : vmax_write_contents(meta, sizeof meta - 1, s, count, VMAX_COMPACT_FILE, &out, &size);
    if (!error) free(out);
    return error;
}

/* Two voxel runs with one CRC-32C stay apart, and extensions are checked one by one: a0 01 a1 then a0 would join
 * into a0 then a1 01 a0. */
static void test_shared_crc(void) {
    static uint8_t a[8] = {0, 0, 0, 0, 0xcc, 0x4b, 0x30, 0x0d}, b[8] = {1, 0, 0, 0, 0x74, 0xe1, 0x75, 0xd0};
    vmax_snapshot s[4];
    vmax_object o;
    uint8_t *out;
    size_t size, k;
    memset(s, 0, sizeof s);
    for (k = 0; k < 4; ++k) {
        s[k].voxels = VMAX_VOXELS_SPAN;
        s[k].count = 4;
        s[k].chunk = (int64_t)k;
        s[k].bytes = k % 2 ? b : a;
    }
    CHECK(!vmax_write_history(s, 4, VMAX_COMPACT_FILE, &out, &size));
    if (!vmax_object_read(out, size, VMAX_HISTORY, &o)) {
        CHECK(o.snapshot_count == 4);
        for (k = 0; k < 4 && k < o.snapshot_count; ++k) CHECK(!memcmp(o.snapshots[k].bytes, k % 2 ? b : a, 8));
        vmax_object_free(&o);
    } else
        CHECK(!"shared CRC history reads back");
    free(out);
    s[0].extras = (const uint8_t *)"\xa0\x01\xa1";
    s[0].extras_size = 3;
    s[1].extras = (const uint8_t *)"\xa0";
    s[1].extras_size = 1;
    CHECK(write_one(s, 2, VMAX_HISTORY));
    s[0].extras_size = 1;
    CHECK(!write_one(s, 2, VMAX_HISTORY));
}

/* 4096 full chunks sharing one run make an original file whose data, counted at each reference, passes the readers'
 * budget of 64 times the property list plus 64 MiB: refused up front, while compact stays fine. */
static void test_data_budget(void) {
    static uint8_t full[2 * VMAX_CHUNK_VOXELS];
    vmax_snapshot *s = (vmax_snapshot *)calloc(4096, sizeof *s);
    uint8_t *out;
    size_t size, k;
    if (!s) {
        CHECK(!"memory for the data budget test");
        return;
    }
    memset(full, 1, sizeof full);
    for (k = 0; k < 4096; ++k) {
        s[k].chunk = (int64_t)k;
        s[k].voxels = VMAX_VOXELS_SPAN;
        s[k].count = VMAX_CHUNK_VOXELS;
        s[k].bytes = full;
        s[k].stats.count = VMAX_CHUNK_VOXELS;
        s[k].stats.max[3] = VMAX_CHUNK_VOXELS - 1;
    }
    CHECK(!vmax_write_history(s, 4096, VMAX_COMPACT_FILE, &out, &size));
    free(out);
    CHECK(vmax_write_history(s, 4096, VMAX_ORIGINAL_FILE, &out, &size) && !out);
    CHECK(!vmax_write_history(s, 64, VMAX_ORIGINAL_FILE, &out, &size));
    free(out);
    free(s);
}

static void test_refusals(void) {
    static uint8_t voxels[4] = {1, 2, 3, 4}, mask[256];
    vmax_snapshot s;
    uint8_t *out;
    size_t size;
    memset(&s, 0, sizeof s);
    s.voxels = VMAX_VOXELS_SPAN;
    s.bytes = voxels;
    s.count = 2;
    s.stats.count = 2;
    s.stats.max[3] = 1;
    CHECK(!write_one(&s, 1, VMAX_HISTORY));
    CHECK(!write_one(&s, 1, VMAX_CONTENTS));
    CHECK(!vmax_write_history(&s, 1, VMAX_ORIGINAL_FILE, &out, &size) && size > 12);
    free(out);
    s.stats.max[3] = 2;
    CHECK(vmax_write_history(&s, 1, VMAX_ORIGINAL_FILE, &out, &size) && !out);
    s.stats.max[3] = 1;
    s.stats.count = 0;
    CHECK(vmax_write_history(&s, 1, VMAX_ORIGINAL_FILE, &out, &size) && !out);
    CHECK(vmax_write_history(&s, 1, VMAX_BINARY_PLIST, &out, &size) && !out);
    CHECK(!write_one(&s, 1, VMAX_HISTORY));
    s.stats.count = 1;
    CHECK(!vmax_write_history(&s, 1, VMAX_ORIGINAL_FILE, &out, &size));
    free(out);
    s.bytes = mask;
    s.stats.count = 0;
    CHECK(!vmax_write_history(&s, 1, VMAX_ORIGINAL_FILE, &out, &size));
    free(out);
    s.bytes = voxels;
    s.stats.count = 2;
    s.chunk = 4096;
    CHECK(write_one(&s, 1, VMAX_HISTORY));
    s.chunk = 0;
    s.type = 256;
    CHECK(write_one(&s, 1, VMAX_HISTORY));
    s.type = 0;
    s.session = (int64_t)INT32_MAX + 1;
    CHECK(write_one(&s, 1, VMAX_HISTORY));
    s.session = INT32_MIN;
    CHECK(!write_one(&s, 1, VMAX_HISTORY));
    s.first = VMAX_CHUNK_VOXELS - 1;
    CHECK(write_one(&s, 1, VMAX_HISTORY));
    s.first = 0;
    s.mask[0] = VMAX_MASK_PRESENT;
    CHECK(write_one(&s, 1, VMAX_HISTORY));
    s.mask_bytes[0] = mask;
    CHECK(!write_one(&s, 1, VMAX_HISTORY));
    s.extras = (const uint8_t *)"\x81\x01";
    s.extras_size = 2;
    CHECK(write_one(&s, 1, VMAX_HISTORY));
    s.extras = (const uint8_t *)"\xa1\x61\x78\x01\x00";
    s.extras_size = 5;
    CHECK(write_one(&s, 1, VMAX_HISTORY));
    s.extras_size = 4;
    CHECK(!write_one(&s, 1, VMAX_HISTORY));
    s.voxels = VMAX_VOXELS_EMPTY;
    s.first = VMAX_CHUNK_VOXELS + 1;
    CHECK(write_one(&s, 1, VMAX_HISTORY));
    s.first = VMAX_CHUNK_VOXELS;
    CHECK(!write_one(&s, 1, VMAX_HISTORY));
    CHECK(vmax_write_contents((const uint8_t *)"bplist00", 8, NULL, 0, VMAX_COMPACT_FILE, &out, &size));
    CHECK(vmax_write_contents((const uint8_t *)"{}", 2, NULL, 0, VMAX_COMPACT_FILE, &out, &size));
    CHECK(vmax_write_history(NULL, 1, VMAX_COMPACT_FILE, &out, &size));
    CHECK(vmax_write_history(NULL, 0, 4, &out, &size));
    CHECK(!vmax_write_history(NULL, 0, VMAX_COMPACT_FILE, &out, &size) && size == 9);
    free(out);
    test_shared_crc();
    test_data_budget();
    CHECK(live == 0);
}

static void sweep_file(const char *path) {
    unsigned kind = strlen(path) > 9 && !strcmp(path + strlen(path) - 9, ".vmaxhvsb") ? VMAX_HISTORY : VMAX_CONTENTS;
    unsigned output;
    uint8_t *data;
    size_t size;
    if (vmax_read_file(path, &data, &size)) {
        CHECK(!"cannot read a test file");
        return;
    }
    for (output = VMAX_ORIGINAL_FILE; output <= VMAX_BINARY_PLIST; ++output) {
        uint8_t *want, *out;
        size_t want_size, out_size;
        long total, k;
        const char *error;
        fail_at = -1;
        calls = 0;
        if ((error = vmax_convert_object(kind, output, data, size, &want, &want_size))) continue;
        total = calls;
        ++sweeps;
        for (k = 0; k < total; ++k) {
            fail_at = k;
            calls = 0;
            ++forced;
            out = (uint8_t *)1;
            if (vmax_convert_object(kind, output, data, size, &out, &out_size)) CHECK(!out);
            else {
                CHECK(out_size == want_size && !memcmp(out, want, want_size));
                free(out);
            }
            CHECK(live == 2);
        }
        fail_at = -1;
        free(want);
    }
    free(data);
    CHECK(live == 0);
}

static size_t entries(const char *dir) {
    DIR *d = opendir(dir);
    size_t n = 0;
    if (!d) return 0;
    while (readdir(d)) ++n;
    closedir(d);
    return n;
}

static void sweep_scene(const char *scene, const char *temp) {
    char out[4096];
    unsigned output;
    struct stat st;
    snprintf(out, sizeof out, "%s/converted.vmax", temp);
    for (output = VMAX_ORIGINAL_FILE; output <= VMAX_COMPACT_FILE; ++output) {
        size_t before = entries(temp);
        long total, k;
        fail_at = -1;
        calls = 0;
        CHECK(!vmax_convert_scene(output, scene, out));
        total = calls;
        ++sweeps;
        vmax_remove_at(AT_FDCWD, out);
        for (k = 0; k < total; ++k) {
            fail_at = k;
            calls = 0;
            ++forced;
            if (vmax_convert_scene(output, scene, out)) CHECK(lstat(out, &st));
            else vmax_remove_at(AT_FDCWD, out);
            CHECK(live == 0 && entries(temp) == before);
        }
        fail_at = -1;
    }
}

int main(int argc, char **argv) {
    int i;
    if (argc < 3) {
        fputs("usage: writer_test SCENE_DIR TEMP_DIR FILE...\n", stderr);
        return 2;
    }
    test_refusals();
    sweep_scene(argv[1], argv[2]);
    for (i = 3; i < argc; ++i) sweep_file(argv[i]);
    if (failures) return 1;
    printf("writer_test: refusals pass, and %ld allocation failures in %d conversions end in an error or the same "
           "output, with nothing leaked\n",
           forced, (int)sweeps);
    return 0;
}
