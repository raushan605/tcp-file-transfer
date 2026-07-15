/**
 * tests/test_protocol.c
 * Tests for header pack/unpack, send/recv framing, and JSON helpers.
 * Uses socketpair(2) for in-process loopback.
 */
#include "../src/protocol.h"
#include "testing.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/socket.h>

static void make_pair(int *a, int *b)
{
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        *a = *b = -1;
    } else {
        *a = fds[0]; *b = fds[1];
    }
}

/* ── recv_exactly ─────────────────────────────────────────────────────── */

static void test_recv_exactly_basic(void)
{
    int a, b;
    make_pair(&a, &b);
    const char msg[] = "hello world";
    if (write(a, msg, 11) < 0) { ASSERT_TRUE(0); close(a); close(b); return; }
    uint8_t buf[16] = {0};
    ASSERT_EQ(proto_recv_exactly(b, buf, 11), FT_OK);
    ASSERT_MEM_EQ(buf, msg, 11);
    close(a); close(b);
}

static void test_recv_exactly_connection_closed(void)
{
    int a, b;
    make_pair(&a, &b);
    close(a);   /* close sender immediately */
    uint8_t buf[4];
    ASSERT_EQ(proto_recv_exactly(b, buf, 4), FT_ERR_IO);
    close(b);
}

static void test_recv_exactly_zero(void)
{
    int a, b;
    make_pair(&a, &b);
    uint8_t buf[1];
    ASSERT_EQ(proto_recv_exactly(b, buf, 0), FT_OK);
    close(a); close(b);
}

/* ── Full message round-trip ──────────────────────────────────────────── */

static void test_raw_round_trip(void)
{
    int a, b;
    make_pair(&a, &b);
    const uint8_t payload[] = "test payload";
    ASSERT_EQ(proto_send_raw(a, MSG_FILE_INFO, FLAG_NONE, 0,
                              payload, sizeof(payload)-1), FT_OK);
    proto_msg_t msg;
    ASSERT_EQ(proto_recv(b, &msg), FT_OK);
    ASSERT_EQ(msg.type, MSG_FILE_INFO);
    ASSERT_EQ(msg.payload_len, (uint32_t)(sizeof(payload)-1));
    ASSERT_MEM_EQ(msg.payload, payload, sizeof(payload)-1);
    proto_msg_free(&msg);
    close(a); close(b);
}

static void test_json_round_trip(void)
{
    int a, b;
    make_pair(&a, &b);
    const char *json = "{\"status\":\"ok\",\"window_size\":8}";
    ASSERT_EQ(proto_send_json(a, MSG_HELLO_ACK, json), FT_OK);
    proto_msg_t msg;
    ASSERT_EQ(proto_recv(b, &msg), FT_OK);
    ASSERT_EQ(msg.type, MSG_HELLO_ACK);
    ASSERT_TRUE(msg.flags & FLAG_JSON);
    /* payload is NUL-terminated by proto_recv */
    ASSERT_STR_EQ((char *)msg.payload, json);
    proto_msg_free(&msg);
    close(a); close(b);
}

static void test_empty_payload(void)
{
    int a, b;
    make_pair(&a, &b);
    ASSERT_EQ(proto_send_raw(a, MSG_CHUNK_ACK, FLAG_NONE, 0, NULL, 0), FT_OK);
    proto_msg_t msg;
    ASSERT_EQ(proto_recv(b, &msg), FT_OK);
    ASSERT_EQ(msg.type, MSG_CHUNK_ACK);
    ASSERT_EQ(msg.payload_len, 0u);
    ASSERT_TRUE(msg.payload == NULL);
    proto_msg_free(&msg);
    close(a); close(b);
}

