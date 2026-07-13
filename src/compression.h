/**
 * ftransfer/compression.h
 * Per-chunk zlib compression with adaptive skip heuristic.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define COMPRESS_LEVEL     6      /* zlib level (0-9) */
#define COMPRESS_PROBE_KB  4      /* probe sample size in KiB */

/**
 * Try to compress src[0..src_len).
 *
 * If compression yields a strictly smaller result, *dst is set to a
 * heap-allocated buffer (caller must free), *dst_len is set to the
 * compressed size, and 1 is returned.
 *
 * If compression does not help (incompressible data), *dst is NULL,
 * *dst_len is 0, and 0 is returned.
 *
 * Returns -1 on allocation failure.
 */
int compress_try(const uint8_t *src, size_t src_len,
                 uint8_t **dst, size_t *dst_len);

/**
 * Decompress src[0..src_len) into a buffer of exactly orig_size bytes.
 *
 * *dst is set to a heap-allocated buffer (caller must free).
 * Returns 0 on success, -1 on error (alloc failure or corrupt data).
 */
int compress_decompress(const uint8_t *src, size_t src_len,
                        size_t orig_size,
                        uint8_t **dst);
