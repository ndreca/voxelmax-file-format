/* SPDX-License-Identifier: MIT
 * vmax_summary [read] contents FILE | [read] [--max-decoded-mib N] (history FILE | scene PATH)
 * Prints the summaries of interop/vectors/README.md and the reader contract. With read, prints only the line
 * vmax-object prints: the snapshots, the voxel pairs they decode to, and a walk of every pair with a colour,
 * summing x << 36 | y << 26 | z << 16 | layer << 8 | colour modulo 2^64.
 */
#define VMAX_IMPLEMENTATION
#include "vmax.h"

typedef struct { unsigned long long snapshots, voxels, occupied, sum; } totals;

/* x, y and z of each Morton index: axis bit b sits at bit 3b + axis. */
static uint8_t axis[3][32768];

static void axes(void) {
    unsigned m, b, k;
    for (m = 0; m < 32768; ++m)
        for (k = 0; k < 3; ++k)
            for (axis[k][m] = 0, b = 0; b < 5; ++b) axis[k][m] |= (uint8_t)(((m >> (3 * b + k)) & 1) << b);
}

static void count(const vmax_object *o, totals *t) {
    size_t i, j;
    t->snapshots += o->snapshot_count;
    for (i = 0; i < o->snapshot_count; ++i) {
        const vmax_snapshot *s = &o->snapshots[i];
        size_t c = (size_t)s->chunk;
        if (s->voxels != VMAX_VOXELS_SPAN) continue;
        t->voxels += s->count;
        for (j = 0; j < s->count; ++j) {
            unsigned long long x, y, z;
            size_t m = s->first + j;
            if (!s->bytes[2 * j + 1]) continue;
            x = 32u * axis[0][c] + axis[0][m];
            y = 32u * axis[1][c] + axis[1][m];
            z = 32u * axis[2][c] + axis[2][m];
            t->sum += x << 36 | y << 26 | z << 16 | (unsigned long long)s->bytes[2 * j] << 8 | s->bytes[2 * j + 1];
            ++t->occupied;
        }
    }
}

static const char *read_line(const totals *t, char **text) {
    char line[128];
    int n = snprintf(line, sizeof line, "snapshots %llu voxels %llu occupied %llu sum %llu\n", t->snapshots, t->voxels,
                     t->occupied, t->sum);
    if (!(*text = (char *)malloc((size_t)n + 1))) return "out of memory";
    memcpy(*text, line, (size_t)n + 1);
    return NULL;
}

static const char *summarize(int read, size_t max_decoded, const char *command, const char *path, char **text) {
    vmax_object object;
    vmax_scene scene;
    uint8_t *data;
    size_t size;
    const char *error;
    int r;
    if (!strcmp(command, "scene")) {
        if ((error = vmax_scene_open_max(path, max_decoded, &scene))) return error;
        if (read) {
            totals t = {0, 0, 0, 0};
            size_t i;
            for (i = 0; i < scene.object_count; ++i)
                if (scene.objects[i].contents_state == VMAX_CONTENTS_VOXELS && scene.objects[i].contents.owner)
                    count(&scene.objects[i].contents, &t);
            error = read_line(&t, text);
        } else
            error = vmax_scene_summary(&scene, text, NULL);
        vmax_scene_free(&scene);
        return error;
    }
    if (strcmp(command, "contents") && strcmp(command, "history")) return "unknown command";
    if ((r = vmax_read_file(path, &data, &size))) return r > 0 ? "cannot open the file" : "cannot read the file";
    error = vmax_object_read_owned_max(data, size, strcmp(command, "contents") ? VMAX_HISTORY : VMAX_CONTENTS,
                                       max_decoded, &object);
    if (error) return error;
    if (read) {
        totals t = {0, 0, 0, 0};
        count(&object, &t);
        error = read_line(&t, text);
    } else
        error = vmax_object_summary(&object, text, NULL);
    vmax_object_free(&object);
    return error;
}

int main(int argc, char **argv) {
    char *text = NULL;
    const char *error;
    size_t max_decoded = VMAX_BUDGET;
    int read = argc > 1 && !strcmp(argv[1], "read"), at = 1 + read, flagged = 0;
    if (argc > at + 1 && !strcmp(argv[at], "--max-decoded-mib")) {
        flagged = 1;
        char *end;
        unsigned long long mib = strtoull(argv[at + 1], &end, 10);
        if (*end || !mib || argv[at + 1][0] == '-' || mib > SIZE_MAX >> 20) at = argc;
        else max_decoded = (size_t)mib << 20, at += 2;
    }
    if (read) axes();
    if (argc != at + 2 || (flagged && !strcmp(argv[at], "contents"))) {
        fputs("usage: vmax_summary [read] contents FILE | [read] [--max-decoded-mib N] (history FILE | scene PATH)\n",
              stderr);
        return 2;
    }
    if ((error = summarize(read, max_decoded, argv[at], argv[at + 1], &text))) {
        const char *past = strstr(error, " past max_decoded;");
        if (past)
            fprintf(stderr, "vmax_summary: %s: %.*s past %llu MiB;%s\n", argv[at + 1], (int)(past - error), error,
                    (unsigned long long)(max_decoded >> 20), past + strlen(" past max_decoded;"));
        else
            fprintf(stderr, "vmax_summary: %s: %s\n", argv[at + 1], error);
        return 1;
    }
    fputs(text, stdout);
    free(text);
    return fflush(stdout) ? 1 : 0;
}
