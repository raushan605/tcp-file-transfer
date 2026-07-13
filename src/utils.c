/**
 * ftransfer/utils.c
 */
#include "utils.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

log_level_t g_log_level = LOG_INFO;

/* ── Formatters ──────────────────────────────────────────────────────────── */

char *fmt_size(char *buf, size_t bufsz, uint64_t bytes)
{
    static const char *units[] = { "B", "KiB", "MiB", "GiB", "TiB" };
    double v = (double)bytes;
    int    u = 0;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; u++; }
    if (u == 0)
        snprintf(buf, bufsz, "%llu B", (unsigned long long)bytes);
    else
        snprintf(buf, bufsz, "%.2f %s", v, units[u]);
    return buf;
}

char *fmt_speed(char *buf, size_t bufsz, double bps)
{
    char tmp[16];
    fmt_size(tmp, sizeof(tmp), (uint64_t)bps);
    snprintf(buf, bufsz, "%s/s", tmp);
    return buf;
}

char *fmt_duration(char *buf, size_t bufsz, double secs)
{
    int s = (int)secs;
    int h = s / 3600; s %= 3600;
    int m = s / 60;   s %= 60;
    if (h)
        snprintf(buf, bufsz, "%02d:%02d:%02d", h, m, s);
    else
        snprintf(buf, bufsz, "%02d:%02d", m, s);
    return buf;
}

/* ── Progress bar ────────────────────────────────────────────────────────── */

void progress_init(progress_t *p, uint64_t total,
                   const char *prefix, int width)
{
    memset(p, 0, sizeof(*p));
    p->total   = total ? total : 1;
    p->start   = time(NULL);
    p->width   = width > 0 ? width : 40;
    p->closed  = 0;
    snprintf(p->prefix, sizeof(p->prefix), "%s", prefix ? prefix : "");
}

void progress_update(progress_t *p, uint64_t current)
{
    if (p->closed) return;
    p->current = current < p->total ? current : p->total;

    double pct    = (double)p->current / (double)p->total;
    int    filled = (int)(pct * p->width);
    double elapsed = difftime(time(NULL), p->start);
    double speed   = elapsed > 0.0 ? (double)p->current / elapsed : 0.0;
    double eta     = speed > 0.0 && p->current < p->total
                   ? (double)(p->total - p->current) / speed : 0.0;

    char   bar[128];
    for (int i = 0; i < p->width && i < 127; i++)
        bar[i] = (i < filled) ? '#' : '-';
    bar[p->width < 127 ? p->width : 127] = '\0';

    char sz[16], sp[20], et[10], el[10];
    fmt_size(sz, sizeof(sz), p->current);
    fmt_speed(sp, sizeof(sp), speed);
    fmt_duration(el, sizeof(el), elapsed);
    fmt_duration(et, sizeof(et), eta);

    fprintf(stderr, "\r%-10s [%s] %5.1f%%  %s  %s  ETA %s   ",
            p->prefix, bar, pct * 100.0, sz, sp, eta > 0.0 ? et : "--:--");
    fflush(stderr);
}

void progress_close(progress_t *p)
{
    if (p->closed) return;
    p->closed = 1;
    progress_update(p, p->total);
    fprintf(stderr, "\n");
    fflush(stderr);
}

/* ── Logging ─────────────────────────────────────────────────────────────── */

void ft_log(log_level_t level, const char *fmt, ...)
{
    if (level < g_log_level) return;

    static const char *names[] = { "DEBUG", "INFO ", "WARN ", "ERROR" };
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char ts[16];
    strftime(ts, sizeof(ts), "%H:%M:%S", tm);

    fprintf(stderr, "%s  %s  ", ts, names[level < 4 ? level : 3]);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    fflush(stderr);
}
