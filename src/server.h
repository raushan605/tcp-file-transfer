/**
 * ftransfer/server.h
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>

typedef struct {
    char     host[64];
    int      port;
    char     output_dir[4096];
    uint64_t max_file_size;   /* 0 = no limit */
    int      overwrite;
    double   timeout;         /* per-connection socket timeout, seconds */
    int      max_connections;

    /* internal */
    int              server_fd;
    volatile int     running;
    pthread_mutex_t  log_lock;
    int              bound_port;   /* actual port after bind() */
    pthread_mutex_t  ready_lock;
    pthread_cond_t   ready_cond;
    int              ready;        /* set to 1 once socket is bound */
} server_t;

/** Initialise server_t with sensible defaults. */
void server_init(server_t *s, const char *host, int port,
                 const char *output_dir);

/** Bind, listen, and accept connections (blocking).
 *  Signals the ready condition once the socket is bound. */
int server_start(server_t *s);

/** Signal the accept loop to stop. */
void server_stop(server_t *s);

/** Block until the server socket is bound (for test synchronisation).
 *  Returns 1 if ready, 0 on timeout. */
int server_wait_ready(server_t *s, int timeout_secs);
