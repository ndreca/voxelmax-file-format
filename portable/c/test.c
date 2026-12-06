#include "vmax.h"
#include <assert.h>

int main(void) {
    const uint8_t empty[] = {0x56,0x58,0x43,0x1a,0xc0,0x95,0x75,0xf0,0x91};
    assert(vmax_crc32c((const uint8_t *)"123456789", 9, 0) == UINT32_C(0xe3069283));
    size_t pos = 0;
    vmax_record r;
    assert(vmax_next(empty, sizeof(empty), &pos, &r));
    assert(pos == sizeof(empty) && r.kind == VMAX_HISTORY && r.type == VMAX_NONE);
    uint8_t bytes[5];
    assert(vmax_write_record(NULL, 0, &r) == sizeof(bytes));
    assert(!vmax_write_record(bytes, sizeof(bytes)-1, &r));
    assert(vmax_write_record(bytes, sizeof(bytes), &r) == sizeof(bytes));
    assert(!memcmp(bytes, empty+4, sizeof(bytes)));
    for (size_t n = 0; n < sizeof(empty); ++n) { pos = 0; assert(!vmax_next(empty, n, &pos, &r)); }
    uint8_t bad[sizeof(empty)];
    for (size_t i = 0; i < sizeof(empty); ++i) {
        memcpy(bad, empty, sizeof(empty)); bad[i] ^= 1; pos = 0;
        assert(!vmax_next(bad, sizeof(bad), &pos, &r));
    }
    return 0;
}
