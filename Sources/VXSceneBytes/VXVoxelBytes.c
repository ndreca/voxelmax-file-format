#include "VXVoxelBytes.h"
#include <string.h>
#if defined(__aarch64__)
#include <arm_acle.h>
#include <arm_neon.h>
#include <pthread.h>
#endif

void vx_voxel_planes(const uint8_t *pairs, size_t count, uint8_t *planes) {
    for (size_t i = 0; i < count; ++i) {
        planes[i] = pairs[2 * i];
        planes[count + i] = pairs[2 * i + 1];
    }
}

void vx_voxel_pairs(const uint8_t *restrict planes, size_t count, uint8_t *restrict pairs) {
    for (size_t i = 0; i < count; ++i) {
        pairs[2 * i] = planes[i];
        pairs[2 * i + 1] = planes[count + i];
    }
}

#if defined(__aarch64__)
static uint8_t mask_lanes[256][8];
static uint8_t packed_lanes[256][8];
static pthread_once_t mask_lanes_once = PTHREAD_ONCE_INIT;

static void initialize_mask_lanes(void) {
    for (unsigned mask = 0; mask < 256; ++mask) {
        uint8_t next = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            if (mask & (1u << bit)) {
                packed_lanes[mask][next] = (uint8_t)bit;
                mask_lanes[mask][bit] = next++;
            } else {
                mask_lanes[mask][bit] = 0xff;
            }
        }
    }
}
#endif

size_t vx_sparse_planes(const uint8_t *restrict pairs, size_t count, uint8_t *restrict output) {
    const size_t maskBytes = (count + 7) / 8;
    uint8_t *layers = output + maskBytes;
    uint8_t *colors = layers + count;
    size_t occupied = 0;
    size_t start = 0;
#if defined(__aarch64__)
    pthread_once(&mask_lanes_once, initialize_mask_lanes);
    const uint8x8_t weights = {1, 2, 4, 8, 16, 32, 64, 128};
    for (; start + 8 <= count; start += 8) {
        uint8x8x2_t pair = vld2_u8(pairs + 2 * start);
        uint8x8_t occupiedLanes = vcgt_u8(vorr_u8(pair.val[0], pair.val[1]), vdup_n_u8(0));
        uint8_t mask = vaddv_u8(vand_u8(occupiedLanes, weights));
        output[start / 8] = mask;
        if (mask == 0) continue;
        if (mask != 255) {
            uint8x8_t lanes = vld1_u8(packed_lanes[mask]);
            pair.val[0] = vtbl1_u8(pair.val[0], lanes);
            pair.val[1] = vtbl1_u8(pair.val[1], lanes);
        }
        vst1_u8(layers + occupied, pair.val[0]);
        vst1_u8(colors + occupied, pair.val[1]);
        occupied += (unsigned)__builtin_popcount(mask);
    }
#endif
    for (; start < count; start += 8) {
        uint8_t mask = 0;
        for (size_t bit = 0; bit < 8 && start + bit < count; ++bit) {
            const uint8_t *voxel = pairs + 2 * (start + bit);
            if (voxel[0] | voxel[1]) {
                mask |= (uint8_t)(1u << bit);
                layers[occupied] = voxel[0];
                colors[occupied++] = voxel[1];
            }
        }
        output[start / 8] = mask;
    }
    memmove(layers + occupied, colors, occupied);
    return occupied;
}

