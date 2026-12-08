/* SPDX-License-Identifier: MIT
 * Fuzz harness for vmax.h. The first input byte picks the parser, or the converter: an object file converted to each
 * encoding must be refused or read back to the same snapshots.
 *
 * libFuzzer:  clang -std=c99 -g -O1 -DVMAX_LIBFUZZER -fsanitize=fuzzer,address,undefined portable/c/fuzz.c
 * Standalone: cc -std=c99 -g -O1 -fsanitize=address,undefined portable/c/fuzz.c -o fuzz
 *             ./fuzz SECONDS SEED OUTDIR FILE...    (seeds are object files, zips, PNGs, JSON, ...)
 *             ./fuzz replay FILE...                 (run saved inputs once)
 *             ./fuzz seeds OUTDIR FILE...           (write the derived seeds, a libFuzzer corpus)
 */
#define FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION 1
#define VMAX_BUDGET ((size_t)64 << 20)
#define VMAX_IMPLEMENTATION
#include "vmax.h"
#include <time.h>

enum { FUZZ_CONTENTS, FUZZ_HISTORY, FUZZ_PLIST, FUZZ_LZFSE, FUZZ_LZ4, FUZZ_INFLATE, FUZZ_PNG, FUZZ_JSON, FUZZ_ZIP, FUZZ_CBOR,
       FUZZ_CONVERT_CONTENTS, FUZZ_CONVERT_HISTORY, FUZZ_TARGETS };

static unsigned long converted, refused;
static void fuzz_failed(const char *why);

static void fuzz_object(const uint8_t *d, size_t n, unsigned kind) {
    vmax_object o;
    char *text;
    if (vmax_object_read(d, n, kind, &o)) return;
    if (!vmax_object_summary(&o, &text, NULL)) free(text);
    vmax_object_free(&o);
}

/* The original encoding, as Swift writes it, places voxels from the statistics' first index, keeps those of a
 * snapshot that counts none in its extension map, and lets the extension map override any field. */
static int fuzz_same_voxels(const vmax_snapshot *a, const vmax_snapshot *b, unsigned output) {
    size_t n = a->voxels == VMAX_VOXELS_SPAN && (output == VMAX_COMPACT_FILE || a->stats.count) ? a->count : 0;
    int64_t first = output == VMAX_COMPACT_FILE ? a->first : a->type == 5 ? a->stats.selected_min[3] : a->stats.min[3];
    unsigned k;
    if (output != VMAX_COMPACT_FILE && a->extras) return 1;
    if (a->session != b->session || a->chunk != b->chunk || a->type != b->type ||
        n != (b->voxels == VMAX_VOXELS_SPAN ? b->count : 0) || memcmp(&a->stats, &b->stats, sizeof a->stats))
        return 0;
    if (n && (first != b->first || memcmp(a->bytes, b->bytes, 2 * n))) return 0;
    for (k = 0; k < 2; ++k)
        if (a->mask[k] != b->mask[k] || (a->mask[k] == VMAX_MASK_PRESENT && memcmp(a->mask_bytes[k], b->mask_bytes[k], 256)))
            return 0;
    return 1;
}

