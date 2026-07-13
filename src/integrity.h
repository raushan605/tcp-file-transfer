/**
 * ftransfer/integrity.h
 * SHA-256 (whole-file) and CRC-32 (per-chunk) integrity utilities.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

/* ── SHA-256 ─────────────────────────────────────────────────────────────── */

typedef struct {
    uint32_t state[8];
    uint8_t  buf[64];
    uint64_t total_bits;
    uint32_t buf_used;
} sha256_ctx_t;

void sha256_init  (sha256_ctx_t *ctx);
void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len);
void sha256_final (sha256_ctx_t *ctx, uint8_t digest[32]);

/** Hex-encode a 32-byte digest → 64-char string + NUL. */
void sha256_hex(const uint8_t digest[32], char out[65]);

/**
 * Hash a file by streaming through it in 4 MiB blocks.
 * hex_out must be at least 65 bytes.
 * Returns 0 on success, -1 on I/O error.
 */
int sha256_file(const char *path, char hex_out[65]);

/* ── CRC-32 ──────────────────────────────────────────────────────────────── */

/** Return the standard (IEEE 802.3) CRC-32 of data[0..len). */
uint32_t crc32_compute(const uint8_t *data, size_t len);
