/**
 * tests/test_compression.c
 */
#include "../src/compression.h"
#include "testing.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void test_compress_repetitive(void)
{
    /* Highly repetitive data must compress to a smaller size */
    size_t len = 4096;
    uint8_t *data = (uint8_t *)malloc(len);
    memset(data, 'A', len);

    uint8_t *out = NULL;
    size_t   out_len = 0;
    int r = compress_try(data, len, &out, &out_len);
    ASSERT_EQ(r, 1);
    ASSERT_TRUE(out != NULL);
    ASSERT_TRUE(out_len < len);

    free(out);
    free(data);
}

static void test_compress_random_not_compressed(void)
{
    /* Random-ish pattern (incrementing bytes) should not compress beneficially
       when len is large enough that the entropy probe fires */
    size_t len = 8192;
    uint8_t *data = (uint8_t *)malloc(len);
    /* Create highly varying pattern */
    for (size_t i = 0; i < len; i++)
        data[i] = (uint8_t)(i * 6700417u >> 1);   /* pseudo-random mixing */

    uint8_t *out = NULL;
    size_t   out_len = 0;
    int r = compress_try(data, len, &out, &out_len);
    /* Either skipped (r==0) or benefit gate fired (r==1 but out_len < len) */
    if (r == 1) {
        ASSERT_TRUE(out_len < len);
        free(out);
    } else {
        ASSERT_EQ(r, 0);
        ASSERT_TRUE(out == NULL);
    }
    free(data);
}

static void test_compress_never_inflates(void)
{
    /* compress_try must never return a result larger than the input */
    const char *samples[] = {
        "hello world hello world hello world",
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "The quick brown fox jumps over the lazy dog",
        NULL
    };
    for (int i = 0; samples[i]; i++) {
        size_t len = strlen(samples[i]);
        uint8_t *out = NULL;
        size_t out_len = 0;
        int r = compress_try((const uint8_t *)samples[i], len, &out, &out_len);
        if (r == 1) {
            ASSERT_TRUE(out_len < len);
            free(out);
        } else {
            ASSERT_EQ(r, 0);
        }
    }
}

static void test_decompress_round_trip(void)
{
    /* Use 1 KiB of repetitive bytes that are guaranteed to compress */
    uint8_t src[1024];
    for (size_t i = 0; i < sizeof(src); i++) src[i] = (uint8_t)(i & 0x0F); /* pattern */
    size_t src_len = sizeof(src);

    uint8_t *compressed = NULL;
    size_t   comp_len   = 0;
    int r = compress_try(src, src_len, &compressed, &comp_len);
    ASSERT_EQ(r, 1);   /* pattern data must compress */
    if (r != 1) return;

    uint8_t *recovered = NULL;
    ASSERT_EQ(compress_decompress(compressed, comp_len, src_len, &recovered), 0);
    ASSERT_TRUE(recovered != NULL);
    if (recovered) {
        ASSERT_MEM_EQ(recovered, src, src_len);
        free(recovered);
    }
    free(compressed);
}

static void test_decompress_large(void)
{
    size_t len = 1024 * 1024;   /* 1 MiB of zeros */
    uint8_t *data = (uint8_t *)calloc(len, 1);

    uint8_t *compressed = NULL;
    size_t   comp_len   = 0;
    ASSERT_EQ(compress_try(data, len, &compressed, &comp_len), 1);
    ASSERT_TRUE(comp_len < len);

    uint8_t *recovered = NULL;
    ASSERT_EQ(compress_decompress(compressed, comp_len, len, &recovered), 0);
    ASSERT_MEM_EQ(recovered, data, len);

    free(data);
    free(compressed);
    free(recovered);
}

static void test_decompress_invalid(void)
{
    const uint8_t garbage[] = "this is not valid zlib data!!!!";
    uint8_t *out = NULL;
    int r = compress_decompress(garbage, sizeof(garbage)-1, 1024, &out);
    ASSERT_EQ(r, -1);
    ASSERT_TRUE(out == NULL);
}

int main(void)
{
    printf("=== test_compression ===\n");
    RUN_TEST(test_compress_repetitive);
    RUN_TEST(test_compress_random_not_compressed);
    RUN_TEST(test_compress_never_inflates);
    RUN_TEST(test_decompress_round_trip);
    RUN_TEST(test_decompress_large);
    RUN_TEST(test_decompress_invalid);
    return test_summary();
}