int vx_restore_sparse_planes(const uint8_t *restrict input, size_t count, size_t occupied, uint8_t *restrict pairs) {
    const size_t maskBytes = (count + 7) / 8;
    const uint8_t *layers = input + maskBytes;
    const uint8_t *colors = layers + occupied;
    size_t next = 0;
    size_t byte = 0;
#if defined(__aarch64__)
    pthread_once(&mask_lanes_once, initialize_mask_lanes);
    for (; byte < count / 8 && occupied - next >= 8; ++byte) {
        unsigned mask = input[byte];
        if (!mask) continue;
        uint8x8_t lanes = vld1_u8(mask_lanes[mask]);
        uint8x8x2_t out = { { vtbl1_u8(vld1_u8(layers + next), lanes), vtbl1_u8(vld1_u8(colors + next), lanes) } };
        vst2_u8(pairs + 16 * byte, out);
        next += (unsigned)__builtin_popcount(mask);
    }
#endif
    for (; byte < maskBytes; ++byte) {
        unsigned mask = input[byte];
        if (mask == 255 && next + 8 <= occupied && 8 * byte + 8 <= count) {
            for (size_t j = 0; j < 8; ++j) {
                pairs[16 * byte + 2 * j] = layers[next + j];
                pairs[16 * byte + 2 * j + 1] = colors[next + j];
            }
            next += 8;
            continue;
        }
        while (mask != 0) {
            size_t index = 8 * byte + __builtin_ctz(mask);
            if (next >= occupied || index >= count) return 0;
            pairs[2 * index] = layers[next];
            pairs[2 * index + 1] = colors[next++];
            mask &= mask - 1;
        }
    }
    return next == occupied;
}

static size_t packed_plane(const uint8_t *plane, size_t count, uint8_t *output) {
    uint8_t palette[16], index[256];
    memset(index, 0xff, sizeof(index));
    unsigned entries = 0;
    for (size_t i = 0; i < count; ++i) {
        uint8_t value = plane[i];
        if (index[value] != 0xff) continue;
        if (entries == 16) {
            output[0] = 0;
            memcpy(output + 1, plane, count);
            return 1 + count;
        }
        index[value] = (uint8_t)entries;
        palette[entries++] = value;
    }
    unsigned bits = entries <= 1 ? 0 : entries <= 2 ? 1 : entries <= 4 ? 2 : 4;
    size_t encoded = (count * bits + 7) / 8;
    if (entries == 0 || entries + encoded >= count) {
        output[0] = 0;
        memcpy(output + 1, plane, count);
        return 1 + count;
    }
    output[0] = (uint8_t)entries;
    memcpy(output + 1, palette, entries);
    uint8_t *packed = output + 1 + entries;
    if (bits != 0) {
        size_t step = 8 / bits;
        for (size_t i = 0; i < count; i += step) {
            unsigned byte = 0;
            for (size_t j = 0; j < step && i + j < count; ++j) byte |= (unsigned)index[plane[i + j]] << (j * bits);
            *packed++ = (uint8_t)byte;
        }
    }
    return 1 + entries + encoded;
}

size_t vx_pack_planes(const uint8_t *input, size_t count, uint8_t *output) {
    size_t layers = packed_plane(input, count, output);
    return layers + packed_plane(input + count, count, output + layers);
}

