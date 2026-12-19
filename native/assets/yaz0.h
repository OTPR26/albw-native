/* Yaz0 decompression (.szs).  Header: "Yaz0", u32 BE decompressed size, 8 reserved bytes. */
#pragma once
#include <stddef.h>
#include <stdint.h>

int yaz0_is(const uint8_t *src, size_t n);
size_t yaz0_size(const uint8_t *src, size_t n);   /* decompressed size, 0 if not Yaz0 */
/* 0 = ok.  dst must hold yaz0_size() bytes. */
int yaz0_decompress(const uint8_t *src, size_t n, uint8_t *dst, size_t dst_size);
/* The same, but a back-reference longer than the output left is an error (-1). yaz0_decompress clips it; the game's
 * decoder (00115E38) copies all of it, past the end of its buffer, so streams the game will decode are checked this way. */
int yaz0_decompress_exact(const uint8_t *src, size_t n, uint8_t *dst, size_t dst_size);
/* Convenience: if src is Yaz0, returns a malloc'd decompressed copy and its size; otherwise
 * NULL.  (Callers keep the original buffer when the data is not compressed.) */
uint8_t *yaz0_decompress_alloc(const uint8_t *src, size_t n, size_t *out_size);
