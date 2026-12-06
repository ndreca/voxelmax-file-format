#include "../portable/c/vmax.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 3 || (strcmp(argv[1], "contents") && strcmp(argv[1], "history"))) {
        fputs("usage: object_plist (contents|history) OBJECT_FILE\n", stderr);
        return 2;
    }
    FILE *fp = fopen(argv[2], "rb");
    if (!fp) { perror(argv[2]); return 1; }
    if (fseek(fp, 0, SEEK_END)) { fclose(fp); return 1; }
    long n = ftell(fp);
    if (n < 1 || fseek(fp, 0, SEEK_SET)) { fclose(fp); return 1; }
    uint8_t *in = malloc((size_t)n);
    if (!in || fread(in, 1, (size_t)n, fp) != (size_t)n) { fclose(fp); free(in); return 1; }
    fclose(fp);
    uint8_t *out = NULL;
    size_t size = 0;
    uint32_t kind = argv[1][0] == 'c' ? VMAX_CONTENTS : VMAX_HISTORY;
    int status = vmax_convert(kind, VMAX_BINARY_PLIST, in, (size_t)n, &out, &size);
    free(in);
    if (status) { fputs("invalid object file\n", stderr); return 1; }
    int ok = fwrite(out, 1, size, stdout) == size;
    vmax_release(out);
    return ok ? 0 : 1;
}
