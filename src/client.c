/**
 * ftransfer/client.c
 * TCP file sender with sliding-window ARQ.
 *
 * Threading model
 * ---------------
 *   Main thread     – reads file, builds chunk frames, sends them; also handles
 *                     retransmission of NACKed / timed-out chunks.
 *   ack_loop thread – receives CHUNK_ACK / CHUNK_NACK messages; posts the
 *                     window semaphore on each ACK; marks NACKed chunks for
 *                     retransmit; signals the "all-acked" condition when done.
 *
 * Sliding-window flow control
 * ----------------------------
 *   window_sem is initialised to window_size.  The main thread calls
 *   sem_timedwait() before each new chunk send.  ack_loop calls sem_post()
 *   upon receiving a CHUNK_ACK.  NACKs do NOT post the semaphore — the slot
 *   stays occupied until the retransmit is acknowledged.
 */
#define _POSIX_C_SOURCE 200809L
#include "client.h"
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
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <libgen.h>
#include <sys/time.h>

#define MAX_WINDOW      64
#define CHUNK_TIMEOUT   10    /* seconds before retransmitting an in-flight chunk */
#define SEM_WAIT_MS     500   /* ms between error-checks when window is full */

/* ── In-flight slot ──────────────────────────────────────────────────────── */
typedef struct {
    uint32_t  chunk_id;
    uint8_t  *frame;       /* full wire frame (header + preamble + data) */
    size_t    frame_size;
    time_t    send_time;
    int       valid;       /* 1 = slot occupied */
    int       nacked;      /* 1 = retransmit needed */
} if_slot_t;

/* ── Shared transfer state ───────────────────────────────────────────────── */
typedef struct {
    int         fd;
    uint32_t    expected_acks;
    uint32_t    ack_count;      /* protected by lock */

    sem_t           window_sem;
    pthread_mutex_t lock;           /* protects slots[], nack_*, ack_count */
    if_slot_t       slots[MAX_WINDOW];
    int             slot_count;     /* = window_size */

    /* NACKed chunk IDs waiting for retransmit */
    uint32_t nack_ids[MAX_WINDOW];
    int      nack_count;

    volatile int    error;
    char            errmsg[512];

    pthread_mutex_t done_lock;
    pthread_cond_t  done_cond;
    int             done;           /* 1 when all ACKs received or error */
} xfer_state_t;

/* ── ACK receiver thread ─────────────────────────────────────────────────── */
static void *ack_loop(void *arg)
{
    xfer_state_t *st = (xfer_state_t *)arg;

    while (1) {
        proto_msg_t msg;
        int rc = proto_recv(st->fd, &msg);
        if (rc != FT_OK) {
            if (!st->error) {
                st->error = 1;
                snprintf(st->errmsg, sizeof(st->errmsg), "ACK receive error");
            }
            goto signal_done;
        }

        if (msg.type == MSG_CHUNK_ACK) {
            if (msg.payload_len < 4) { proto_msg_free(&msg); continue; }
            uint32_t cid = ((uint32_t)msg.payload[0] << 24)
                         | ((uint32_t)msg.payload[1] << 16)
                         | ((uint32_t)msg.payload[2] <<  8)
                         |  (uint32_t)msg.payload[3];
            proto_msg_free(&msg);

            pthread_mutex_lock(&st->lock);
            for (int i = 0; i < st->slot_count; i++) {
                if (st->slots[i].valid && st->slots[i].chunk_id == cid) {
                    free(st->slots[i].frame);
                    st->slots[i].frame = NULL;
                    st->slots[i].valid = 0;
                    break;
                }
            }
            st->ack_count++;
            int all_done = (st->ack_count >= st->expected_acks);
            pthread_mutex_unlock(&st->lock);

            sem_post(&st->window_sem);

            if (all_done) goto signal_done;

        } else if (msg.type == MSG_CHUNK_NACK) {
            if (msg.payload_len >= 4) {
                uint32_t cid = ((uint32_t)msg.payload[0] << 24)
                             | ((uint32_t)msg.payload[1] << 16)
                             | ((uint32_t)msg.payload[2] <<  8)
                             |  (uint32_t)msg.payload[3];
                pthread_mutex_lock(&st->lock);
                if (st->nack_count < MAX_WINDOW)
                    st->nack_ids[st->nack_count++] = cid;
                pthread_mutex_unlock(&st->lock);
            }
            proto_msg_free(&msg);

        } else if (msg.type == MSG_ERROR) {
            if (!st->error) {
                st->error = 1;
                json_get_str((char *)msg.payload, "message",
                             st->errmsg, sizeof(st->errmsg));
            }
            proto_msg_free(&msg);
            goto signal_done;

        } else {
            proto_msg_free(&msg);
        }
        continue;

signal_done:
        pthread_mutex_lock(&st->done_lock);
        st->done = 1;
        pthread_cond_broadcast(&st->done_cond);
        pthread_mutex_unlock(&st->done_lock);
        return NULL;
    }
}

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static const char *basename_of(const char *path)
{
    const char *p = path + strlen(path);
    while (p > path && *(p-1) != '/' && *(p-1) != '\\') p--;
    return p;
}

