/**
 * ftransfer/protocol.c
 */
#include "protocol.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

#ifndef MSG_NOSIGNAL
#  define MSG_NOSIGNAL 0
#endif

/* ── Low-level I/O ───────────────────────────────────────────────────────── */

int proto_recv_exactly(ft_sock_t fd, uint8_t *buf, size_t n)
{
    size_t pos = 0;
    while (pos < n) {
        size_t want = n - pos;
        if (want > PROTO_RECV_BUF) want = PROTO_RECV_BUF;
#ifdef _WIN32
        int r = recv(fd, (char *)(buf + pos), (int)want, 0);
#else
        ssize_t r = recv(fd, buf + pos, want, 0);
#endif
        if (r <= 0) return FT_ERR_IO;
        pos += (size_t)r;
    }
    return FT_OK;
}

int proto_send_all(ft_sock_t fd, const uint8_t *buf, size_t n)
{
    size_t pos = 0;
    while (pos < n) {
#ifdef _WIN32
        int s = send(fd, (const char *)(buf + pos), (int)(n - pos), 0);
#else
        ssize_t s = send(fd, buf + pos, n - pos, MSG_NOSIGNAL);
#endif
        if (s <= 0) return FT_ERR_IO;
        pos += (size_t)s;
    }
    return FT_OK;
}

/* ── Header pack / unparse ───────────────────────────────────────────────── */

static void pack_header(uint8_t hdr[PROTO_HDR_SIZE],
                        msg_type_t type, msg_flags_t flags,
                        uint32_t payload_len, uint32_t seq)
{
    hdr[0] = PROTO_MAGIC_0; hdr[1] = PROTO_MAGIC_1;
    hdr[2] = PROTO_MAGIC_2; hdr[3] = PROTO_MAGIC_3;
    hdr[4] = PROTO_VERSION;
    hdr[5] = (uint8_t)type;
    hdr[6] = (uint8_t)((flags >> 8) & 0xFF);
    hdr[7] = (uint8_t)( flags       & 0xFF);
    hdr[8] = (uint8_t)((payload_len >> 24) & 0xFF);
    hdr[9] = (uint8_t)((payload_len >> 16) & 0xFF);
    hdr[10]= (uint8_t)((payload_len >>  8) & 0xFF);
    hdr[11]= (uint8_t)( payload_len        & 0xFF);
    hdr[12]= (uint8_t)((seq >> 24) & 0xFF);
    hdr[13]= (uint8_t)((seq >> 16) & 0xFF);
    hdr[14]= (uint8_t)((seq >>  8) & 0xFF);
    hdr[15]= (uint8_t)( seq        & 0xFF);
}

static int parse_header(const uint8_t hdr[PROTO_HDR_SIZE],
                        msg_type_t *type, msg_flags_t *flags,
                        uint32_t *payload_len, uint32_t *seq)
{
    if (hdr[0] != PROTO_MAGIC_0 || hdr[1] != PROTO_MAGIC_1 ||
        hdr[2] != PROTO_MAGIC_2 || hdr[3] != PROTO_MAGIC_3)
        return FT_ERR_PROTO;
    if (hdr[4] != PROTO_VERSION) return FT_ERR_PROTO;

    *type  = (msg_type_t)hdr[5];
    *flags = (msg_flags_t)(((uint16_t)hdr[6] << 8) | hdr[7]);
    *payload_len = ((uint32_t)hdr[8]  << 24) | ((uint32_t)hdr[9]  << 16)
                 | ((uint32_t)hdr[10] <<  8) |  (uint32_t)hdr[11];
    *seq   = ((uint32_t)hdr[12] << 24) | ((uint32_t)hdr[13] << 16)
           | ((uint32_t)hdr[14] <<  8) |  (uint32_t)hdr[15];

    if (*payload_len > PROTO_MAX_PAYLOAD) return FT_ERR_PROTO;
    if (*type < MSG_HELLO || *type > MSG_ERROR)  return FT_ERR_PROTO;
    return FT_OK;
}

