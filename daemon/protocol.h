/*
 * move-display wire protocol v1. The contract is move-display-module's
 * docs/PROTOCOL.md; this file mirrors it. Change PROTOCOL.md first.
 *
 * All integers little-endian, no padding. The structs are packed and every
 * wire size is pinned with _Static_assert. Encode/decode through the helpers
 * below so the byte order is explicit, not assumed from the host.
 */
#ifndef MOVE_DISPLAY_PROTOCOL_H
#define MOVE_DISPLAY_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MD_PORT 7690
#define MD_MAGIC0 'M'
#define MD_MAGIC1 'D'
#define MD_MAGIC2 'S'
#define MD_MAGIC3 'P'
#define MD_VERSION 1

#define MD_TYPE_HELLO 0x01
#define MD_TYPE_FRAME 0x02
#define MD_TYPE_STATUS 0x03

#define MD_HELLO_WANT_FRAME_NOW 0x01
#define MD_FRAME_REFRESH 0x01
#define MD_FRAME_SOURCE_STALE 0x02

#define MD_STATUS_STOPPING 0u
#define MD_STATUS_NO_SOURCE 1u

#define MD_FRAME_BYTES 1024
#define MD_HELLO_NAME_MAX 32

struct __attribute__((packed)) md_header {
    uint8_t magic[4];
    uint8_t version;
    uint8_t type;
    uint8_t flags;
    uint8_t reserved;
    uint32_t session;
    uint32_t seq;
    uint32_t t_us;
};

struct __attribute__((packed)) md_frame {
    struct md_header h;
    uint8_t pixels[MD_FRAME_BYTES];
};

struct __attribute__((packed)) md_status {
    struct md_header h;
    uint32_t code;
};

struct __attribute__((packed)) md_hello {
    struct md_header h;
    uint8_t name[MD_HELLO_NAME_MAX];
};

#define MD_HEADER_LEN 20
#define MD_FRAME_LEN (MD_HEADER_LEN + MD_FRAME_BYTES)
#define MD_STATUS_LEN (MD_HEADER_LEN + 4)
#define MD_HELLO_MIN_LEN MD_HEADER_LEN
#define MD_HELLO_MAX_LEN (MD_HEADER_LEN + MD_HELLO_NAME_MAX)

_Static_assert(sizeof(struct md_header) == MD_HEADER_LEN, "header is 20 bytes");
_Static_assert(sizeof(struct md_frame) == 1044, "FRAME is 1044 bytes");
_Static_assert(sizeof(struct md_status) == 24, "STATUS is 24 bytes");
_Static_assert(sizeof(struct md_hello) == MD_HELLO_MAX_LEN, "HELLO is at most 52 bytes");
_Static_assert(offsetof(struct md_header, session) == 8, "session at 8");
_Static_assert(offsetof(struct md_header, seq) == 12, "seq at 12");
_Static_assert(offsetof(struct md_header, t_us) == 16, "t_us at 16");

static inline void md_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint32_t md_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* Header fields in host byte order. */
struct md_head {
    uint8_t type;
    uint8_t flags;
    uint32_t session;
    uint32_t seq;
    uint32_t t_us;
};

static inline void md_encode_header(uint8_t *buf, const struct md_head *h)
{
    buf[0] = MD_MAGIC0;
    buf[1] = MD_MAGIC1;
    buf[2] = MD_MAGIC2;
    buf[3] = MD_MAGIC3;
    buf[4] = MD_VERSION;
    buf[5] = h->type;
    buf[6] = h->flags;
    buf[7] = 0;
    md_put_u32(buf + 8, h->session);
    md_put_u32(buf + 12, h->seq);
    md_put_u32(buf + 16, h->t_us);
}

/* Length check per type; 0 if the datagram must be dropped. */
static inline int md_length_ok(uint8_t type, size_t len)
{
    switch (type) {
    case MD_TYPE_HELLO:
        return len >= MD_HELLO_MIN_LEN && len <= MD_HELLO_MAX_LEN;
    case MD_TYPE_FRAME:
        return len == MD_FRAME_LEN;
    case MD_TYPE_STATUS:
        return len == MD_STATUS_LEN;
    default:
        return 0;
    }
}

/* Returns 1 and fills *h if magic, version and length are valid. */
static inline int md_decode_header(const uint8_t *buf, size_t len, struct md_head *h)
{
    if (len < MD_HEADER_LEN)
        return 0;
    if (buf[0] != MD_MAGIC0 || buf[1] != MD_MAGIC1 || buf[2] != MD_MAGIC2 ||
        buf[3] != MD_MAGIC3 || buf[4] != MD_VERSION)
        return 0;
    if (!md_length_ok(buf[5], len))
        return 0;
    h->type = buf[5];
    h->flags = buf[6];
    h->session = md_get_u32(buf + 8);
    h->seq = md_get_u32(buf + 12);
    h->t_us = md_get_u32(buf + 16);
    return 1;
}

static inline size_t md_encode_frame(uint8_t buf[MD_FRAME_LEN], const struct md_head *h,
                                     const uint8_t pixels[MD_FRAME_BYTES])
{
    struct md_head hh = *h;
    hh.type = MD_TYPE_FRAME;
    md_encode_header(buf, &hh);
    memcpy(buf + MD_HEADER_LEN, pixels, MD_FRAME_BYTES);
    return MD_FRAME_LEN;
}

static inline size_t md_encode_status(uint8_t buf[MD_STATUS_LEN], const struct md_head *h,
                                      uint32_t code)
{
    struct md_head hh = *h;
    hh.type = MD_TYPE_STATUS;
    hh.flags = 0;
    md_encode_header(buf, &hh);
    md_put_u32(buf + MD_HEADER_LEN, code);
    return MD_STATUS_LEN;
}

static inline size_t md_encode_hello(uint8_t buf[MD_HELLO_MAX_LEN], const struct md_head *h,
                                     const char *name)
{
    struct md_head hh = *h;
    size_t n = name ? strlen(name) : 0;
    if (n > MD_HELLO_NAME_MAX)
        n = MD_HELLO_NAME_MAX;
    hh.type = MD_TYPE_HELLO;
    md_encode_header(buf, &hh);
    if (n)
        memcpy(buf + MD_HEADER_LEN, name, n);
    return MD_HEADER_LEN + n;
}

#endif
