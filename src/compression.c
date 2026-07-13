/**
 * ftransfer/compression.c
 * Adaptive per-chunk compression using zlib.
 *
 * Two-stage heuristic:
 *   1. Entropy probe – compress the first COMPRESS_PROBE_KB KiB at level 1.
 *      If the probe does not shrink below 90 % of the sample size, skip.
 *   2. Benefit gate  – only use the compressed result when it is strictly
 *      smaller than the original, so we never inflate data.
 */
#include "compression.h"
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define PROBE_RATIO  0.90   /* skip if probe / sample >= this ratio */
#define PROBE_LEVEL  1      /* fast zlib level for the probe */

/* ── Internal probe ──────────────────────────────────────────────────────── */

static int is_likely_compressible(const uint8_t *data, size_t len)
{
    if (len < 64) return 1;   /* too small to test; just try */

    size_t sample_len = len < (size_t)(COMPRESS_PROBE_KB * 1024)
                      ? len
                      : (size_t)(COMPRESS_PROBE_KB * 1024);

    uLongf probe_bound = compressBound((uLong)sample_len);
    uint8_t *probe_buf = malloc(probe_bound);
    if (!probe_buf) return 1;

    uLongf probe_len = probe_bound;
    int rc = compress2(probe_buf, &probe_len, data, (uLong)sample_len, PROBE_LEVEL);
    free(probe_buf);

    if (rc != Z_OK) return 1;
    return (double)probe_len < (double)sample_len * PROBE_RATIO;
}

/* ── Public API ──────────────────────────────────────────────────────────── */

int compress_try(const uint8_t *src, size_t src_len,
                 uint8_t **dst, size_t *dst_len)
{
    *dst     = NULL;
    *dst_len = 0;

    if (!is_likely_compressible(src, src_len))
        return 0;

    uLongf bound = compressBound((uLong)src_len);
    uint8_t *buf = malloc(bound);
    if (!buf) return -1;

    uLongf out = bound;
    if (compress2(buf, &out, src, (uLong)src_len, COMPRESS_LEVEL) != Z_OK
        || out >= (uLongf)src_len)
    {
        free(buf);
        return 0;   /* no benefit */
    }

    *dst     = buf;
    *dst_len = (size_t)out;
    return 1;
}

int compress_decompress(const uint8_t *src, size_t src_len,
                        size_t orig_size, uint8_t **dst)
{
    *dst = malloc(orig_size);
    if (!*dst) return -1;

    uLongf out = (uLongf)orig_size;
    if (uncompress(*dst, &out, src, (uLong)src_len) != Z_OK) {
        free(*dst);
        *dst = NULL;
        return -1;
    }
    return 0;
}