/* ── Message send ────────────────────────────────────────────────────────── */

int proto_send_raw(ft_sock_t fd, msg_type_t type, msg_flags_t flags,
                   uint32_t seq, const uint8_t *payload, uint32_t plen)
{
    uint8_t hdr[PROTO_HDR_SIZE];
    pack_header(hdr, type, flags, plen, seq);
    if (proto_send_all(fd, hdr, PROTO_HDR_SIZE) != FT_OK) return FT_ERR_IO;
    if (plen && proto_send_all(fd, payload, plen) != FT_OK) return FT_ERR_IO;
    return FT_OK;
}

int proto_send_json(ft_sock_t fd, msg_type_t type, const char *json)
{
    return proto_send_raw(fd, type, FLAG_JSON, 0,
                          (const uint8_t *)json, (uint32_t)strlen(json));
}

int proto_send_chunk(ft_sock_t fd, uint32_t chunk_id, uint32_t crc32,
                     uint32_t orig_size, msg_flags_t flags,
                     const uint8_t *data, uint32_t data_len)
{
    uint32_t plen = PROTO_CHUNK_PRE + data_len;
    uint8_t  pre[PROTO_CHUNK_PRE];
    pre[0]  = (uint8_t)((chunk_id  >> 24) & 0xFF);
    pre[1]  = (uint8_t)((chunk_id  >> 16) & 0xFF);
    pre[2]  = (uint8_t)((chunk_id  >>  8) & 0xFF);
    pre[3]  = (uint8_t)( chunk_id         & 0xFF);
    pre[4]  = (uint8_t)((crc32     >> 24) & 0xFF);
    pre[5]  = (uint8_t)((crc32     >> 16) & 0xFF);
    pre[6]  = (uint8_t)((crc32     >>  8) & 0xFF);
    pre[7]  = (uint8_t)( crc32            & 0xFF);
    pre[8]  = (uint8_t)((orig_size >> 24) & 0xFF);
    pre[9]  = (uint8_t)((orig_size >> 16) & 0xFF);
    pre[10] = (uint8_t)((orig_size >>  8) & 0xFF);
    pre[11] = (uint8_t)( orig_size        & 0xFF);

    uint8_t hdr[PROTO_HDR_SIZE];
    pack_header(hdr, MSG_CHUNK, flags, plen, chunk_id);
    if (proto_send_all(fd, hdr, PROTO_HDR_SIZE) != FT_OK) return FT_ERR_IO;
    if (proto_send_all(fd, pre, PROTO_CHUNK_PRE) != FT_OK) return FT_ERR_IO;
    if (data_len && proto_send_all(fd, data, data_len) != FT_OK) return FT_ERR_IO;
    return FT_OK;
}

int proto_send_ack(ft_sock_t fd, uint32_t chunk_id)
{
    uint8_t buf[4];
    buf[0] = (uint8_t)((chunk_id >> 24) & 0xFF);
    buf[1] = (uint8_t)((chunk_id >> 16) & 0xFF);
    buf[2] = (uint8_t)((chunk_id >>  8) & 0xFF);
    buf[3] = (uint8_t)( chunk_id        & 0xFF);
    return proto_send_raw(fd, MSG_CHUNK_ACK, FLAG_NONE, chunk_id, buf, 4);
}

int proto_send_nack(ft_sock_t fd, uint32_t chunk_id, nack_reason_t reason)
{
    uint8_t buf[5];
    buf[0] = (uint8_t)((chunk_id >> 24) & 0xFF);
    buf[1] = (uint8_t)((chunk_id >> 16) & 0xFF);
    buf[2] = (uint8_t)((chunk_id >>  8) & 0xFF);
    buf[3] = (uint8_t)( chunk_id        & 0xFF);
    buf[4] = (uint8_t)reason;
    return proto_send_raw(fd, MSG_CHUNK_NACK, FLAG_NONE, chunk_id, buf, 5);
}

