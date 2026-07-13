/**
 * ftransfer/protocol.h
 *
 * Binary framing protocol.  Every message is a 16-byte header followed by a
 * variable-length payload.
 *
 *  Offset  Len  Field
 *  ------  ---  ----
 *       0    4  Magic bytes  0x54 0x46 0x55 0x54  ("TFUT")
 *       4    1  Version      0x01
 *       5    1  MessageType  (enum below)
 *       6    2  Flags        (bitfield, big-endian)
 *       8    4  PayloadLen   (big-endian uint32)
 *      12    4  Seq / ID     (big-endian uint32, chunk ID or 0)
 *      16    *  Payload
 *
 * Control messages (JSON flag set) carry a UTF-8 JSON payload.
 * CHUNK messages carry: [chunk_id(4)][crc32(4)][orig_size(4)][data(...)].
 * ACK/NACK carry compact binary payloads.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef _WIN32
#  include <winsock2.h>
   typedef SOCKET ft_sock_t;
#else
#  include <sys/socket.h>
   typedef int ft_sock_t;
#endif

/* ── Wire constants ──────────────────────────────────────────────────────── */

#define PROTO_MAGIC_0    'T'
#define PROTO_MAGIC_1    'F'
#define PROTO_MAGIC_2    'U'
#define PROTO_MAGIC_3    'T'
#define PROTO_VERSION    1
#define PROTO_HDR_SIZE   16
#define PROTO_CHUNK_PRE  12    /* chunk_id(4)+crc32(4)+orig_size(4) */
#define PROTO_MAX_PAYLOAD (128u * 1024u * 1024u)   /* 128 MiB */
#define PROTO_RECV_BUF   (64u  * 1024u)

/* ── MessageType ─────────────────────────────────────────────────────────── */
typedef enum {
    MSG_HELLO             = 0x01,
    MSG_HELLO_ACK         = 0x02,
    MSG_FILE_INFO         = 0x03,
    MSG_FILE_READY        = 0x04,
    MSG_CHUNK             = 0x05,
    MSG_CHUNK_ACK         = 0x06,
    MSG_CHUNK_NACK        = 0x07,
    MSG_TRANSFER_COMPLETE = 0x08,
    MSG_VERIFY_OK         = 0x09,
    MSG_VERIFY_FAIL       = 0x0A,
    MSG_ERROR             = 0x0B,
} msg_type_t;

/* ── Flags ───────────────────────────────────────────────────────────────── */
typedef enum {
    FLAG_NONE       = 0x00,
    FLAG_COMPRESSED = 0x01,
    FLAG_JSON       = 0x02,
    FLAG_RESUME     = 0x04,
} msg_flags_t;

/* ── NACK reasons ────────────────────────────────────────────────────────── */
typedef enum {
    NACK_CRC_MISMATCH = 0x01,
    NACK_DISK_ERROR   = 0x03,
    NACK_UNKNOWN      = 0xFF,
} nack_reason_t;

/* ── Return codes ────────────────────────────────────────────────────────── */
#define FT_OK        0
#define FT_ERR_IO   -1
#define FT_ERR_PROTO -2
#define FT_ERR_MEM  -3

/* ── Received message ────────────────────────────────────────────────────── */
typedef struct {
    msg_type_t  type;
    msg_flags_t flags;
    uint32_t    seq;
    uint32_t    payload_len;
    uint8_t    *payload;   /* heap-allocated; caller calls proto_msg_free() */
} proto_msg_t;

/* ── Low-level I/O ───────────────────────────────────────────────────────── */

/** Receive exactly n bytes; returns 0 on success, FT_ERR_IO on close/error. */
int proto_recv_exactly(ft_sock_t fd, uint8_t *buf, size_t n);

/** Send all bytes; returns 0 on success, FT_ERR_IO on error. */
int proto_send_all(ft_sock_t fd, const uint8_t *buf, size_t n);

/* ── Message send ────────────────────────────────────────────────────────── */

int proto_send_raw (ft_sock_t fd, msg_type_t type, msg_flags_t flags,
                    uint32_t seq, const uint8_t *payload, uint32_t plen);

/** Send a control message with a JSON string payload. */
int proto_send_json(ft_sock_t fd, msg_type_t type, const char *json);

/** Send a CHUNK data message. */
int proto_send_chunk(ft_sock_t fd, uint32_t chunk_id, uint32_t crc32,
                     uint32_t orig_size, msg_flags_t flags,
                     const uint8_t *data, uint32_t data_len);

/** Send CHUNK_ACK. */
int proto_send_ack(ft_sock_t fd, uint32_t chunk_id);

/** Send CHUNK_NACK. */
int proto_send_nack(ft_sock_t fd, uint32_t chunk_id, nack_reason_t reason);

/** Send an ERROR control message (best-effort; ignores send errors). */
void proto_send_error(ft_sock_t fd, int code, const char *message);

/* ── Message receive ─────────────────────────────────────────────────────── */

/** Receive one framed message.  Caller must call proto_msg_free(). */
int proto_recv(ft_sock_t fd, proto_msg_t *msg);

void proto_msg_free(proto_msg_t *msg);

/* ── JSON helpers ────────────────────────────────────────────────────────── */

/** Extract a string value for key from a JSON object string.
 *  Returns 0 on success, -1 if key not found or buffer too small. */
int json_get_str(const char *json, const char *key, char *out, size_t outsz);

/** Extract an int64 value.  Returns 0 on success, -1 if not found. */
int json_get_i64(const char *json, const char *key, int64_t *out);

/** Extract a uint64 value.  Returns 0 on success, -1 if not found. */
int json_get_u64(const char *json, const char *key, uint64_t *out);

/** Extract a boolean value (true/false/1/0).  Returns 0 on success. */
int json_get_bool(const char *json, const char *key, int *out);
