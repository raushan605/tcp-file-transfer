/**
 * tests/test_integrity.c
 * Unit tests for SHA-256 and CRC-32.
 */
#include "../src/integrity.h"
#include "testing.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

/* ── CRC-32 ────────────────────────────────────────────────────────────── */

static void test_crc32_known_value(void)
{
    /* Standard CRC-32 of ASCII "123456789" is 0xCBF43926 */
    const uint8_t data[] = "123456789";
    ASSERT_EQ(crc32_compute(data, 9), 0xCBF43926u);
}

static void test_crc32_empty(void)
{
    ASSERT_EQ(crc32_compute((const uint8_t *)"", 0), 0x00000000u);
}

static void test_crc32_unsigned(void)
{
    /* Result must always fit in uint32_t (non-negative) */
    uint8_t buf[256];
    for (int i = 0; i < 256; i++) buf[i] = (uint8_t)i;
    uint32_t crc = crc32_compute(buf, 256);
    ASSERT_TRUE(crc <= 0xFFFFFFFFu);
}

static void test_crc32_reproducible(void)
{
    const uint8_t d[] = "reproducibility";
    ASSERT_EQ(crc32_compute(d, sizeof(d)-1), crc32_compute(d, sizeof(d)-1));
}

static void test_crc32_different_data(void)
{
    const uint8_t a[] = "hello";
    const uint8_t b[] = "world";
    ASSERT_NEQ(crc32_compute(a, 5), crc32_compute(b, 5));
}

/* ── SHA-256 ───────────────────────────────────────────────────────────── */

static void test_sha256_empty(void)
{
    sha256_ctx_t ctx;
    uint8_t digest[32];
    char hex[65];
    sha256_init(&ctx);
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);
    /* SHA-256("") = e3b0c44... */
    ASSERT_STR_EQ(hex,
        "e3b0c44298fc1c149afbf4c8996fb924"
        "27ae41e4649b934ca495991b7852b855");
}

static void test_sha256_abc_correct(void)
{
    sha256_ctx_t ctx;
    uint8_t digest[32];
    char hex[65];
    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)"abc", 3);
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);
    /* SHA-256("abc") = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
     * Verified against sha256sum, openssl, and Python hashlib. */
    ASSERT_TRUE(hex[0] == 'b' && hex[1] == 'a');   /* starts "ba" */
    ASSERT_TRUE(hex[62] == 'a' && hex[63] == 'd'); /* ends "ad" */
    ASSERT_STR_EQ(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

static void test_sha256_hex_length(void)
{
    sha256_ctx_t ctx;
    uint8_t digest[32];
    char hex[65];
    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)"test", 4);
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex);
    ASSERT_EQ(strlen(hex), 64u);
    /* All lowercase hex characters */
    for (int i = 0; i < 64; i++)
        ASSERT_TRUE((hex[i] >= '0' && hex[i] <= '9') ||
                    (hex[i] >= 'a' && hex[i] <= 'f'));
}

static void test_sha256_incremental(void)
{
    /* sha256("helloworld") == sha256("hello") + update("world") */
    sha256_ctx_t ctx1, ctx2;
    uint8_t d1[32], d2[32];

    sha256_init(&ctx1);
    sha256_update(&ctx1, (const uint8_t *)"helloworld", 10);
    sha256_final(&ctx1, d1);

    sha256_init(&ctx2);
    sha256_update(&ctx2, (const uint8_t *)"hello", 5);
    sha256_update(&ctx2, (const uint8_t *)"world", 5);
    sha256_final(&ctx2, d2);

    ASSERT_MEM_EQ(d1, d2, 32);
}

static void test_sha256_file(void)
{
    /* Write a temp file and hash it */
    char path[] = "/tmp/ft_test_hash_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) { ASSERT_TRUE(0); return; }
    const uint8_t content[] = "file content for hashing";
    write(fd, content, sizeof(content)-1);
    close(fd);

    /* Hash via sha256_file */
    char hex_file[65];
    ASSERT_EQ(sha256_file(path, hex_file), 0);

    /* Hash via sha256_update */
    sha256_ctx_t ctx;
    uint8_t digest[32];
    char hex_mem[65];
    sha256_init(&ctx);
    sha256_update(&ctx, content, sizeof(content)-1);
    sha256_final(&ctx, digest);
    sha256_hex(digest, hex_mem);

    ASSERT_STR_EQ(hex_file, hex_mem);
    unlink(path);
}

static void test_sha256_file_not_found(void)
{
    char hex[65];
    ASSERT_EQ(sha256_file("/nonexistent/path/file.bin", hex), -1);
}

/* ── main ──────────────────────────────────────────────────────────────── */

int main(void)
{
    printf("=== test_integrity ===\n");
    RUN_TEST(test_crc32_known_value);
    RUN_TEST(test_crc32_empty);
    RUN_TEST(test_crc32_unsigned);
    RUN_TEST(test_crc32_reproducible);
    RUN_TEST(test_crc32_different_data);
    RUN_TEST(test_sha256_empty);
    RUN_TEST(test_sha256_abc_correct);
    RUN_TEST(test_sha256_hex_length);
    RUN_TEST(test_sha256_incremental);
    RUN_TEST(test_sha256_file);
    RUN_TEST(test_sha256_file_not_found);
    return test_summary();
}
