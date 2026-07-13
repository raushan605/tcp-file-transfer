/**
 * ftransfer/integrity.c
 * SHA-256 (FIPS 180-4) and CRC-32 (IEEE 802.3) implementations.
 * No external dependencies — standard C99 only.
 */
#include "integrity.h"
#include <stdio.h>
#include <string.h>

/* ── SHA-256 ─────────────────────────────────────────────────────────────── */

static const uint32_t K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static const uint32_t H0[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
};

#define ROTR32(x, n) (((x) >> (n)) | ((x) << (32u - (n))))
#define CH(x,y,z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x,y,z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define EP0(x)     (ROTR32(x,2)  ^ ROTR32(x,13) ^ ROTR32(x,22))
#define EP1(x)     (ROTR32(x,6)  ^ ROTR32(x,11) ^ ROTR32(x,25))
#define SIG0(x)    (ROTR32(x,7)  ^ ROTR32(x,18) ^ ((x) >> 3))
#define SIG1(x)    (ROTR32(x,17) ^ ROTR32(x,19) ^ ((x) >> 10))

static void sha256_transform(uint32_t state[8], const uint8_t block[64])
{
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;

    for (int i = 0; i < 16; i++) {
        int j = i * 4;
        w[i] = ((uint32_t)block[j]     << 24)
             | ((uint32_t)block[j + 1] << 16)
             | ((uint32_t)block[j + 2] <<  8)
             |  (uint32_t)block[j + 3];
    }
    for (int i = 16; i < 64; i++)
        w[i] = SIG1(w[i-2]) + w[i-7] + SIG0(w[i-15]) + w[i-16];

    a = state[0]; b = state[1]; c = state[2]; d = state[3];
    e = state[4]; f = state[5]; g = state[6]; h = state[7];

    for (int i = 0; i < 64; i++) {
        t1 = h + EP1(e) + CH(e,f,g) + K[i] + w[i];
        t2 = EP0(a) + MAJ(a,b,c);
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

void sha256_init(sha256_ctx_t *ctx)
{
    memcpy(ctx->state, H0, sizeof(H0));
    ctx->total_bits = 0;
    ctx->buf_used   = 0;
}

void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len)
{
    ctx->total_bits += (uint64_t)len * 8;
    while (len > 0) {
        uint32_t space = 64 - ctx->buf_used;
        uint32_t take  = (len < space) ? (uint32_t)len : space;
        memcpy(ctx->buf + ctx->buf_used, data, take);
        ctx->buf_used += take;
        data += take;
        len  -= take;
        if (ctx->buf_used == 64) {
            sha256_transform(ctx->state, ctx->buf);
            ctx->buf_used = 0;
        }
    }
}

void sha256_final(sha256_ctx_t *ctx, uint8_t digest[32])
{
    uint8_t pad[64];
    uint32_t used = ctx->buf_used;

    /* Append 0x80 then zeros, leaving 8 bytes for the length. */
    memcpy(pad, ctx->buf, used);
    pad[used++] = 0x80;
    if (used > 56) {
        memset(pad + used, 0, 64 - used);
        sha256_transform(ctx->state, pad);
        used = 0;
    }
    memset(pad + used, 0, 56 - used);

    /* Append bit length (big-endian 64-bit). */
    uint64_t bits = ctx->total_bits;
    for (int i = 7; i >= 0; i--) { pad[56 + i] = (uint8_t)(bits & 0xFF); bits >>= 8; }

    sha256_transform(ctx->state, pad);

    /* Serialise state (big-endian). */
    for (int i = 0; i < 8; i++) {
        digest[i*4+0] = (uint8_t)(ctx->state[i] >> 24);
        digest[i*4+1] = (uint8_t)(ctx->state[i] >> 16);
        digest[i*4+2] = (uint8_t)(ctx->state[i] >>  8);
        digest[i*4+3] = (uint8_t)(ctx->state[i]       );
    }
}

void sha256_hex(const uint8_t digest[32], char out[65])
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i*2+0] = hex[digest[i] >> 4];
        out[i*2+1] = hex[digest[i] & 0xF];
    }
    out[64] = '\0';
}

int sha256_file(const char *path, char hex_out[65])
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;

    sha256_ctx_t ctx;
    sha256_init(&ctx);

    uint8_t buf[4 * 1024 * 1024];   /* 4 MiB read buffer */
    size_t  n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        sha256_update(&ctx, buf, n);

    int err = ferror(f);
    fclose(f);
    if (err) return -1;

    uint8_t digest[32];
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex_out);
    return 0;
}

/* ── CRC-32 (IEEE 802.3, reflected polynomial 0xEDB88320) ───────────────── */

static uint32_t crc_table[256];
static int      crc_table_ready = 0;

static void make_crc_table(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++)
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crc_table[n] = c;
    }
    crc_table_ready = 1;
}

uint32_t crc32_compute(const uint8_t *data, size_t len)
{
    if (!crc_table_ready) make_crc_table();
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = crc_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}
