/**
 * ftransfer/client.h
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define DEFAULT_CHUNK_SIZE  (1u << 20)   /* 1 MiB */
#define DEFAULT_WINDOW_SIZE 8
#define DEFAULT_TIMEOUT     60.0

typedef struct {
    /* Configuration */
    char     host[256];
    int      port;
    uint32_t chunk_size;
    int      window_size;
    int      compress;
    double   timeout;

    /* Runtime */
    int      fd;        /* socket file descriptor; -1 = not connected */
} client_t;

typedef struct {
    uint64_t bytes_sent;
    uint32_t chunks;
    uint32_t retransmits;
    double   elapsed;
    double   speed;      /* bytes/s */
} transfer_stats_t;

/** Initialise client_t with sensible defaults. */
void client_init(client_t *c, const char *host, int port);

/** Open TCP connection.  Returns 0 on success, -1 on error. */
int  client_connect(client_t *c);

/** Close connection (idempotent). */
void client_disconnect(client_t *c);

/**
 * Transfer filepath to the connected server.
 * remote_name may be NULL (uses basename of filepath).
 * errmsg (≥ 512 bytes) receives a human-readable error on failure.
 * Returns 0 on success, -1 on failure.
 */
int client_send_file(client_t *c, const char *filepath,
                     const char *remote_name,
                     transfer_stats_t *stats,
                     char *errmsg, size_t errmsg_sz);
