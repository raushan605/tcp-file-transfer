/**
 * ftransfer/server.c
 * TCP file receiver.
 *
 * Each incoming connection is handled by a dedicated daemon-style thread.
 * The file is written to <name>.part during transfer and atomically renamed
 * to its final name only after SHA-256 verification succeeds.
 */
#define _POSIX_C_SOURCE 200809L
#include "server.h"
#include "protocol.h"
#include "integrity.h"
#include "compression.h"
#include "utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <limits.h>    /* NAME_MAX */
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/time.h>

#define MAX_OOO_BUF    64     /* maximum buffered out-of-order chunks */

/* ── Out-of-order chunk buffer ───────────────────────────────────────────── */
typedef struct {
    uint32_t chunk_id;
    uint8_t *data;
    uint32_t size;
} ooo_entry_t;

/* ── Per-connection handler args ─────────────────────────────────────────── */
typedef struct {
    int         fd;
    char        peer_ip[INET_ADDRSTRLEN];
    server_t   *srv;
} conn_args_t;

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static void safe_rename(const char *src, const char *dst)
{
    /* rename() is atomic on POSIX. */
    if (rename(src, dst) != 0)
        FT_WARN("rename %s → %s failed: %s", src, dst, strerror(errno));
}

/** Sanitise filename: strip path components, reject traversal / unsafe chars. */
static int sanitise_filename(const char *raw, char *out, size_t outsz)
{
    if (!raw || !*raw) return -1;

    /* Take only the basename. */
    const char *p = raw + strlen(raw);
    while (p > raw && *(p-1) != '/' && *(p-1) != '\\') p--;

    if (*p == '\0' || strcmp(p, ".") == 0 || strcmp(p, "..") == 0)
        return -1;
    if (*p == '.')        /* hidden file */
        return -1;

    /* Enforce OS filename length limit */
    if (strlen(p) > NAME_MAX)
        return -1;

    for (const char *c = p; *c; c++)
        if (*c == '/' || *c == '\\' || *c == ':' || *c == '*' ||
            *c == '?' || *c == '"'  || *c == '<'  || *c == '>' || *c == '|')
            return -1;

    snprintf(out, outsz, "%s", p);
    return 0;
}

/** Write buffered OOO chunk at chunk_id == next_write, returning bytes written. */
static uint32_t ooo_flush(ooo_entry_t *buf, int *count, uint32_t next_write,
                           int file_fd)
{
    uint32_t total = 0;
    int found = 1;
    while (found) {
        found = 0;
        for (int i = 0; i < *count; i++) {
            if (buf[i].chunk_id == next_write) {
                if (write(file_fd, buf[i].data, buf[i].size) < 0) { /* best-effort */ }
                total += buf[i].size;
                free(buf[i].data);
                buf[i] = buf[--(*count)];   /* swap with last */
                found = 1;
                next_write++;
                break;
            }
        }
    }
    return total;
}

/* ── Core file reception ─────────────────────────────────────────────────── */