static size_t unpacked_plane(const uint8_t *input, size_t length, size_t count, uint8_t *output) {
    if (length == 0) return 0;
    unsigned entries = input[0];
    if (entries == 0) {
        if (length - 1 < count) return 0;
        memcpy(output, input + 1, count);
        return 1 + count;
    }
    if (entries > 16 || length < 1 + entries) return 0;
    unsigned bits = entries == 1 ? 0 : entries == 2 ? 1 : entries <= 4 ? 2 : 4;
    size_t encoded = (count * bits + 7) / 8;
    if (length - 1 - entries < encoded) return 0;
    if (bits == 0) {
        memset(output, input[1], count);
    } else {
        const uint8_t *packed = input + 1 + entries;
        const unsigned mask = (1u << bits) - 1;
        size_t step = 8 / bits;
        size_t i = 0;
#if defined(__aarch64__)
        if (encoded >= 16) {
            uint8_t values[16] = {0};
            memcpy(values, input + 1, entries);
            const uint8x16_t palette = vld1q_u8(values);
            const uint8x16_t lanes = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
            const uint8x16_t groups = vshlq_u8(lanes, vdupq_n_s8(bits == 4 ? -1 : bits == 2 ? -2 : -3));
            const uint8x16_t positions = vandq_u8(lanes, vdupq_n_u8((uint8_t)(step - 1)));
            const int8x16_t shifts = vnegq_s8(vreinterpretq_s8_u8(vmulq_u8(positions, vdupq_n_u8((uint8_t)bits))));
            uint8x16_t maximum = vdupq_n_u8(0);
            while (i + 16 <= count && encoded - i / step >= 16) {
                uint8x16_t bytes = vqtbl1q_u8(vld1q_u8(packed), groups);
                uint8x16_t indices = vandq_u8(vshlq_u8(bytes, shifts), vdupq_n_u8((uint8_t)mask));
                maximum = vmaxq_u8(maximum, indices);
                vst1q_u8(output + i, vqtbl1q_u8(palette, indices));
                i += 16;
                packed += 16 / step;
            }
            if (vmaxvq_u8(maximum) >= entries) return 0;
        }
#endif
        for (; i < count; i += step) {
            unsigned byte = *packed++;
            for (size_t j = 0; j < step && i + j < count; ++j) {
                unsigned k = byte & mask;
                if (k >= entries) return 0;
                output[i + j] = input[1 + k];
                byte >>= bits;
            }
        }
    }
    return 1 + entries + encoded;
}

int vx_unpack_planes(const uint8_t *input, size_t length, size_t count, uint8_t *output) {
    size_t layers = unpacked_plane(input, length, count, output);
    if (layers == 0) return 0;
    size_t colors = unpacked_plane(input + layers, length - layers, count, output + count);
    return colors != 0 && layers + colors == length;
}

size_t vx_encode_pair_runs(const uint8_t *input, size_t count, uint8_t *output, size_t capacity) {
    size_t used = 0;
    for (size_t start = 0; start < count;) {
        const uint8_t *value = input + 2 * start;
        size_t next = start + 1;
        while (next < count && value[0] == input[2 * next] && value[1] == input[2 * next + 1]) ++next;
        unsigned nonzero = (value[0] | value[1]) != 0;
        size_t token = 2 * (next - start - 1) + nonzero;
        do {
            if (used == capacity) return 0;
            output[used++] = (uint8_t)((token & 127) | (token >= 128 ? 128 : 0));
            token >>= 7;
        } while (token);
        if (nonzero) {
            if (capacity - used < 2) return 0;
            output[used++] = value[0];
            output[used++] = value[1];
        }
        start = next;
    }
    return used;
}

int vx_decode_pair_runs(const uint8_t *input, size_t length, uint8_t *output, size_t count) {
    size_t cursor = 0, used = 0;
    while (cursor < length) {
        unsigned token = 0, shift = 0;
        for (;;) {
            if (cursor == length || shift > 14) return 0;
            unsigned b = input[cursor++];
            token |= (b & 127) << shift;
            if (b < 128) break;
            shift += 7;
        }
        size_t run = 1 + (token >> 1);
        if (run > count - used) return 0;
        if (token & 1) {
            if (length - cursor < 2) return 0;
            uint8_t a = input[cursor++], b = input[cursor++];
            for (size_t i = used; i < used + run; ++i) {
                output[2 * i] = a;
                output[2 * i + 1] = b;
            }
        } else {
            memset(output + 2 * used, 0, 2 * run);
        }
        used += run;
    }
    return used == count;
}

#if defined(__aarch64__)
__attribute__((target("crc")))
uint32_t vx_crc32c_hardware(const uint8_t *bytes, size_t count, uint32_t crc) {
    while (count >= 8) {
        uint64_t word;
        memcpy(&word, bytes, 8);
        crc = __crc32cd(crc, word);
        bytes += 8;
        count -= 8;
    }
    while (count > 0) {
        crc = __crc32cb(crc, *bytes);
        bytes += 1;
        count -= 1;
    }
    return crc;
}
#endif