static int acquire_window_slot(xfer_state_t *st)
{
    struct timespec ts;
    while (1) {
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += SEM_WAIT_MS * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        if (sem_timedwait(&st->window_sem, &ts) == 0) return 0;
        if (st->error || st->done) return -1;
    }
}

/** Build and send one chunk frame; store in in-flight table. */
static int send_chunk_frame(xfer_state_t *st, uint32_t chunk_id,
                             const uint8_t *raw_data, uint32_t raw_len,
                             int use_compress)
{
    uint8_t *wire_data  = (uint8_t *)raw_data;
    uint32_t wire_len   = raw_len;
    uint8_t *comp_buf   = NULL;
    size_t   comp_len   = 0;
    msg_flags_t flags   = FLAG_NONE;

    if (use_compress) {
        int r = compress_try(raw_data, raw_len, &comp_buf, &comp_len);
        if (r == 1) {
            wire_data = comp_buf;
            wire_len  = (uint32_t)comp_len;
            flags     = FLAG_COMPRESSED;
        }
    }

    uint32_t crc = crc32_compute(wire_data, wire_len);

    /* Build complete frame in one allocation for retransmit efficiency. */
    size_t   frame_size = PROTO_HDR_SIZE + PROTO_CHUNK_PRE + wire_len;
    uint8_t *frame      = (uint8_t *)malloc(frame_size);
    if (!frame) { free(comp_buf); return -1; }

    /* Header */
    frame[0] = PROTO_MAGIC_0; frame[1] = PROTO_MAGIC_1;
    frame[2] = PROTO_MAGIC_2; frame[3] = PROTO_MAGIC_3;
    frame[4] = PROTO_VERSION;
    frame[5] = (uint8_t)MSG_CHUNK;
    frame[6] = (uint8_t)((flags >> 8) & 0xFF);
    frame[7] = (uint8_t)( flags       & 0xFF);
    uint32_t plen = PROTO_CHUNK_PRE + wire_len;
    frame[8]  = (uint8_t)((plen >> 24) & 0xFF);
    frame[9]  = (uint8_t)((plen >> 16) & 0xFF);
    frame[10] = (uint8_t)((plen >>  8) & 0xFF);
    frame[11] = (uint8_t)( plen        & 0xFF);
    frame[12] = (uint8_t)((chunk_id >> 24) & 0xFF);
    frame[13] = (uint8_t)((chunk_id >> 16) & 0xFF);
    frame[14] = (uint8_t)((chunk_id >>  8) & 0xFF);
    frame[15] = (uint8_t)( chunk_id        & 0xFF);
    /* Chunk preamble */
    uint8_t *pre = frame + PROTO_HDR_SIZE;
    pre[0] = (uint8_t)((chunk_id  >> 24) & 0xFF); pre[1] = (uint8_t)((chunk_id  >> 16) & 0xFF);
    pre[2] = (uint8_t)((chunk_id  >>  8) & 0xFF); pre[3] = (uint8_t)( chunk_id         & 0xFF);
    pre[4] = (uint8_t)((crc       >> 24) & 0xFF); pre[5] = (uint8_t)((crc       >> 16) & 0xFF);
    pre[6] = (uint8_t)((crc       >>  8) & 0xFF); pre[7] = (uint8_t)( crc              & 0xFF);
    pre[8] = (uint8_t)((raw_len   >> 24) & 0xFF); pre[9] = (uint8_t)((raw_len   >> 16) & 0xFF);
    pre[10]= (uint8_t)((raw_len   >>  8) & 0xFF); pre[11]= (uint8_t)( raw_len          & 0xFF);
    /* Data */
    if (wire_len) memcpy(frame + PROTO_HDR_SIZE + PROTO_CHUNK_PRE, wire_data, wire_len);
    free(comp_buf);

    /* Store in in-flight table */
    pthread_mutex_lock(&st->lock);
    int slot = -1;
    for (int i = 0; i < st->slot_count; i++) {
        if (!st->slots[i].valid) { slot = i; break; }
    }
    if (slot >= 0) {
        st->slots[slot] = (if_slot_t){
            chunk_id, frame, frame_size, time(NULL), 1, 0
        };
    }
    pthread_mutex_unlock(&st->lock);

    if (slot < 0) { free(frame); return -1; }   /* shouldn't happen */

    if (proto_send_all(st->fd, frame, frame_size) != FT_OK) return -1;
    return 0;
}