static void receive_file(int fd, const char *peer_ip, server_t *srv)
{
    proto_msg_t msg;
    char json[2048];

    /* ── Phase 1: Handshake ─────────────────────────────────────────────── */
    if (proto_recv(fd, &msg) != FT_OK) return;
    if (msg.type != MSG_HELLO) {
        proto_msg_free(&msg);
        proto_send_error(fd, 1, "Expected HELLO");
        return;
    }
    int64_t cli_chunk_size  = 1 << 20;
    int64_t cli_window_size = 8;
    int     cli_compress    = 0;
    json_get_i64 ((char *)msg.payload, "chunk_size",  &cli_chunk_size);
    json_get_i64 ((char *)msg.payload, "window_size", &cli_window_size);
    json_get_bool((char *)msg.payload, "compress",    &cli_compress);
    proto_msg_free(&msg);

    /* Cap negotiated values */
    uint32_t chunk_size  = (uint32_t)(cli_chunk_size  > 0 && cli_chunk_size  <= (64 << 20) ? cli_chunk_size  : (1 << 20));
    int      window_size = (int)     (cli_window_size > 0 && cli_window_size <= 64          ? cli_window_size : 8);
    int      use_compress = cli_compress;

    snprintf(json, sizeof(json),
             "{\"status\":\"ok\",\"chunk_size\":%u,\"window_size\":%d,\"compress\":%s}",
             chunk_size, window_size, use_compress ? "true" : "false");
    if (proto_send_json(fd, MSG_HELLO_ACK, json) != FT_OK) return;

    /* ── Phase 2: File metadata ─────────────────────────────────────────── */
    if (proto_recv(fd, &msg) != FT_OK) return;
    if (msg.type != MSG_FILE_INFO) {
        proto_msg_free(&msg);
        proto_send_error(fd, 1, "Expected FILE_INFO");
        return;
    }

    char raw_name[512]  = "";
    char expected_hash[65] = "";
    uint64_t file_size    = 0;
    int64_t  total_chunks_i = 0;
    int64_t  recv_chunk_size_i = (int64_t)chunk_size;

    json_get_str((char *)msg.payload, "filename",     raw_name,      sizeof(raw_name));
    json_get_u64((char *)msg.payload, "file_size",    &file_size);
    json_get_i64((char *)msg.payload, "total_chunks", &total_chunks_i);
    json_get_str((char *)msg.payload, "sha256",       expected_hash, sizeof(expected_hash));
    json_get_i64((char *)msg.payload, "chunk_size",   &recv_chunk_size_i);
    proto_msg_free(&msg);

    uint32_t total_chunks    = (uint32_t)(total_chunks_i > 0 ? total_chunks_i : 0);
    (void)recv_chunk_size_i; /* negotiated but unused in current impl */

    char filename[512];
    if (sanitise_filename(raw_name, filename, sizeof(filename)) != 0) {
        proto_send_error(fd, 4, "Unsafe filename");
        return;
    }

    /* Size limit */
    if (srv->max_file_size > 0 && file_size > srv->max_file_size) {
        char errmsg[128];
        snprintf(errmsg, sizeof(errmsg), "File too large (%llu bytes)",
                 (unsigned long long)file_size);
        proto_send_error(fd, 2, errmsg);
        return;
    }

    char temp_path[8192], final_path[8192];
    snprintf(temp_path,  sizeof(temp_path),  "%s/%s.part", srv->output_dir, filename);
    snprintf(final_path, sizeof(final_path), "%s/%s",      srv->output_dir, filename);

    snprintf(json, sizeof(json), "{\"status\":\"ok\",\"resume_from\":0}");
    if (proto_send_json(fd, MSG_FILE_READY, json) != FT_OK) return;

    FT_INFO("Receiving %s (%llu bytes) from %s",
            filename, (unsigned long long)file_size, peer_ip);

    /* ── Phase 3: Receive chunks ────────────────────────────────────────── */
    int file_fd = open(temp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (file_fd < 0) {
        proto_send_error(fd, 3, "Cannot create temp file");
        return;
    }

    ooo_entry_t ooo[MAX_OOO_BUF];
    int         ooo_count  = 0;
    uint32_t    next_write = 0;
    uint64_t    bytes_written = 0;

    /* Track received IDs to handle duplicates (set: sorted array) */
    /* We only need to know if chunk_id < next_write (already written) */

    progress_t prog;
    progress_init(&prog, total_chunks ? total_chunks : 1, "Receiving", 40);

    int  ok = 1;
    int  transfer_complete_seen = 0;
    char complete_hash[65] = "";

    while (ok && next_write < total_chunks) {
        if (proto_recv(fd, &msg) != FT_OK) { ok = 0; break; }

        if (msg.type == MSG_CHUNK) {
            if (msg.payload_len < (uint32_t)PROTO_CHUNK_PRE) {
                proto_msg_free(&msg);
                continue;
            }
            uint8_t *pay = msg.payload;
            uint32_t chunk_id  = ((uint32_t)pay[0] << 24) | ((uint32_t)pay[1] << 16)
                                | ((uint32_t)pay[2] <<  8) |  (uint32_t)pay[3];
            uint32_t wire_crc  = ((uint32_t)pay[4] << 24) | ((uint32_t)pay[5] << 16)
                                | ((uint32_t)pay[6] <<  8) |  (uint32_t)pay[7];
            uint32_t orig_size = ((uint32_t)pay[8] << 24) | ((uint32_t)pay[9] << 16)
                                | ((uint32_t)pay[10]<<  8) |  (uint32_t)pay[11];
            uint8_t *wire_data = pay + PROTO_CHUNK_PRE;
            uint32_t wire_len  = msg.payload_len - PROTO_CHUNK_PRE;

            /* Duplicate guard */
            if (chunk_id < next_write) {
                proto_msg_free(&msg);
                proto_send_ack(fd, chunk_id);
                continue;
            }

            /* CRC check */
            if (crc32_compute(wire_data, wire_len) != wire_crc) {
                FT_WARN("CRC mismatch on chunk %u", chunk_id);
                proto_msg_free(&msg);
                proto_send_nack(fd, chunk_id, NACK_CRC_MISMATCH);
                continue;
            }

            /* Decompress */
            uint8_t *chunk_data = wire_data;
            uint32_t chunk_len  = wire_len;
            uint8_t *decomp_buf = NULL;

            if (msg.flags & FLAG_COMPRESSED) {
                if (compress_decompress(wire_data, wire_len, orig_size, &decomp_buf) != 0) {
                    FT_WARN("Decompression failed chunk %u", chunk_id);
                    proto_msg_free(&msg);
                    proto_send_nack(fd, chunk_id, NACK_UNKNOWN);
                    continue;
                }
                chunk_data = decomp_buf;
                chunk_len  = orig_size;
            }

            /* Write or buffer */
            if (chunk_id == next_write) {
                if (write(file_fd, chunk_data, chunk_len) < 0) {
                    FT_ERROR("Disk write error: %s", strerror(errno));
                    free(decomp_buf);
                    proto_msg_free(&msg);
                    proto_send_error(fd, 3, "Disk write error");
                    ok = 0;
                    break;
                }
                bytes_written += chunk_len;
                next_write++;
                progress_update(&prog, next_write);

                /* Flush buffered OOO chunks */
                ooo_flush(ooo, &ooo_count, next_write - 1, file_fd);
                /* Recalculate next_write after flush */
                while (1) {
                    int fnd = 0;
                    for (int i = 0; i < ooo_count; i++) {
                        if (ooo[i].chunk_id == next_write) {
                            if (write(file_fd, ooo[i].data, ooo[i].size) < 0) { /* best-effort */ }
                            bytes_written += ooo[i].size;
                            free(ooo[i].data);
                            ooo[i] = ooo[--ooo_count];
                            next_write++;
                            progress_update(&prog, next_write);
                            fnd = 1;
                            break;
                        }
                    }
                    if (!fnd) break;
                }

            } else if (ooo_count < MAX_OOO_BUF) {
                /* Buffer out-of-order chunk */
                uint8_t *copy = (uint8_t *)malloc(chunk_len);
                if (copy) {
                    memcpy(copy, chunk_data, chunk_len);
                    ooo[ooo_count++] = (ooo_entry_t){chunk_id, copy, chunk_len};
                }
            }

            free(decomp_buf);
            proto_msg_free(&msg);
            proto_send_ack(fd, chunk_id);

        } else if (msg.type == MSG_TRANSFER_COMPLETE) {
            json_get_str((char *)msg.payload, "sha256", complete_hash, sizeof(complete_hash));
            transfer_complete_seen = 1;
            proto_msg_free(&msg);
            break;
        } else if (msg.type == MSG_ERROR) {
            FT_WARN("Client error: %s",
                    msg.payload ? (char *)msg.payload : "?");
            proto_msg_free(&msg);
            ok = 0;
        } else {
            proto_msg_free(&msg);
        }
    }

    /* Free any remaining OOO buffer */
    for (int i = 0; i < ooo_count; i++) free(ooo[i].data);
    ooo_count = 0;

    progress_close(&prog);
    close(file_fd);

    if (!ok) { unlink(temp_path); return; }

    /* ── Phase 4: TRANSFER_COMPLETE (if not yet received) ───────────────── */
    if (!transfer_complete_seen) {
        if (proto_recv(fd, &msg) != FT_OK) { unlink(temp_path); return; }
        if (msg.type != MSG_TRANSFER_COMPLETE) {
            proto_msg_free(&msg);
            proto_send_error(fd, 1, "Expected TRANSFER_COMPLETE");
            unlink(temp_path);
            return;
        }
        json_get_str((char *)msg.payload, "sha256", complete_hash, sizeof(complete_hash));
        proto_msg_free(&msg);
    }

    /* ── Phase 5: Verify ────────────────────────────────────────────────── */
    FT_INFO("Verifying %s …", filename);
    char actual_hash[65];
    if (sha256_file(temp_path, actual_hash) != 0) {
        proto_send_error(fd, 3, "Hash computation failed");
        unlink(temp_path);
        return;
    }

    if (strcmp(actual_hash, complete_hash) != 0 ||
        strcmp(actual_hash, expected_hash) != 0)
    {
        snprintf(json, sizeof(json),
                 "{\"status\":\"fail\",\"message\":\"SHA-256 mismatch\"}");
        proto_send_json(fd, MSG_VERIFY_FAIL, json);
        FT_ERROR("Verification FAILED for %s", filename);
        unlink(temp_path);
        return;
    }

    /* Rename .part → final */
    if (!srv->overwrite && access(final_path, F_OK) == 0) {
        char alt[4096];
        snprintf(alt, sizeof(alt), "%.3900s.%ld", final_path, (long)time(NULL));
        safe_rename(temp_path, alt);
        FT_INFO("Saved %s (renamed to avoid overwrite)", alt);
        snprintf(json, sizeof(json),
                 "{\"status\":\"ok\",\"message\":\"received and verified\",\"sha256\":\"%s\"}",
                 actual_hash);
    } else {
        safe_rename(temp_path, final_path);
        FT_INFO("Saved %s (%llu bytes)", final_path, (unsigned long long)bytes_written);
        snprintf(json, sizeof(json),
                 "{\"status\":\"ok\",\"message\":\"received and verified\",\"sha256\":\"%s\"}",
                 actual_hash);
    }
    proto_send_json(fd, MSG_VERIFY_OK, json);
}

/* ── Per-connection thread ───────────────────────────────────────────────── */

static void *conn_thread(void *arg)
{
    conn_args_t *ca = (conn_args_t *)arg;
    int fd          = ca->fd;
    char peer[INET_ADDRSTRLEN];
    memcpy(peer, ca->peer_ip, sizeof(peer));
    server_t *srv   = ca->srv;
    free(ca);

    int flag = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));

    {
        struct timeval _tv;
        _tv.tv_sec  = (long)srv->timeout;
        _tv.tv_usec = (long)((srv->timeout - (long)srv->timeout) * 1e6);
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &_tv, sizeof(_tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &_tv, sizeof(_tv));
    }

    receive_file(fd, peer, srv);

    close(fd);
    return NULL;
}

