/* Convert an active history to an uncompressed binary plist on stdout.
 * Link the optional Apple codec. See docs/languages.md. */
#include "vmax.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 2) { fputs("usage: convert HISTORY_FILE\n", stderr); return 2; }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp || fseek(fp, 0, SEEK_END)) return 1;
    long n = ftell(fp);
    if (n < 1 || fseek(fp, 0, SEEK_SET)) return 1;
    uint8_t *in = malloc((size_t)n);
    if (!in || fread(in, 1, (size_t)n, fp) != (size_t)n) return 1;
    fclose(fp);
    uint8_t *out = NULL;
    size_t size = 0;
    int status = vmax_convert(VMAX_HISTORY, VMAX_BINARY_PLIST, in, (size_t)n, &out, &size);
    free(in);
    if (status) { fputs("invalid history\n", stderr); return 1; }
    int ok = fwrite(out, 1, size, stdout) == size;
    vmax_release(out);
    return ok ? 0 : 1;
}
