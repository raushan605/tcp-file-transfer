/**
 * tests/test_server_client.c
 * End-to-end integration tests using real localhost TCP sockets.
 *
 * Each test spins up a FileReceiver in a background thread on a random port
 * (port=0 → OS assigns), then transfers a file with FileSender, and verifies
 * that the received file is bit-for-bit identical to the source.
 */
#define _POSIX_C_SOURCE 200809L
#include "../src/server.h"
#include "../src/client.h"
#include "../src/integrity.h"
#include "../src/utils.h"
#include "testing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>

/* ── Test infrastructure ─────────────────────────────────────────────── */

typedef struct {
    server_t    srv;
    pthread_t   thread;
    char        output_dir[256];
} test_server_t;

static void *run_server(void *arg)
{
    server_t *s = (server_t *)arg;
    server_start(s);
    return NULL;
}

static void ts_start(test_server_t *ts, uint64_t max_file_size)
{
    snprintf(ts->output_dir, sizeof(ts->output_dir), "/tmp/ft_recv_%d", (int)getpid());
    mkdir(ts->output_dir, 0755);
    server_init(&ts->srv, "127.0.0.1", 0, ts->output_dir);
    ts->srv.max_file_size = max_file_size;
    pthread_create(&ts->thread, NULL, run_server, &ts->srv);
    server_wait_ready(&ts->srv, 5);
}

static void ts_stop(test_server_t *ts)
{
    server_stop(&ts->srv);
    pthread_join(ts->thread, NULL);
    /* Remove output directory */
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", ts->output_dir);
    (void)system(cmd);
}

static char *make_temp_file(const char *content, size_t len, char *path_out)
{
    strcpy(path_out, "/tmp/ft_src_XXXXXX");
    int fd = mkstemp(path_out);
    if (fd < 0) return NULL;
    size_t written = 0;
    while (written < len) {
        ssize_t w = write(fd, content + written, len - written);
        if (w <= 0) break;
        written += (size_t)w;
    }
    close(fd);
    return path_out;
}

static int files_equal(const char *a, const char *b)
{
    char ha[65], hb[65];
    if (sha256_file(a, ha) != 0 || sha256_file(b, hb) != 0) return 0;
    return strcmp(ha, hb) == 0;
}

static int do_transfer(test_server_t *ts, const char *src,
                        int compress, uint32_t chunk_size, int window)
{
    client_t c;
    client_init(&c, "127.0.0.1", ts->srv.bound_port);
    c.compress    = compress;
    c.chunk_size  = chunk_size;
    c.window_size = window;
    c.timeout     = 15.0;

    if (client_connect(&c) != 0) return -1;

    transfer_stats_t stats;
    char errmsg[512];
    int rc = client_send_file(&c, src, NULL, &stats, errmsg, sizeof(errmsg));
    client_disconnect(&c);
    return rc;
}

/* ── Tests ───────────────────────────────────────────────────────────── */

static void test_empty_file(void)
{
    test_server_t ts;
    ts_start(&ts, 0);

    char src[64];
    make_temp_file("", 0, src);

    int rc = do_transfer(&ts, src, 0, 256*1024, 4);
    ASSERT_EQ(rc, 0);

    /* Verify dest exists and is empty */
    char dest[512];
    snprintf(dest, sizeof(dest), "%s/%s",
             ts.output_dir, src + strlen("/tmp/"));
    /* basename */
    const char *bn = src;
    for (const char *p = src; *p; p++) if (*p == '/') bn = p + 1;
    snprintf(dest, sizeof(dest), "%s/%s", ts.output_dir, bn);

    struct stat st;
    ASSERT_EQ(stat(dest, &st), 0);
    ASSERT_EQ(st.st_size, 0);

    unlink(src);
    ts_stop(&ts);
}

static void test_small_file(void)
{
    test_server_t ts;
    ts_start(&ts, 0);

    const char *data = "Hello, ftransfer! This is a small test file.\n";
    char src[64];
    make_temp_file(data, strlen(data), src);

    int rc = do_transfer(&ts, src, 0, 256*1024, 4);
    ASSERT_EQ(rc, 0);

    const char *bn = src;
    for (const char *p = src; *p; p++) if (*p == '/') bn = p + 1;
    char dest[512];
    snprintf(dest, sizeof(dest), "%s/%s", ts.output_dir, bn);
    ASSERT_TRUE(files_equal(src, dest));

    unlink(src);
    ts_stop(&ts);
}