/* ── Public API ──────────────────────────────────────────────────────────── */

void server_init(server_t *s, const char *host, int port,
                 const char *output_dir)
{
    memset(s, 0, sizeof(*s));
    snprintf(s->host,       sizeof(s->host),       "%s", host ? host : "0.0.0.0");
    snprintf(s->output_dir, sizeof(s->output_dir), "%s", output_dir ? output_dir : ".");
    s->port            = port;
    s->max_connections = 16;
    s->timeout         = 60.0;
    s->overwrite       = 0;
    s->max_file_size   = 0;
    s->running         = 0;
    s->ready           = 0;
    pthread_mutex_init(&s->log_lock,   NULL);
    pthread_mutex_init(&s->ready_lock, NULL);
    pthread_cond_init (&s->ready_cond, NULL);
}

int server_start(server_t *s)
{
    /* Create output directory */
    if (mkdir(s->output_dir, 0755) != 0 && errno != EEXIST) {
        FT_ERROR("Cannot create output directory '%s': %s",
                 s->output_dir, strerror(errno));
        return -1;
    }

    s->server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s->server_fd < 0) return -1;

    int opt = 1;
    setsockopt(s->server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((uint16_t)s->port);
    if (strcmp(s->host, "0.0.0.0") == 0)
        addr.sin_addr.s_addr = INADDR_ANY;
    else
        inet_pton(AF_INET, s->host, &addr.sin_addr);

    if (bind(s->server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(s->server_fd);
        return -1;
    }

    /* Get the actual bound port (handles port=0) */
    socklen_t len = sizeof(addr);
    getsockname(s->server_fd, (struct sockaddr *)&addr, &len);
    s->bound_port = ntohs(addr.sin_port);

    listen(s->server_fd, s->max_connections);
    s->running = 1;

    /* Signal ready */
    pthread_mutex_lock(&s->ready_lock);
    s->ready = 1;
    pthread_cond_broadcast(&s->ready_cond);
    pthread_mutex_unlock(&s->ready_lock);

    FT_INFO("Server listening on %s:%d  →  %s",
            s->host, s->bound_port, s->output_dir);

    while (s->running) {
        struct timeval tv = {1, 0};
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s->server_fd, &rfds);
        int r = select(s->server_fd + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        struct sockaddr_in cli_addr;
        socklen_t cli_len = sizeof(cli_addr);
        int cli_fd = accept(s->server_fd, (struct sockaddr *)&cli_addr, &cli_len);
        if (cli_fd < 0) continue;

        char peer_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &cli_addr.sin_addr, peer_ip, sizeof(peer_ip));
        FT_INFO("Connection from %s:%d", peer_ip, ntohs(cli_addr.sin_port));

        conn_args_t *ca = malloc(sizeof(conn_args_t));
        if (!ca) { close(cli_fd); continue; }
        ca->fd  = cli_fd;
        ca->srv = s;
        memcpy(ca->peer_ip, peer_ip, sizeof(peer_ip));

        pthread_t t;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &attr, conn_thread, ca) != 0) {
            close(cli_fd);
            free(ca);
        }
        pthread_attr_destroy(&attr);
    }

    close(s->server_fd);
    return 0;
}

void server_stop(server_t *s)
{
    s->running = 0;
    if (s->server_fd > 0) {
        shutdown(s->server_fd, SHUT_RDWR);
    }
}

int server_wait_ready(server_t *s, int timeout_secs)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_secs;
    pthread_mutex_lock(&s->ready_lock);
    while (!s->ready)
        if (pthread_cond_timedwait(&s->ready_cond, &s->ready_lock, &ts) != 0)
            break;
    int r = s->ready;
    pthread_mutex_unlock(&s->ready_lock);
    return r;
}