static void fuzz_convert(const uint8_t *d, size_t n, unsigned kind) {
    vmax_object o, back;
    unsigned output;
    size_t i;
    if (vmax_object_read(d, n, kind, &o)) return;
    for (output = VMAX_ORIGINAL_FILE; output <= VMAX_BINARY_PLIST; ++output) {
        uint8_t *out;
        size_t size;
        if (vmax_convert_object(kind, output, d, n, &out, &size)) {
            ++refused;
            continue;
        }
        ++converted;
        if (vmax_object_read(out, size, kind, &back)) fuzz_failed("a converted file does not read");
        else {
            if (back.snapshot_count != o.snapshot_count) fuzz_failed("a converted file has other snapshots");
            for (i = 0; i < o.snapshot_count && i < back.snapshot_count; ++i)
                if (!fuzz_same_voxels(&o.snapshots[i], &back.snapshots[i], output)) fuzz_failed("a converted snapshot differs");
            vmax_object_free(&back);
        }
        free(out);
    }
    vmax_object_free(&o);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    const uint8_t *d = data + 1;
    size_t n = size ? size - 1 : 0;
    vmax_ctx c = {0, 0, 0, UINT64_MAX, VMAX_LIMIT, 0, NULL};
    vmax_buf b = {0, 0, 0};
    if (!size) return 0;
    if (!(c.a = vmax_arena_new())) return 0;
    c.budget = VMAX_BUDGET;
    switch (data[0] % FUZZ_TARGETS) {
    case FUZZ_CONTENTS: fuzz_object(d, n, VMAX_CONTENTS); break;
    case FUZZ_HISTORY: fuzz_object(d, n, VMAX_HISTORY); break;
    case FUZZ_PLIST: {
        vmax_value *root;
        vmax_sha256 sha;
        vmax_sha256_init(&sha);
        if (!vmax_bplist_parse(d, n, c.a, &root)) vmax_dump(root, &sha, 0);
        break;
    }
    case FUZZ_LZFSE: vmax_lzfse(d, n, &b, 1u << 22); break;
    case FUZZ_LZ4:
        if (n >= 2) {
            size_t raw = vmax_le16(d);
            if (vmax_reserve(&b, raw + 1)) vmax_lz4(d + 2, n - 2, b.p, raw);
        }
        break;
    case FUZZ_INFLATE: {
        size_t used;
        int ended;
        vmax_inflate(d, n, &b, 1u << 22, &used, &ended);
        break;
    }
    case FUZZ_PNG: {
        uint8_t colors[255 * 4];
        size_t count;
        vmax_png_strip(d, n, colors, &count);
        break;
    }
    case FUZZ_JSON: {
        vmax_value *root;
        vmax_json_parse(d, n, c.a, &root);
        break;
    }
    case FUZZ_ZIP: {
        vmax_scene scene;
        char *text;
        if (!vmax_scene_read_zip(d, n, &scene)) {
            if (!vmax_scene_summary(&scene, &text, NULL)) free(text);
            vmax_scene_free(&scene);
        }
        break;
    }
    case FUZZ_CBOR: {
        vmax_value v;
        vmax_reader r;
        r.p = d;
        r.n = n;
        r.at = 0;
        if (!vmax_cbor_decode(d, n, c.a, &v)) {
            vmax_cbor_encode(&v, &b, 0);
            vmax_same(&v, &v);
        }
        vmax_cbor_skip(&r, 0, c.a);
        break;
    }
    case FUZZ_CONVERT_CONTENTS: fuzz_convert(d, n, VMAX_CONTENTS); break;
    case FUZZ_CONVERT_HISTORY: fuzz_convert(d, n, VMAX_HISTORY); break;
    }
    free(b.p);
    vmax_owner_free(c.a);
    return 0;
}

#ifdef VMAX_LIBFUZZER
static void fuzz_failed(const char *why) {
    fprintf(stderr, "%s\n", why);
    abort();
}
#else
#if defined(__SANITIZE_ADDRESS__)
#define FUZZ_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define FUZZ_ASAN 1
#endif
#endif
#ifdef FUZZ_ASAN
void __sanitizer_set_death_callback(void (*callback)(void));
#endif

typedef struct { uint8_t *p; size_t n; unsigned target; } fuzz_seed;

static fuzz_seed *seeds;
static size_t seed_count, seed_cap;
static const char *outdir = ".";
static uint8_t *current;
static size_t current_n;
static uint64_t rng;

static uint64_t fuzz_next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static void fuzz_save(const char *label) {
    char path[4096];
    FILE *f;
    snprintf(path, sizeof path, "%s/%s-%08lx", outdir, label, (unsigned long)(vmax_crc32(current, current_n, 0)));
    if ((f = fopen(path, "wb"))) {
        fwrite(current, 1, current_n, f);
        fclose(f);
        fprintf(stderr, "saved %s (%lu bytes)\n", path, (unsigned long)current_n);
    }
}

#ifdef FUZZ_ASAN
static void fuzz_crash(void) { fuzz_save("crash"); }
#endif

static void fuzz_failed(const char *why) {
    fprintf(stderr, "%s\n", why);
    fuzz_save("mismatch");
    abort();
}

static void fuzz_add(unsigned target, const uint8_t *p, size_t n) {
    fuzz_seed *s;
    if (seed_count == seed_cap) {
        size_t cap = seed_cap ? 2 * seed_cap : 64;
        fuzz_seed *grown = (fuzz_seed *)realloc(seeds, cap * sizeof *grown);
        if (!grown) return;
        seeds = grown;
        seed_cap = cap;
    }
    s = &seeds[seed_count];
    if (!(s->p = (uint8_t *)malloc(n + 3))) return;
    s->p[0] = (uint8_t)target;
    if (n) memcpy(s->p + 1, p, n);
    s->n = n + 1;
    s->target = target;
    ++seed_count;
}

static void fuzz_add_lz4(const uint8_t *p, size_t n, size_t raw) {
    uint8_t *with = (uint8_t *)malloc(n + 2);
    if (!with || raw > 0xffff) {
        free(with);
        return;
    }
    with[0] = (uint8_t)raw;
    with[1] = (uint8_t)(raw >> 8);
    memcpy(with + 2, p, n);
    fuzz_add(FUZZ_LZ4, with, n + 2);
    free(with);
}

