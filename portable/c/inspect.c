#include "vmax.h"
#include <stdio.h>
#include <stdlib.h>

/* Usage: inspect <compact contents.vmaxb or history.vmaxhvsb> */
int main(int argc, char **argv) {
    if (argc != 2) { fputs("usage: inspect OBJECT_FILE\n", stderr); return 2; }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 1; }
    if (fseek(fp, 0, SEEK_END)) { fclose(fp); return 1; }
    long length = ftell(fp);
    if (length < 0 || fseek(fp, 0, SEEK_SET)) { fclose(fp); return 1; }
    uint8_t *bytes = malloc((size_t)length + 1);
    if (!bytes || fread(bytes, 1, (size_t)length, fp) != (size_t)length) { fclose(fp); free(bytes); return 1; }
    fclose(fp);
    if (length < 4 || memcmp(bytes, "VXC\032", 4)) {
        fputs("Not a compact object file. Decode the original encoding with the optional Apple codec.\n", stderr);
        free(bytes);
        return 1;
    }
    size_t pos = 0;
    vmax_record r;
    do {
        if (!vmax_next(bytes, (size_t)length, &pos, &r)) {
            fputs("Invalid compact record or checksum\n", stderr); free(bytes); return 1;
        }
        printf("kind=%u record=%u codec=%u stored=%zu\n", r.kind, r.type, r.codec, r.size);
    } while (r.more);
    free(bytes);
    return 0;
}
