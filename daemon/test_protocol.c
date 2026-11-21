/* Host-side test: round-trips every message and pins the wire sizes. */
#include <assert.h>
#include <stdio.h>

#include "protocol.h"

static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                        \
        }                                                                      \
    } while (0)

static void test_frame(void)
{
    uint8_t px[MD_FRAME_BYTES], buf[MD_FRAME_LEN];
    struct md_head h = { 0 }, out;
    for (int i = 0; i < MD_FRAME_BYTES; i++)
        px[i] = (uint8_t)(i * 7);
    h.flags = MD_FRAME_REFRESH | MD_FRAME_SOURCE_STALE;
    h.session = 0x11223344;
    h.seq = 0xfffffffe;
    h.t_us = 0xa1b2c3d4;

    CHECK(md_encode_frame(buf, &h, px) == 1044);
    /* Exact bytes: magic, version, type, flags, reserved, little-endian u32s. */
    CHECK(buf[0] == 'M' && buf[1] == 'D' && buf[2] == 'S' && buf[3] == 'P');
    CHECK(buf[4] == 1 && buf[5] == 0x02 && buf[6] == 0x03 && buf[7] == 0);
    CHECK(buf[8] == 0x44 && buf[9] == 0x33 && buf[10] == 0x22 && buf[11] == 0x11);
    CHECK(buf[12] == 0xfe && buf[15] == 0xff);
    CHECK(buf[16] == 0xd4 && buf[19] == 0xa1);
    CHECK(memcmp(buf + 20, px, MD_FRAME_BYTES) == 0);

    CHECK(md_decode_header(buf, sizeof buf, &out));
    CHECK(out.type == MD_TYPE_FRAME && out.flags == h.flags);
    CHECK(out.session == h.session && out.seq == h.seq && out.t_us == h.t_us);

    CHECK(!md_decode_header(buf, sizeof buf - 1, &out)); /* wrong length */
    buf[4] = 2;
    CHECK(!md_decode_header(buf, sizeof buf, &out)); /* wrong version */
    buf[4] = 1;
    buf[0] = 'X';
    CHECK(!md_decode_header(buf, sizeof buf, &out)); /* wrong magic */
}

static void test_status(void)
{
    uint8_t buf[MD_STATUS_LEN];
    struct md_head h = { 0 }, out;
    h.session = 5;
    h.flags = 0xff; /* must be cleared */
    CHECK(md_encode_status(buf, &h, MD_STATUS_NO_SOURCE) == 24);
    CHECK(md_decode_header(buf, sizeof buf, &out));
    CHECK(out.type == MD_TYPE_STATUS && out.flags == 0 && out.session == 5);
    CHECK(md_get_u32(buf + 20) == MD_STATUS_NO_SOURCE);
    CHECK(!md_decode_header(buf, 23, &out));
}

static void test_hello(void)
{
    uint8_t buf[MD_HELLO_MAX_LEN];
    struct md_head h = { 0 }, out;
    h.flags = MD_HELLO_WANT_FRAME_NOW;
    h.seq = 42;

    CHECK(md_encode_hello(buf, &h, NULL) == 20);
    CHECK(md_decode_header(buf, 20, &out) && out.type == MD_TYPE_HELLO && out.seq == 42);

    CHECK(md_encode_hello(buf, &h, "esp32-oled") == 30);
    CHECK(md_decode_header(buf, 30, &out));
    CHECK(memcmp(buf + 20, "esp32-oled", 10) == 0);

    /* Names are truncated to 32 bytes. */
    CHECK(md_encode_hello(buf, &h, "0123456789012345678901234567890123456789") == 52);
    CHECK(md_decode_header(buf, 52, &out));
    CHECK(!md_decode_header(buf, 53, &out));
    CHECK(!md_decode_header(buf, 19, &out));
}

static void test_unknown_type(void)
{
    uint8_t buf[MD_STATUS_LEN];
    struct md_head h = { 0 }, out;
    md_encode_status(buf, &h, 0);
    buf[5] = 0x7f;
    CHECK(!md_decode_header(buf, sizeof buf, &out));
}

int main(void)
{
    test_frame();
    test_status();
    test_hello();
    test_unknown_type();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("protocol: all checks passed\n");
    return 0;
}
