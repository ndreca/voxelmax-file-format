/* SPDX-License-Identifier: MIT
 * vmax_summary contents FILE | history FILE | scene PATH
 * Prints the summaries of interop/vectors/README.md and the reader contract.
 */
#define VMAX_IMPLEMENTATION
#include "vmax.h"

static const char *summarize(const char *command, const char *path, char **text) {
    vmax_object object;
    vmax_scene scene;
    uint8_t *data;
    size_t size;
    const char *error;
    int r;
    if (!strcmp(command, "scene")) {
        if ((error = vmax_scene_open(path, &scene))) return error;
        error = vmax_scene_summary(&scene, text, NULL);
        vmax_scene_free(&scene);
        return error;
    }
    if (strcmp(command, "contents") && strcmp(command, "history")) return "unknown command";
    if ((r = vmax_read_file(path, &data, &size))) return r > 0 ? "cannot open the file" : "cannot read the file";
    error = vmax_object_read(data, size, strcmp(command, "contents") ? VMAX_HISTORY : VMAX_CONTENTS, &object);
    free(data);
    if (error) return error;
    error = vmax_object_summary(&object, text, NULL);
    vmax_object_free(&object);
    return error;
}

int main(int argc, char **argv) {
    char *text = NULL;
    const char *error;
    if (argc != 3) {
        fputs("usage: vmax_summary contents FILE | history FILE | scene PATH\n", stderr);
        return 2;
    }
    if ((error = summarize(argv[1], argv[2], &text))) {
        fprintf(stderr, "vmax_summary: %s: %s\n", argv[2], error);
        return 1;
    }
    fputs(text, stdout);
    free(text);
    return fflush(stdout) ? 1 : 0;
}
