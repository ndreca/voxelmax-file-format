/* SPDX-License-Identifier: MIT
 * vmax_convert convert (contents|history) (compact|original|plist) IN NEW_OUT
 * vmax_convert convert-scene (compact|original) IN_DIR NEW_OUT_DIR
 * Converts an object file or a scene directory between encodings as docs/writing.md describes. On a refusal it prints
 * the reason, exits 1 and leaves no output.
 */
#define _POSIX_C_SOURCE 200809L
#define VMAX_IMPLEMENTATION
#include <signal.h>
#include "vmax.h"

static unsigned encoding(const char *name, int scene) {
    if (!strcmp(name, "compact")) return VMAX_COMPACT_FILE;
    if (!strcmp(name, "original")) return VMAX_ORIGINAL_FILE;
    return !scene && !strcmp(name, "plist") ? VMAX_BINARY_PLIST : 0;
}

int main(int argc, char **argv) {
    int file = argc == 6 && !strcmp(argv[1], "convert"), r;
    unsigned kind = 0, output = 0;
    const char *error;
    uint8_t *data, *out;
    size_t size, out_size;
#ifdef SIGXFSZ
    signal(SIGXFSZ, SIG_IGN);
#endif
    if (file) {
        kind = !strcmp(argv[2], "contents") ? VMAX_CONTENTS : !strcmp(argv[2], "history") ? VMAX_HISTORY : 0;
        output = encoding(argv[3], 0);
    } else if (argc == 5 && !strcmp(argv[1], "convert-scene")) {
        kind = 1;
        output = encoding(argv[2], 1);
    }
    if (!kind || !output) {
        fputs("usage: vmax_convert convert (contents|history) (compact|original|plist) IN NEW_OUT\n"
              "       vmax_convert convert-scene (compact|original) IN_DIR NEW_OUT_DIR\n",
              stderr);
        return 2;
    }
    if (!file) {
        if ((error = vmax_convert_scene(output, argv[3], argv[4]))) {
            fprintf(stderr, "%s: %s\n", argv[3], error);
            return 1;
        }
        return 0;
    }
    if ((r = vmax_read_file(argv[4], &data, &size))) {
        fprintf(stderr, "%s: %s\n", argv[4], r < 0 ? "read error" : "cannot open a regular file");
        return 1;
    }
    error = vmax_convert_object(kind, output, data, size, &out, &out_size);
    free(data);
    if (error) {
        fprintf(stderr, "%s: %s\n", argv[4], error);
        return 1;
    }
    r = vmax_write_file(argv[5], out, out_size);
    free(out);
    if (r) {
        fprintf(stderr, "%s: %s\n", argv[5], r > 0 ? "exists or cannot be created" : "write error");
        return 1;
    }
    return 0;
}
