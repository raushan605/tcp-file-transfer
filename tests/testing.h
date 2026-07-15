/**
 * tests/testing.h
 * Minimal single-header unit-test framework for ftransfer C tests.
 */
#pragma once
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

static int _pass = 0, _fail = 0;

#define ASSERT_TRUE(cond) do { \
    if (cond) { _pass++; } \
    else { fprintf(stderr, "  FAIL  %s:%d  expected true\n", __FILE__, __LINE__); _fail++; } \
} while(0)

#define ASSERT_FALSE(cond) ASSERT_TRUE(!(cond))

#define ASSERT_EQ(a, b) do { \
    if ((a) == (b)) { _pass++; } \
    else { fprintf(stderr, "  FAIL  %s:%d  %" PRId64 " != %" PRId64 "\n", \
                   __FILE__, __LINE__, (int64_t)(a), (int64_t)(b)); _fail++; } \
} while(0)

#define ASSERT_NEQ(a, b) do { \
    if ((a) != (b)) { _pass++; } \
    else { fprintf(stderr, "  FAIL  %s:%d  expected !=\n", __FILE__, __LINE__); _fail++; } \
} while(0)

#define ASSERT_STR_EQ(a, b) do { \
    if (strcmp((a),(b)) == 0) { _pass++; } \
    else { fprintf(stderr, "  FAIL  %s:%d  \"%s\" != \"%s\"\n", \
                   __FILE__, __LINE__, (a), (b)); _fail++; } \
} while(0)

#define ASSERT_MEM_EQ(a, b, n) do { \
    if (memcmp((a),(b),(n)) == 0) { _pass++; } \
    else { fprintf(stderr, "  FAIL  %s:%d  memory blocks differ\n", __FILE__, __LINE__); _fail++; } \
} while(0)

#define RUN_TEST(fn) do { \
    printf("  %-55s", #fn "..."); fflush(stdout); \
    fn(); \
    printf("OK\n"); \
} while(0)

static int test_summary(void) {
    printf("\n  Results: %d passed, %d failed\n", _pass, _fail);
    return (_fail > 0) ? 1 : 0;
}
