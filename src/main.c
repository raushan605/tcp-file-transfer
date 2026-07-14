/**
 * ftransfer/main.c
 * CLI entry point.
 *
 * Usage:
 *   ftransfer send    --host HOST [--port 5001] --file PATH [options]
 *   ftransfer receive [--host 0.0.0.0] [--port 5001] --output-dir DIR [options]
 */
#define _POSIX_C_SOURCE 200809L
#include "client.h"
#include "server.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Argument helpers ────────────────────────────────────────────────────── */

/** Parse size strings like "4M", "256K", "2G" or plain integers. */
static uint64_t parse_size(const char *s)
{
    char *end;
    uint64_t v = strtoull(s, &end, 10);
    if (end == s) return 0;
    switch (*end | 0x20) {   /* lower-case */
        case 'k': return v * 1024;
        case 'm': return v * 1024 * 1024;
        case 'g': return v * 1024 * 1024 * 1024ULL;
        default:  return v;
    }
}

/** Parse a TCP port number (1–65535).  Returns -1 on invalid input. */
static int parse_port(const char *s)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < 1 || v > 65535) {
        fprintf(stderr, "Error: invalid port '%s' (must be 1-65535)\n", s);
        return -1;
    }
    return (int)v;
}

/** Parse a positive integer (window size, etc.).  Returns -1 on error. */
static int parse_int_positive(const char *s, const char *name)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < 1 || v > 1000000) {
        fprintf(stderr, "Error: invalid value for %s: '%s'\n", name, s);
        return -1;
    }
    return (int)v;
}

/** Parse a positive double (timeout).  Returns -1.0 on error. */
static double parse_double_positive(const char *s, const char *name)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end != '\0' || v <= 0.0) {
        fprintf(stderr, "Error: invalid value for %s: '%s'\n", name, s);
        return -1.0;
    }
    return v;
}

static void usage_send(void)
{
    fprintf(stderr,
        "Usage: ftransfer send [options]\n"
        "\n"
        "Required:\n"
        "  --host HOST          Receiver hostname or IP\n"
        "  --file PATH          Local file to transfer\n"
        "\n"
        "Optional:\n"
        "  --port PORT          TCP port (default: 5001)\n"
        "  --name NAME          Override filename seen by server\n"
        "  --chunk-size SIZE    e.g. 512K, 2M  (default: 1M)\n"
        "  --window-size N      Sliding-window width (default: 8)\n"
        "  --no-compress        Disable compression\n"
        "  --timeout SECS       Socket idle timeout (default: 60)\n"
        "  --log-level LEVEL    debug|info|warn|error (default: info)\n"
    );
}

static void usage_receive(void)
{
    fprintf(stderr,
        "Usage: ftransfer receive [options]\n"
        "\n"
        "Required:\n"
        "  --output-dir DIR     Directory to save received files\n"
        "\n"
        "Optional:\n"
        "  --host HOST          Interface to bind (default: 0.0.0.0)\n"
        "  --port PORT          TCP port (default: 5001)\n"
        "  --max-file-size SIZE e.g. 16G (default: no limit)\n"
        "  --overwrite          Overwrite existing files\n"
        "  --timeout SECS       Per-connection timeout (default: 60)\n"
        "  --log-level LEVEL    debug|info|warn|error (default: info)\n"
    );
}

/* ── cmd_send ────────────────────────────────────────────────────────────── */

