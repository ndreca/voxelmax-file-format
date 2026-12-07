#ifndef VX_VOXEL_BYTES_H
#define VX_VOXEL_BYTES_H

#include <stddef.h>
#include <stdint.h>

void vx_voxel_planes(const uint8_t *pairs, size_t count, uint8_t *planes);

void vx_voxel_pairs(const uint8_t *planes, size_t count, uint8_t *pairs);
size_t vx_sparse_planes(const uint8_t *pairs, size_t count, uint8_t *output);
int vx_restore_sparse_planes(const uint8_t *input, size_t count, size_t occupied, uint8_t *pairs);

size_t vx_pack_planes(const uint8_t *input, size_t count, uint8_t *output);
int vx_unpack_planes(const uint8_t *input, size_t length, size_t count, uint8_t *output);

size_t vx_encode_pair_runs(const uint8_t *input, size_t count, uint8_t *output, size_t capacity);
int vx_decode_pair_runs(const uint8_t *input, size_t length, uint8_t *output, size_t count);

#define VX_LZFSE_SLACK 16
const char *vx_lzfse_decode(const uint8_t *src, size_t n, size_t limit, uint8_t **buffer, size_t *capacity, size_t *produced,
                            size_t *end);

#if defined(__aarch64__)
uint32_t vx_crc32c_hardware(const uint8_t *bytes, size_t count, uint32_t crc);
#endif

#endif
