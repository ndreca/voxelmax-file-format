#include "../portable/c/vmax.h"
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 2) { fputs("usage: rewrite OBJECT_FILE\n", stderr); return 2; }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 1; }
    if (fseek(fp, 0, SEEK_END)) { fclose(fp); return 1; }
    long length = ftell(fp);
    if (length < 0 || fseek(fp, 0, SEEK_SET)) { fclose(fp); return 1; }
    uint8_t *in = malloc((size_t)length + 1);
    uint8_t *out = malloc((size_t)length + 1);
    if (!in || !out || fread(in, 1, (size_t)length, fp) != (size_t)length) { fclose(fp); return 1; }
    fclose(fp);
    size_t pos = 0, used = 4;
    vmax_record r;
    memcpy(out, "VXC\032", 4);
    do {
        if (!vmax_next(in, (size_t)length, &pos, &r)) { fputs("invalid compact object file\n", stderr); return 1; }
        size_t n = vmax_write_record(out + used, (size_t)length - used, &r);
        if (!n) { fputs("cannot write record\n", stderr); return 1; }
        used += n;
    } while (r.more);
    int ok = fwrite(out, 1, used, stdout) == used;
    free(in);
    free(out);
    return ok ? 0 : 1;
}
