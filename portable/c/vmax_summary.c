/* SPDX-License-Identifier: MIT
 * vmax_summary [read] contents FILE | [read] history FILE | [read] scene PATH
 * Prints the summaries of interop/vectors/README.md and the reader contract. With read, prints only
 * "snapshots N voxels M" as vmax-object does: the snapshots read and the voxels they decode to.
 */
#define VMAX_IMPLEMENTATION
#include "vmax.h"

static void count(const vmax_object *o, size_t *snapshots, size_t *voxels) {
    size_t i;
    *snapshots += o->snapshot_count;
    for (i = 0; i < o->snapshot_count; ++i)
        if (o->snapshots[i].voxels == VMAX_VOXELS_SPAN) *voxels += o->snapshots[i].count;
}

static const char *read_line(size_t snapshots, size_t voxels, char **text) {
    char line[64];
    int n = snprintf(line, sizeof line, "snapshots %lu voxels %lu\n", (unsigned long)snapshots, (unsigned long)voxels);
    if (!(*text = (char *)malloc((size_t)n + 1))) return "out of memory";
    memcpy(*text, line, (size_t)n + 1);
    return NULL;
}

static const char *summarize(int read, const char *command, const char *path, char **text) {
    vmax_object object;
    vmax_scene scene;
    uint8_t *data;
    size_t size;
    const char *error;
    int r;
    if (!strcmp(command, "scene")) {
        if ((error = vmax_scene_open(path, &scene))) return error;
        if (read) {
            size_t i, snapshots = 0, voxels = 0;
            for (i = 0; i < scene.object_count; ++i)
                if (scene.objects[i].contents_state == VMAX_CONTENTS_VOXELS && scene.objects[i].contents.owner)
                    count(&scene.objects[i].contents, &snapshots, &voxels);
            error = read_line(snapshots, voxels, text);
        } else
            error = vmax_scene_summary(&scene, text, NULL);
        vmax_scene_free(&scene);
        return error;
    }
    if (strcmp(command, "contents") && strcmp(command, "history")) return "unknown command";
    if ((r = vmax_read_file(path, &data, &size))) return r > 0 ? "cannot open the file" : "cannot read the file";
    error = vmax_object_read(data, size, strcmp(command, "contents") ? VMAX_HISTORY : VMAX_CONTENTS, &object);
    free(data);
    if (error) return error;
    if (read) {
        size_t snapshots = 0, voxels = 0;
        count(&object, &snapshots, &voxels);
        error = read_line(snapshots, voxels, text);
    } else
        error = vmax_object_summary(&object, text, NULL);
    vmax_object_free(&object);
    return error;
}

int main(int argc, char **argv) {
    char *text = NULL;
    const char *error;
    int read = argc == 4 && !strcmp(argv[1], "read");
    if (argc != 3 + read) {
        fputs("usage: vmax_summary [read] contents FILE | [read] history FILE | [read] scene PATH\n", stderr);
        return 2;
    }
    if ((error = summarize(read, argv[1 + read], argv[2 + read], &text))) {
        fprintf(stderr, "vmax_summary: %s: %s\n", argv[2 + read], error);
        return 1;
    }
    fputs(text, stdout);
    free(text);
    return fflush(stdout) ? 1 : 0;
}