static void test_multiple_messages(void)
{
    int a, b;
    make_pair(&a, &b);
    for (uint32_t i = 0; i < 5; i++) {
        uint8_t ack[4] = {
            (uint8_t)(i>>24), (uint8_t)(i>>16), (uint8_t)(i>>8), (uint8_t)i
        };
        proto_send_raw(a, MSG_CHUNK_ACK, FLAG_NONE, i, ack, 4);
    }
    for (uint32_t i = 0; i < 5; i++) {
        proto_msg_t msg;
        ASSERT_EQ(proto_recv(b, &msg), FT_OK);
        ASSERT_EQ(msg.seq, i);
        proto_msg_free(&msg);
    }
    close(a); close(b);
}

/* ── ACK / NACK helpers ───────────────────────────────────────────────── */

static void test_send_ack(void)
{
    int a, b;
    make_pair(&a, &b);
    ASSERT_EQ(proto_send_ack(a, 42), FT_OK);
    proto_msg_t msg;
    ASSERT_EQ(proto_recv(b, &msg), FT_OK);
    ASSERT_EQ(msg.type, MSG_CHUNK_ACK);
    uint32_t cid = ((uint32_t)msg.payload[0] << 24) | ((uint32_t)msg.payload[1] << 16)
                 | ((uint32_t)msg.payload[2] <<  8) |  (uint32_t)msg.payload[3];
    ASSERT_EQ(cid, 42u);
    proto_msg_free(&msg);
    close(a); close(b);
}

static void test_send_nack(void)
{
    int a, b;
    make_pair(&a, &b);
    ASSERT_EQ(proto_send_nack(a, 7, NACK_CRC_MISMATCH), FT_OK);
    proto_msg_t msg;
    ASSERT_EQ(proto_recv(b, &msg), FT_OK);
    ASSERT_EQ(msg.type, MSG_CHUNK_NACK);
    ASSERT_EQ(msg.payload[4], (uint8_t)NACK_CRC_MISMATCH);
    proto_msg_free(&msg);
    close(a); close(b);
}

/* ── JSON helpers ─────────────────────────────────────────────────────── */

static void test_json_get_str(void)
{
    const char *j = "{\"filename\":\"test.txt\",\"sha256\":\"abc123\"}";
    char val[64];
    ASSERT_EQ(json_get_str(j, "filename", val, sizeof(val)), 0);
    ASSERT_STR_EQ(val, "test.txt");
    ASSERT_EQ(json_get_str(j, "sha256", val, sizeof(val)), 0);
    ASSERT_STR_EQ(val, "abc123");
    ASSERT_EQ(json_get_str(j, "missing", val, sizeof(val)), -1);
}

static void test_json_get_i64(void)
{
    const char *j = "{\"file_size\":17179869184,\"chunks\":16384}";
    int64_t v;
    ASSERT_EQ(json_get_i64(j, "file_size", &v), 0);
    ASSERT_EQ(v, (int64_t)17179869184LL);  /* 16 GiB */
    ASSERT_EQ(json_get_i64(j, "chunks", &v), 0);
    ASSERT_EQ(v, 16384);
    ASSERT_EQ(json_get_i64(j, "nope", &v), -1);
}

static void test_json_get_bool(void)
{
    const char *j = "{\"compress\":true,\"resume\":false}";
    int v;
    ASSERT_EQ(json_get_bool(j, "compress", &v), 0); ASSERT_TRUE(v);
    ASSERT_EQ(json_get_bool(j, "resume",   &v), 0); ASSERT_FALSE(v);
    ASSERT_EQ(json_get_bool(j, "missing",  &v), -1);
}

int main(void)
{
    printf("=== test_protocol ===\n");
    RUN_TEST(test_recv_exactly_basic);
    RUN_TEST(test_recv_exactly_connection_closed);
    RUN_TEST(test_recv_exactly_zero);
    RUN_TEST(test_raw_round_trip);
    RUN_TEST(test_json_round_trip);
    RUN_TEST(test_empty_payload);
    RUN_TEST(test_multiple_messages);
    RUN_TEST(test_send_ack);
    RUN_TEST(test_send_nack);
    RUN_TEST(test_json_get_str);
    RUN_TEST(test_json_get_i64);
    RUN_TEST(test_json_get_bool);
    return test_summary();
}
