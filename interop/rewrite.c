#include "../portable/c/vmax.h"
#include <stdio.h>
#include <stdlib.h>

static int fail(const char *message, uint8_t *in, uint8_t *out) {
    if (message) fputs(message, stderr);
    free(in);
    free(out);
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 2) { fputs("usage: rewrite OBJECT_FILE\n", stderr); return 2; }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 1; }
    if (fseek(fp, 0, SEEK_END)) { fclose(fp); return 1; }
    long length = ftell(fp);
    if (length < 0 || fseek(fp, 0, SEEK_SET)) { fclose(fp); return 1; }
    if (length < 9) { fclose(fp); return fail("invalid compact object file\n", NULL, NULL); }
    uint8_t *in = malloc((size_t)length);
    uint8_t *out = malloc((size_t)length);
    if (!in || !out || fread(in, 1, (size_t)length, fp) != (size_t)length) { fclose(fp); return fail(NULL, in, out); }
    fclose(fp);
    if (memcmp(in, "VXC\032", 4))
        return fail("Not a compact object file. Decode the original encoding with the optional Apple codec.\n", in, out);
    size_t pos = 0, used = 4;
    vmax_record r;
    unsigned count[VMAX_MASK + 1] = {0};
    do {
        if (!vmax_next(in, (size_t)length, &pos, &r)) return fail("invalid compact object file\n", in, out);
        count[r.type]++;
    } while (r.more);
    if (count[VMAX_META] != (r.kind == VMAX_CONTENTS) || count[VMAX_SIDX] > 1 ||
        count[VMAX_SMSK] + count[VMAX_MASK] > 1 ||
        (count[VMAX_SDAT] + count[VMAX_SMSK] + count[VMAX_MASK] && !count[VMAX_SIDX]))
        return fail("invalid record set\n", in, out);
    pos = 0;
    memcpy(out, "VXC\032", 4);
    do {
        if (!vmax_next(in, (size_t)length, &pos, &r)) return fail("invalid compact object file\n", in, out);
        size_t n = vmax_write_record(out + used, (size_t)length - used, &r);
        if (!n) return fail("cannot write record\n", in, out);
        used += n;
    } while (r.more);
    int ok = fwrite(out, 1, used, stdout) == used;
    free(in);
    free(out);
    return ok ? 0 : 1;
}