/* One file can seed several parsers: whole-file targets plus embedded streams. */
static void fuzz_sniff(const uint8_t *p, size_t n) {
    if (n >= 4 && !memcmp(p, "VXC\032", 4)) {
        size_t at = 0;
        vmax_record r;
        fuzz_add(FUZZ_CONTENTS, p, n);
        fuzz_add(FUZZ_HISTORY, p, n);
        fuzz_add(FUZZ_CONVERT_CONTENTS, p, n);
        fuzz_add(FUZZ_CONVERT_HISTORY, p, n);
        if (n >= 5 && p[4] >> 6 >= 2)
            do {
                if (!vmax_next(p, n, &at, &r)) break;
                if (r.codec == VMAX_LZFSE) fuzz_add(FUZZ_LZFSE, r.stored, r.size);
                else if (r.codec == VMAX_LZ4) fuzz_add_lz4(r.stored, r.size, r.decoded_size);
                else if (r.type == VMAX_SMSK) fuzz_add(FUZZ_CBOR, r.stored, r.size);
                else if (r.type == VMAX_META) fuzz_add(FUZZ_PLIST, r.stored, r.size);
            } while (r.more);
    } else if (n >= 8 && !memcmp(p, "bplist00", 8)) {
        fuzz_add(FUZZ_PLIST, p, n);
        fuzz_add(FUZZ_CONTENTS, p, n);
        fuzz_add(FUZZ_HISTORY, p, n);
        fuzz_add(FUZZ_CONVERT_CONTENTS, p, n);
        fuzz_add(FUZZ_CONVERT_HISTORY, p, n);
    } else if (n >= 3 && !memcmp(p, "bvx", 3)) {
        fuzz_add(FUZZ_LZFSE, p, n);
        fuzz_add(FUZZ_CONTENTS, p, n);
        fuzz_add(FUZZ_HISTORY, p, n);
        fuzz_add(FUZZ_CONVERT_CONTENTS, p, n);
        fuzz_add(FUZZ_CONVERT_HISTORY, p, n);
    } else if (n >= 4 && !memcmp(p, "PK\003\004", 4)) {
        vmax_ctx c = {0, 0, 0, UINT64_MAX, VMAX_LIMIT, 0, NULL};
        vmax_source src;
        size_t i;
        fuzz_add(FUZZ_ZIP, p, n);
        memset(&src, 0, sizeof src);
        c.budget = VMAX_BUDGET;
        if ((c.a = vmax_arena_new()) && !vmax_zip_index(&c, p, n, &src))
            for (i = 0; i < src.entry_count; ++i) {
                const vmax_zip_entry *e = &src.entries[i];
                size_t data;
                if (e->method != 8 || n < 30 || e->offset > n - 30) continue;
                data = (size_t)e->offset + 30 + vmax_le16(p + e->offset + 26) + vmax_le16(p + e->offset + 28);
                if (data <= n && e->compressed <= n - data) fuzz_add(FUZZ_INFLATE, p + data, (size_t)e->compressed);
            }
        vmax_owner_free(c.a);
    } else if (n >= 8 && !memcmp(p, "\x89PNG", 4)) {
        fuzz_add(FUZZ_PNG, p, n);
    } else if (n && (p[0] == '{' || p[0] == '[')) {
        fuzz_add(FUZZ_JSON, p, n);
    } else {
        fuzz_add(FUZZ_CONTENTS, p, n);
        fuzz_add(FUZZ_HISTORY, p, n);
    }
}

