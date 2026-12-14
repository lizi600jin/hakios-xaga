#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Only xaga single-plane M2CS. Caller owns both buffers and must wait for
// decoder completion. Discard the destination on any nonzero return.
int HKExpandM2CS(const uint8_t *src, size_t bytes, uint32_t pitch, uint32_t rows,
                 uint8_t *dst, size_t capacity);
#ifdef __cplusplus
}
#endif
