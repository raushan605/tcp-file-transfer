/**
 * ftransfer/utils.h
 * Progress bar, human-readable formatters, and logging.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <time.h>

/* ── Formatting helpers ──────────────────────────────────────────────────── */

/** Write "<value> <unit>" into buf (≥ 16 bytes).  Returns buf. */
char *fmt_size    (char *buf, size_t bufsz, uint64_t bytes);
/** Write "<value> <unit>/s" into buf (≥ 20 bytes).  Returns buf. */
char *fmt_speed   (char *buf, size_t bufsz, double   bps);
/** Write "HH:MM:SS" or "MM:SS" into buf (≥ 10 bytes).  Returns buf. */
char *fmt_duration(char *buf, size_t bufsz, double   secs);

/* ── Thread-safe progress bar ────────────────────────────────────────────── */

typedef struct {
    uint64_t total;
    uint64_t current;
    time_t   start;
    int      width;
    char     prefix[32];
    int      closed;
} progress_t;

void progress_init  (progress_t *p, uint64_t total,
                     const char *prefix, int width);
void progress_update(progress_t *p, uint64_t current);
void progress_close (progress_t *p);

/* ── Logging ─────────────────────────────────────────────────────────────── */

typedef enum { LOG_DEBUG = 0, LOG_INFO, LOG_WARN, LOG_ERROR } log_level_t;

extern log_level_t g_log_level;

void ft_log(log_level_t level, const char *fmt, ...);

#define FT_DEBUG(...) ft_log(LOG_DEBUG, __VA_ARGS__)
#define FT_INFO(...)  ft_log(LOG_INFO,  __VA_ARGS__)
#define FT_WARN(...)  ft_log(LOG_WARN,  __VA_ARGS__)
#define FT_ERROR(...) ft_log(LOG_ERROR, __VA_ARGS__)