static void test_multi_chunk_file(void)
{
    test_server_t ts;
    ts_start(&ts, 0);

    /* 3 × 64 KiB = 192 KiB, chunk_size = 64 KiB → 3 chunks */
    size_t len = 3 * 64 * 1024;
    char *data = (char *)malloc(len);
    for (size_t i = 0; i < len; i++) data[i] = (char)(i & 0xFF);

    char src[64];
    make_temp_file(data, len, src);
    free(data);

    int rc = do_transfer(&ts, src, 0, 64*1024, 4);
    ASSERT_EQ(rc, 0);

    const char *bn = src;
    for (const char *p = src; *p; p++) if (*p == '/') bn = p + 1;
    char dest[512];
    snprintf(dest, sizeof(dest), "%s/%s", ts.output_dir, bn);
    ASSERT_TRUE(files_equal(src, dest));

    unlink(src);
    ts_stop(&ts);
}

static void test_with_compression(void)
{
    test_server_t ts;
    ts_start(&ts, 0);

    /* Repetitive data compresses well */
    size_t len = 512 * 1024;
    char *data = (char *)malloc(len);
    memset(data, 'Z', len);

    char src[64];
    make_temp_file(data, len, src);
    free(data);

    int rc = do_transfer(&ts, src, 1 /*compress*/, 128*1024, 4);
    ASSERT_EQ(rc, 0);

    const char *bn = src;
    for (const char *p = src; *p; p++) if (*p == '/') bn = p + 1;
    char dest[512];
    snprintf(dest, sizeof(dest), "%s/%s", ts.output_dir, bn);
    ASSERT_TRUE(files_equal(src, dest));

    unlink(src);
    ts_stop(&ts);
}

static void test_sliding_window(void)
{
    test_server_t ts;
    ts_start(&ts, 0);

    /* 4 MiB with window=8 to exercise pipelining */
    size_t len = 4 * 1024 * 1024;
    char *data = (char *)malloc(len);
    for (size_t i = 0; i < len; i++) data[i] = (char)(i * 7 + 3);

    char src[64];
    make_temp_file(data, len, src);
    free(data);

    int rc = do_transfer(&ts, src, 0, 256*1024, 8);
    ASSERT_EQ(rc, 0);

    const char *bn = src;
    for (const char *p = src; *p; p++) if (*p == '/') bn = p + 1;
    char dest[512];
    snprintf(dest, sizeof(dest), "%s/%s", ts.output_dir, bn);
    ASSERT_TRUE(files_equal(src, dest));

    unlink(src);
    ts_stop(&ts);
}

static void test_server_rejects_oversized(void)
{
    test_server_t ts;
    ts_start(&ts, 512);   /* max 512 bytes */

    const char *data = "this file is 1024 bytes long ... padding padding padding"
                       "padding padding padding padding padding padding padding pa"
                       "dding padding padding padding padding padding padding padd"
                       "ing padding padding padding padding padding padding padding"
                       "padding padding padding padding padding padding padding pad"
                       "ding padding padding padding padding padding padding paddin"
                       "g padding padding padding padding padding padding padding p"
                       "adding padding padding padding padding padding padding padd"
                       "ing padding padding padding padding padding padding padding"
                       "padding padding padding padding padding padding padding ppp";
    char src[64];
    make_temp_file(data, strlen(data), src);

    int rc = do_transfer(&ts, src, 0, 256*1024, 4);
    ASSERT_EQ(rc, -1);   /* must fail */

    unlink(src);
    ts_stop(&ts);
}

/* ── main ────────────────────────────────────────────────────────────── */

int main(void)
{
    g_log_level = LOG_WARN;   /* suppress INFO during tests */
    printf("=== test_server_client ===\n");
    RUN_TEST(test_empty_file);
    RUN_TEST(test_small_file);
    RUN_TEST(test_multi_chunk_file);
    RUN_TEST(test_with_compression);
    RUN_TEST(test_sliding_window);
    RUN_TEST(test_server_rejects_oversized);
    return test_summary();
}