static int cmd_send(int argc, char *argv[])
{
    client_t c;
    client_init(&c, "", 5001);

    char filepath[4096]    = "";
    char remote_name[512]  = "";
    char log_level[16]     = "info";

    for (int i = 1; i < argc; i++) {
#define NEXTARG (i + 1 < argc ? argv[++i] : NULL)
        const char *nxt;
        if      (!strcmp(argv[i], "--host")        && (nxt = NEXTARG)) snprintf(c.host,    sizeof(c.host),    "%s", nxt);
        else if (!strcmp(argv[i], "--file")        && (nxt = NEXTARG)) snprintf(filepath,  sizeof(filepath),   "%s", nxt);
        else if (!strcmp(argv[i], "--name")        && (nxt = NEXTARG)) snprintf(remote_name, sizeof(remote_name), "%s", nxt);
        else if (!strcmp(argv[i], "--log-level")   && (nxt = NEXTARG)) snprintf(log_level, sizeof(log_level), "%s", nxt);
        else if (!strcmp(argv[i], "--no-compress"))  c.compress = 0;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage_send(); return 0; }
        else if (!strcmp(argv[i], "--port") && (nxt = NEXTARG)) {
            int p = parse_port(nxt); if (p < 0) return 1; c.port = p;
        } else if (!strcmp(argv[i], "--window-size") && (nxt = NEXTARG)) {
            int w = parse_int_positive(nxt, "--window-size"); if (w < 0) return 1; c.window_size = w;
        } else if (!strcmp(argv[i], "--chunk-size") && (nxt = NEXTARG)) {
            uint64_t cs = parse_size(nxt); if (!cs) { fprintf(stderr, "Error: invalid --chunk-size\n"); return 1; } c.chunk_size = (uint32_t)(cs > UINT32_MAX ? UINT32_MAX : cs);
        } else if (!strcmp(argv[i], "--timeout") && (nxt = NEXTARG)) {
            double t = parse_double_positive(nxt, "--timeout"); if (t < 0) return 1; c.timeout = t;
        }
#undef NEXTARG
    }

    /* Apply log level */
    if      (!strcmp(log_level, "debug")) g_log_level = LOG_DEBUG;
    else if (!strcmp(log_level, "warn"))  g_log_level = LOG_WARN;
    else if (!strcmp(log_level, "error")) g_log_level = LOG_ERROR;

    if (!c.host[0] || !filepath[0]) {
        fprintf(stderr, "Error: --host and --file are required.\n\n");
        usage_send();
        return 1;
    }

    if (client_connect(&c) != 0) {
        fprintf(stderr, "Error: Cannot connect to %s:%d\n", c.host, c.port);
        return 1;
    }

    transfer_stats_t stats;
    char errmsg[512] = "";
    int rc = client_send_file(&c, filepath, remote_name[0] ? remote_name : NULL,
                               &stats, errmsg, sizeof(errmsg));
    client_disconnect(&c);

    if (rc != 0) {
        fprintf(stderr, "Transfer failed: %s\n", errmsg);
        return 1;
    }

    char sz[16], sp[24];
    fmt_size(sz, sizeof(sz), stats.bytes_sent);
    fmt_speed(sp, sizeof(sp), stats.speed);

    printf("\nTransfer complete\n"
           "  Sent:          %s\n"
           "  Chunks:        %u\n"
           "  Retransmits:   %u\n"
           "  Duration:      %.2f s\n"
           "  Avg speed:     %s\n",
           sz, stats.chunks, stats.retransmits, stats.elapsed, sp);
    return 0;
}

/* ── cmd_receive ─────────────────────────────────────────────────────────── */

static int cmd_receive(int argc, char *argv[])
{
    server_t s;
    server_init(&s, "0.0.0.0", 5001, ".");

    char log_level[16] = "info";

    for (int i = 1; i < argc; i++) {
#define NEXTARG (i + 1 < argc ? argv[++i] : NULL)
        const char *nxt;
        if      (!strcmp(argv[i], "--host")         && (nxt = NEXTARG)) snprintf(s.host,       sizeof(s.host),       "%s", nxt);
        else if (!strcmp(argv[i], "--output-dir")   && (nxt = NEXTARG)) snprintf(s.output_dir, sizeof(s.output_dir), "%s", nxt);
        else if (!strcmp(argv[i], "--max-file-size")&& (nxt = NEXTARG)) s.max_file_size = parse_size(nxt);
        else if (!strcmp(argv[i], "--log-level")    && (nxt = NEXTARG)) snprintf(log_level, sizeof(log_level), "%s", nxt);
        else if (!strcmp(argv[i], "--overwrite"))     s.overwrite = 1;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage_receive(); return 0; }
        else if (!strcmp(argv[i], "--port") && (nxt = NEXTARG)) {
            int p = parse_port(nxt); if (p < 0) return 1; s.port = p;
        } else if (!strcmp(argv[i], "--timeout") && (nxt = NEXTARG)) {
            double t = parse_double_positive(nxt, "--timeout"); if (t < 0) return 1; s.timeout = t;
        }
#undef NEXTARG
    }

    if (!strcmp(log_level, "debug")) g_log_level = LOG_DEBUG;
    else if (!strcmp(log_level, "warn"))  g_log_level = LOG_WARN;
    else if (!strcmp(log_level, "error")) g_log_level = LOG_ERROR;

    if (!s.output_dir[0] || !strcmp(s.output_dir, "")) {
        fprintf(stderr, "Error: --output-dir is required.\n\n");
        usage_receive();
        return 1;
    }

    return server_start(&s);
}

/* ── main ────────────────────────────────────────────────────────────────── */

int main(int argc, char *argv[])
{
    if (argc < 2) {
        fprintf(stderr, "Usage: ftransfer <send|receive> [options]\n"
                        "       ftransfer send --help\n"
                        "       ftransfer receive --help\n");
        return 1;
    }

    if (strcmp(argv[1], "send") == 0)
        return cmd_send(argc - 1, argv + 1);

    if (strcmp(argv[1], "receive") == 0)
        return cmd_receive(argc - 1, argv + 1);

    fprintf(stderr, "Unknown command: %s\n", argv[1]);
    return 1;
}