/* ── Public API ──────────────────────────────────────────────────────────── */

void client_init(client_t *c, const char *host, int port)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->host, sizeof(c->host), "%s", host);
    c->port        = port;
    c->chunk_size  = DEFAULT_CHUNK_SIZE;
    c->window_size = DEFAULT_WINDOW_SIZE;
    c->compress    = 1;
    c->timeout     = DEFAULT_TIMEOUT;
    c->fd          = -1;
}

int client_connect(client_t *c)
{
    struct addrinfo hints, *res;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", c->port);
    if (getaddrinfo(c->host, port_str, &hints, &res) != 0) return -1;

    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); return -1; }

    int flag = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));

    struct timeval tv;
    tv.tv_sec  = (long)c->timeout;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        close(fd);
        freeaddrinfo(res);
        return -1;
    }
    freeaddrinfo(res);
    c->fd = fd;
    return 0;
}

void client_disconnect(client_t *c)
{
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
}

int client_send_file(client_t *c, const char *filepath,
                     const char *remote_name,
                     transfer_stats_t *stats,
                     char *errmsg, size_t errmsg_sz)
{
    memset(stats, 0, sizeof(*stats));
    if (errmsg) errmsg[0] = '\0';

    /* Declare all cleanup-tracked state at top so every FAIL path is safe. */
    int      file_fd           = -1;
    int      st_initialized    = 0;
    int      ack_thread_started = 0;
    uint8_t *read_buf          = NULL;
    pthread_t ack_thread;  /* value only valid when ack_thread_started == 1 */

#define FAIL(fmt, ...) do { \
    if (errmsg) snprintf(errmsg, errmsg_sz, fmt, ##__VA_ARGS__); \
    goto fail; \
} while(0)

    file_fd = open(filepath, O_RDONLY);
    if (file_fd < 0) FAIL("Cannot open file: %s", strerror(errno));

    off_t file_size = lseek(file_fd, 0, SEEK_END);
    lseek(file_fd, 0, SEEK_SET);
    if (file_size < 0) FAIL("Cannot stat file");

    const char *name = remote_name ? remote_name : basename_of(filepath);

    FT_INFO("Preparing %s (%llu bytes) …", name, (unsigned long long)file_size);

    /* ── Phase 0: Compute SHA-256 (streaming) ───────────────────────────── */
    char file_hash[65];
    if (sha256_file(filepath, file_hash) != 0) FAIL("SHA-256 computation failed");

    /* ── Phase 1: Handshake ─────────────────────────────────────────────── */
    char json[2048];
    snprintf(json, sizeof(json),
             "{\"version\":1,\"window_size\":%d,\"chunk_size\":%u,\"compress\":%s}",
             c->window_size, c->chunk_size, c->compress ? "true" : "false");
    if (proto_send_json(c->fd, MSG_HELLO, json) != FT_OK) FAIL("Send HELLO failed");

    proto_msg_t msg;
    if (proto_recv(c->fd, &msg) != FT_OK) FAIL("Recv HELLO_ACK failed");
    if (msg.type != MSG_HELLO_ACK) {
        proto_msg_free(&msg); FAIL("Unexpected response to HELLO");
    }
    char status[16] = "";
    json_get_str((char *)msg.payload, "status", status, sizeof(status));
    if (strcmp(status, "ok") != 0) {
        char tmp[256] = "";
        json_get_str((char *)msg.payload, "message", tmp, sizeof(tmp));
        proto_msg_free(&msg); FAIL("Server rejected HELLO: %s", tmp);
    }
    int64_t neg_chunk  = c->chunk_size, neg_window = c->window_size;
    int     neg_compress = c->compress;
    json_get_i64 ((char *)msg.payload, "chunk_size",  &neg_chunk);
    json_get_i64 ((char *)msg.payload, "window_size", &neg_window);
    json_get_bool((char *)msg.payload, "compress",    &neg_compress);
    proto_msg_free(&msg);

    uint32_t chunk_size  = (uint32_t)neg_chunk;
    int      window_size = (int)     neg_window;
    if (window_size > MAX_WINDOW) window_size = MAX_WINDOW;
    int use_compress = neg_compress;

    uint32_t total_chunks = (file_size > 0)
        ? (uint32_t)(((uint64_t)file_size + chunk_size - 1) / chunk_size)
        : 0;

    /* ── Phase 2: FILE_INFO ─────────────────────────────────────────────── */
    snprintf(json, sizeof(json),
             "{\"filename\":\"%s\",\"file_size\":%llu,"
             "\"total_chunks\":%u,\"sha256\":\"%s\",\"chunk_size\":%u}",
             name, (unsigned long long)file_size,
             total_chunks, file_hash, chunk_size);
    if (proto_send_json(c->fd, MSG_FILE_INFO, json) != FT_OK) FAIL("Send FILE_INFO failed");

    if (proto_recv(c->fd, &msg) != FT_OK) FAIL("Recv FILE_READY failed");
    if (msg.type == MSG_ERROR) {
        char tmp[256] = "";
        json_get_str((char *)msg.payload, "message", tmp, sizeof(tmp));
        proto_msg_free(&msg); FAIL("Server error: %s", tmp);
    }
    if (msg.type != MSG_FILE_READY) {
        proto_msg_free(&msg); FAIL("Expected FILE_READY");
    }
    proto_msg_free(&msg);

    /* ── Phase 3: Sliding-window transfer ───────────────────────────────── */
    struct timespec ts_start;
    clock_gettime(CLOCK_REALTIME, &ts_start);
    uint64_t bytes_sent  = 0;
    uint32_t retransmits = 0;

    if (total_chunks == 0) goto transfer_done;

    /* Initialise transfer state */
    xfer_state_t st;
    memset(&st, 0, sizeof(st));
    st.fd            = c->fd;
    st.expected_acks = total_chunks;
    st.slot_count    = window_size;
    sem_init(&st.window_sem, 0, (unsigned)window_size);
    pthread_mutex_init(&st.lock,      NULL);
    pthread_mutex_init(&st.done_lock, NULL);
    pthread_cond_init (&st.done_cond, NULL);
    st_initialized = 1;

    if (pthread_create(&ack_thread, NULL, ack_loop, &st) != 0)
        FAIL("Cannot create ACK thread");
    ack_thread_started = 1;

    read_buf = (uint8_t *)malloc(chunk_size);
    if (!read_buf) { st.error = 1; FAIL("Out of memory for read buffer"); }

    progress_t prog;
    progress_init(&prog, total_chunks, "Sending", 40);

    uint32_t next_chunk = 0;

    while (next_chunk < total_chunks || !st.done) {
        if (st.error) {
            if (errmsg) snprintf(errmsg, errmsg_sz, "%s", st.errmsg);
            break;
        }

        /* --- Drain NACK queue and retransmit --- */
        pthread_mutex_lock(&st.lock);
        int ncount = st.nack_count;
        uint32_t nids[MAX_WINDOW];
        memcpy(nids, st.nack_ids, ncount * sizeof(uint32_t));
        st.nack_count = 0;
        pthread_mutex_unlock(&st.lock);

        for (int i = 0; i < ncount; i++) {
            pthread_mutex_lock(&st.lock);
            for (int j = 0; j < st.slot_count; j++) {
                if (st.slots[j].valid && st.slots[j].chunk_id == nids[i]) {
                    proto_send_all(st.fd, st.slots[j].frame, st.slots[j].frame_size);
                    st.slots[j].send_time = time(NULL);
                    retransmits++;
                    break;
                }
            }
            pthread_mutex_unlock(&st.lock);
        }

        /* --- Check for timed-out chunks --- */
        time_t now = time(NULL);
        pthread_mutex_lock(&st.lock);
        for (int i = 0; i < st.slot_count; i++) {
            if (st.slots[i].valid && (now - st.slots[i].send_time) > CHUNK_TIMEOUT) {
                proto_send_all(st.fd, st.slots[i].frame, st.slots[i].frame_size);
                st.slots[i].send_time = time(NULL);
                retransmits++;
            }
        }
        pthread_mutex_unlock(&st.lock);

        /* --- Send next chunk if window allows --- */
        if (next_chunk < total_chunks) {
            if (acquire_window_slot(&st) != 0) break;  /* error */

            off_t offset = (off_t)next_chunk * (off_t)chunk_size;
            ssize_t n = pread(file_fd, read_buf, chunk_size, offset);
            if (n <= 0) {
                sem_post(&st.window_sem);   /* release acquired slot */
                break;
            }

            if (send_chunk_frame(&st, next_chunk, read_buf, (uint32_t)n,
                                  use_compress) != 0) {
                sem_post(&st.window_sem);
                if (errmsg) snprintf(errmsg, errmsg_sz, "Send error on chunk %u", next_chunk);
                st.error = 1;
                break;
            }
            bytes_sent += (uint64_t)n;
            next_chunk++;
        } else {
            /* All chunks dispatched — wait briefly for remaining ACKs */
            struct timespec tw = {0, 5 * 1000000L};  /* 5 ms */
            nanosleep(&tw, NULL);
        }
    }

    free(read_buf);

    /* Wait for all ACKs (with timeout) */
    if (!st.error) {
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += (long)c->timeout;

        pthread_mutex_lock(&st.done_lock);
        while (!st.done && !st.error)
            if (pthread_cond_timedwait(&st.done_cond, &st.done_lock, &deadline) != 0)
                break;
        pthread_mutex_unlock(&st.done_lock);

        if (!st.done && !st.error && errmsg)
            snprintf(errmsg, errmsg_sz, "Timeout waiting for ACKs");
    }

    /* Stop ACK thread */
    st.done = 1;
    pthread_join(ack_thread, NULL);

    progress_close(&prog);

    /* Free any remaining in-flight frames */
    for (int i = 0; i < st.slot_count; i++)
        if (st.slots[i].valid) { free(st.slots[i].frame); st.slots[i].valid = 0; }

    sem_destroy(&st.window_sem);
    pthread_mutex_destroy(&st.lock);
    pthread_mutex_destroy(&st.done_lock);
    pthread_cond_destroy(&st.done_cond);

    if (st.error) {
        if (errmsg && errmsg[0] == '\0')
            snprintf(errmsg, errmsg_sz, "%s", st.errmsg);
        close(file_fd);
        return -1;
    }

transfer_done:;
    struct timespec ts_end;
    clock_gettime(CLOCK_REALTIME, &ts_end);
    double elapsed = (ts_end.tv_sec - ts_start.tv_sec)
                   + (ts_end.tv_nsec - ts_start.tv_nsec) * 1e-9;

    stats->bytes_sent  = (total_chunks > 0) ? (uint64_t)file_size : 0;
    stats->chunks      = total_chunks;
    stats->retransmits = retransmits;
    stats->elapsed     = elapsed;
    stats->speed       = elapsed > 0.0 ? (double)stats->bytes_sent / elapsed : 0.0;

    /* ── Phase 4: TRANSFER_COMPLETE + VERIFY ────────────────────────────── */
    snprintf(json, sizeof(json),
             "{\"total_chunks\":%u,\"sha256\":\"%s\"}", total_chunks, file_hash);
    if (proto_send_json(c->fd, MSG_TRANSFER_COMPLETE, json) != FT_OK)
        FAIL("Send TRANSFER_COMPLETE failed");

    if (proto_recv(c->fd, &msg) != FT_OK) FAIL("Recv VERIFY response failed");
    if (msg.type == MSG_VERIFY_OK) {
        FT_INFO("Server verified: OK");
        proto_msg_free(&msg);
        close(file_fd);
        return 0;
    }
    if (msg.type == MSG_VERIFY_FAIL || msg.type == MSG_ERROR) {
        char tmp[256] = "";
        json_get_str((char *)msg.payload, "message", tmp, sizeof(tmp));
        proto_msg_free(&msg);
        FAIL("Verification failed: %s", tmp);
    }
    proto_msg_free(&msg);
    FAIL("Unexpected response after TRANSFER_COMPLETE");

fail:
    /* Stop the ACK thread before destroying shared primitives. */
    if (st_initialized) {
        st.error = 1;   /* unblock ack_loop if it's polling */
        st.done  = 1;
        if (ack_thread_started)
            pthread_join(ack_thread, NULL);
        /* Free any remaining in-flight frames. */
        for (int i = 0; i < st.slot_count; i++)
            if (st.slots[i].valid) { free(st.slots[i].frame); st.slots[i].valid = 0; }
        sem_destroy(&st.window_sem);
        pthread_mutex_destroy(&st.lock);
        pthread_mutex_destroy(&st.done_lock);
        pthread_cond_destroy(&st.done_cond);
    }
    free(read_buf);
    close(file_fd);
    return -1;
#undef FAIL
}