void proto_send_error(ft_sock_t fd, int code, const char *message)
{
    char json[512];
    snprintf(json, sizeof(json), "{\"code\":%d,\"message\":\"%s\"}", code, message);
    proto_send_json(fd, MSG_ERROR, json);
}

/* ── Message receive ─────────────────────────────────────────────────────── */

int proto_recv(ft_sock_t fd, proto_msg_t *msg)
{
    uint8_t hdr[PROTO_HDR_SIZE];
    if (proto_recv_exactly(fd, hdr, PROTO_HDR_SIZE) != FT_OK) return FT_ERR_IO;

    if (parse_header(hdr, &msg->type, &msg->flags,
                     &msg->payload_len, &msg->seq) != FT_OK)
        return FT_ERR_PROTO;

    if (msg->payload_len > 0) {
        msg->payload = (uint8_t *)malloc(msg->payload_len + 1);
        if (!msg->payload) return FT_ERR_MEM;
        msg->payload[msg->payload_len] = '\0';  /* NUL-terminate for JSON */
        if (proto_recv_exactly(fd, msg->payload, msg->payload_len) != FT_OK) {
            free(msg->payload);
            msg->payload = NULL;
            return FT_ERR_IO;
        }
    } else {
        msg->payload = NULL;
    }
    return FT_OK;
}

void proto_msg_free(proto_msg_t *msg)
{
    if (msg && msg->payload) {
        free(msg->payload);
        msg->payload = NULL;
    }
}

/* ── JSON helpers ────────────────────────────────────────────────────────── */

int json_get_str(const char *json, const char *key, char *out, size_t outsz)
{
    char needle[256];
    snprintf(needle, sizeof(needle), "\"%s\":", key);
    const char *p = strstr(json, needle);
    if (!p) return -1;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return -1;
    p++;  /* skip opening quote */

    size_t i = 0;
    while (*p && *p != '"' && i + 1 < outsz) {
        if (*p == '\\' && *(p + 1)) {
            p++;
            switch (*p) {
                case '"':  out[i++] = '"';  break;
                case '\\': out[i++] = '\\'; break;
                case '/':  out[i++] = '/';  break;
                case 'n':  out[i++] = '\n'; break;
                case 'r':  out[i++] = '\r'; break;
                case 't':  out[i++] = '\t'; break;
                default:   out[i++] = *p;   break;
            }
        } else {
            out[i++] = *p;
        }
        p++;
    }
    out[i] = '\0';
    return (*p == '"') ? 0 : -1;
}

int json_get_i64(const char *json, const char *key, int64_t *out)
{
    char needle[256];
    snprintf(needle, sizeof(needle), "\"%s\":", key);
    const char *p = strstr(json, needle);
    if (!p) return -1;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t') p++;
    char *end;
    *out = (int64_t)strtoll(p, &end, 10);
    return (end > p) ? 0 : -1;
}

int json_get_u64(const char *json, const char *key, uint64_t *out)
{
    char needle[256];
    snprintf(needle, sizeof(needle), "\"%s\":", key);
    const char *p = strstr(json, needle);
    if (!p) return -1;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t') p++;
    char *end;
    *out = (uint64_t)strtoull(p, &end, 10);
    return (end > p) ? 0 : -1;
}

int json_get_bool(const char *json, const char *key, int *out)
{
    char needle[256];
    snprintf(needle, sizeof(needle), "\"%s\":", key);
    const char *p = strstr(json, needle);
    if (!p) return -1;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "true",  4) == 0) { *out = 1; return 0; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 0; }
    /* numeric fallback */
    int64_t v;
    if (json_get_i64(json, key, &v) == 0) { *out = (v != 0); return 0; }
    return -1;
}
