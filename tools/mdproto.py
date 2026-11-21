"""move-display wire protocol v1 in Python (docs/PROTOCOL.md), for PC tools."""

import struct

PORT = 7690
MAGIC = b"MDSP"
VERSION = 1

HELLO, FRAME, STATUS = 0x01, 0x02, 0x03
WANT_FRAME_NOW = 0x01
REFRESH, SOURCE_STALE = 0x01, 0x02
STOPPING, NO_SOURCE = 0, 1

HEADER = struct.Struct("<4sBBBBIII")
assert HEADER.size == 20
FRAME_BYTES = 1024
FRAME_LEN = HEADER.size + FRAME_BYTES
STATUS_LEN = HEADER.size + 4
assert FRAME_LEN == 1044 and STATUS_LEN == 24


def hello(session, seq=0, t_us=0, flags=0, name=b""):
    return HEADER.pack(MAGIC, VERSION, HELLO, flags, 0, session, seq, t_us) + name[:32]


def decode(data):
    """Returns (type, flags, session, seq, t_us, payload), or None to drop."""
    if len(data) < HEADER.size:
        return None
    magic, ver, typ, flags, _res, session, seq, t_us = HEADER.unpack_from(data)
    if magic != MAGIC or ver != VERSION:
        return None
    lengths = {FRAME: FRAME_LEN, STATUS: STATUS_LEN}
    if typ == HELLO:
        if not 20 <= len(data) <= 52:
            return None
    elif lengths.get(typ) != len(data):
        return None
    return typ, flags, session, seq, t_us, data[HEADER.size:]


def seq_newer(seq, last):
    """(int32_t)(seq - last) > 0, the client acceptance rule."""
    d = (seq - last) & 0xFFFFFFFF
    return 0 < d < 1 << 31


def pixel(frame, x, y):
    """SSD1306 page layout: byte page*128 + x, bit y % 8."""
    return (frame[(y // 8) * 128 + x] >> (y % 8)) & 1


def render(frame):
    """128x64 as 32 lines of Unicode half blocks."""
    rows = []
    for y in range(0, 64, 2):
        line = []
        for x in range(128):
            top, bot = pixel(frame, x, y), pixel(frame, x, y + 1)
            line.append(" ▀▄█"[top | (bot << 1)])
        rows.append("".join(line))
    return "\n".join(rows)