static size_t fuzz_mutate(uint8_t *buf, size_t n, size_t cap) {
    unsigned ops = 1 + (unsigned)(fuzz_next() % 8), k;
    if (fuzz_next() % 32 == 0) buf[0] = (uint8_t)(fuzz_next() % FUZZ_TARGETS);
    for (k = 0; k < ops; ++k) {
        size_t at = n > 1 ? 1 + (size_t)(fuzz_next() % (n - 1)) : 1, len;
        switch (fuzz_next() % 9) {
        case 0:
            if (at < n) buf[at] ^= (uint8_t)(1u << (fuzz_next() % 8));
            break;
        case 1:
            if (at < n) buf[at] = (uint8_t)fuzz_next();
            break;
        case 2: {
            static const uint8_t interesting[] = {0, 1, 0x7f, 0x80, 0xff, 0x10, 0x20, 0x40};
            if (at < n) buf[at] = interesting[fuzz_next() % sizeof interesting];
            break;
        }
        case 3:
            len = 1 + (size_t)(fuzz_next() % 16);
            if (at < n && len <= n - at) {
                memmove(buf + at, buf + at + len, n - at - len);
                n -= len;
            }
            break;
        case 4:
            len = 1 + (size_t)(fuzz_next() % 16);
            if (at <= n && len <= cap - n) {
                size_t j;
                memmove(buf + at + len, buf + at, n - at);
                for (j = 0; j < len; ++j) buf[at + j] = (uint8_t)fuzz_next();
                n += len;
            }
            break;
        case 5:
            if (n > 1) n = 1 + (size_t)(fuzz_next() % (n - 1));
            break;
        case 6: {
            const fuzz_seed *other = &seeds[fuzz_next() % seed_count];
            size_t from, size;
            if (other->n < 2 || at >= n) break;
            from = 1 + (size_t)(fuzz_next() % (other->n - 1));
            size = 1 + (size_t)(fuzz_next() % 64);
            if (size > other->n - from) size = other->n - from;
            if (size > n - at) size = n - at;
            memcpy(buf + at, other->p + from, size);
            break;
        }
        case 7:
            if (at + 4 <= n) {
                uint32_t v = (uint32_t)fuzz_next() >> (fuzz_next() % 32);
                memcpy(buf + at, &v, 4);
            }
            break;
        default:
            len = 1 + (size_t)(fuzz_next() % 32);
            if (at < n && len <= n - at && len <= cap - n) {
                memmove(buf + at + len, buf + at, n - at);
                n += len;
            }
            break;
        }
    }
    return n;
}

static int fuzz_replay(int argc, char **argv) {
    int i;
    for (i = 2; i < argc; ++i) {
        uint8_t *data;
        size_t size;
        if (vmax_read_file(argv[i], &data, &size)) continue;
        current = data;
        current_n = size;
        LLVMFuzzerTestOneInput(data, size);
        free(data);
    }
    return 0;
}

int main(int argc, char **argv) {
    double seconds;
    unsigned long iterations = 0, slow = 0;
    clock_t start;
    uint8_t *buf;
    size_t cap;
    int i;
    int seeds_only = argc >= 4 && !strcmp(argv[1], "seeds");
    if (argc >= 3 && !strcmp(argv[1], "replay")) return fuzz_replay(argc, argv);
    if (argc < 5 && !seeds_only) {
        fputs("usage: fuzz SECONDS SEED OUTDIR FILE... | fuzz replay FILE... | fuzz seeds OUTDIR FILE...\n", stderr);
        return 2;
    }
    seconds = seeds_only ? 0 : atof(argv[1]);
    rng = 0x9e3779b97f4a7c15u ^ strtoul(argv[2], NULL, 10);
    outdir = argv[seeds_only ? 2 : 3];
    for (i = seeds_only ? 3 : 4; i < argc; ++i) {
        uint8_t *data;
        size_t size;
        if (vmax_read_file(argv[i], &data, &size)) continue;
        if (size <= (1u << 20)) fuzz_sniff(data, size);
        free(data);
    }
    if (!seed_count) return 2;
    if (seeds_only) {
        for (i = 0; (size_t)i < seed_count; ++i) {
            current = seeds[i].p;
            current_n = seeds[i].n;
            fuzz_save("seed");
        }
        return 0;
    }
#ifdef FUZZ_ASAN
    __sanitizer_set_death_callback(fuzz_crash);
#endif
    cap = 1;
    for (i = 0; (size_t)i < seed_count; ++i)
        if (seeds[i].n > cap) cap = seeds[i].n;
    cap += 4096;
    if (!(buf = (uint8_t *)malloc(cap))) return 2;
    start = clock();
    while ((double)(clock() - start) / CLOCKS_PER_SEC < seconds) {
        const fuzz_seed *s = &seeds[fuzz_next() % seed_count];
        clock_t t;
        size_t n;
        memcpy(buf, s->p, s->n);
        n = fuzz_mutate(buf, s->n, cap);
        current = buf;
        current_n = n;
        t = clock();
        LLVMFuzzerTestOneInput(buf, n);
        if ((double)(clock() - t) / CLOCKS_PER_SEC > 2.0) {
            fuzz_save("slow");
            ++slow;
        }
        ++iterations;
    }
    printf("%lu executions, %lu seeds, %lu slow inputs, %lu conversions read back, %lu refused\n", iterations,
           (unsigned long)seed_count, slow, converted, refused);
    for (i = 0; (size_t)i < seed_count; ++i) free(seeds[i].p);
    free(seeds);
    free(buf);
    return 0;
}
#endif
