# Wire protocol v1

Transport: **UDP**. The daemon listens on **port 7690** on the Move (all
interfaces). A receiver (client) sends from any port; the daemon replies to
the source address and port of the HELLO. The daemon is `daemon/` in this
repo; `daemon/protocol.h` implements this document, and receivers copy that
header verbatim (move-display-tab5's `core/protocol.h`).

Port 7690 is not used by Schwung (it uses 7681 for display-server and 7700
for schwung-manager). If it ever collides, make it configurable on both sides.

All multi-byte integers are **little-endian** (native on both the
ESP32-P4 and aarch64). There is no padding. Lay structs out explicitly or use
`__attribute__((packed))`, and pin the sizes with `_Static_assert`.

## Common header (20 bytes)

| offset | size | field | meaning |
|---|---|---|---|
| 0 | 4 | `magic` | ASCII `MDSP` (`0x4D 0x44 0x53 0x50`) |
| 4 | 1 | `version` | `1` |
| 5 | 1 | `type` | message type, see below |
| 6 | 1 | `flags` | per type |
| 7 | 1 | `reserved` | `0` on send, ignored on receive |
| 8 | 4 | `session` | random u32, chosen once when the sender starts |
| 12 | 4 | `seq` | per type, see below |
| 16 | 4 | `t_us` | sender's monotonic clock in microseconds, wrapping (u32) |

Receivers **drop** any datagram whose magic or version does not match, or
whose length is wrong for its type. They never reply to it.

## Types

| type | name | direction | total length |
|---|---|---|---|
| `0x01` | HELLO | receiver → Move | 20, or 20 + name (≤ 32) |
| `0x02` | FRAME | Move → receiver | 20 + 1024 = **1044** |
| `0x03` | STATUS | Move → receiver | 20 + 4 = 24 |

### HELLO (`0x01`), receiver → Move

Sent once at start (as soon as Wi-Fi is up) and then **every 1000 ms**.

- `session`: the receiver's own boot id (random per boot).
- `seq`: the `seq` of the last FRAME it drew (0 if none).
- `t_us`: the `t_us` **echoed from that last drawn FRAME** (0 if none). This
  lets the daemon log an approximate "frame sent → known drawn" figure. It is
  not exact, since the next hello can come up to a second later.
- `flags`: bit 0 `WANT_FRAME_NOW`: ask for an immediate frame (set on the
  first hello after boot or after a "no signal" state).
- Optional payload: a UTF-8 client name, up to 32 bytes, not NUL-terminated.
  Used only for logging.

### FRAME (`0x02`), Move → receiver

The whole screen, every time.

- `session`: the daemon's id, random per daemon start.
- `seq`: increments by 1 per FRAME sent (per daemon, not per client); wraps.
- `t_us`: the daemon's `CLOCK_MONOTONIC` in µs when the frame was read.
- `flags`:
  - bit 0 `REFRESH`: sent by the periodic refresh, not because pixels changed
    (the content is identical to the previous frame)
  - bit 1 `SOURCE_STALE`: the daemon cannot currently confirm that the source
    is live (mirror switch off, or source segment missing). Only an
    explicit "off" counts: without Schwung's control segment (a standalone
    such as Movy booted directly) the switch is taken as on. The payload is
    the last known frame. The client may show an indicator.
- Payload: **1024 bytes, SSD1306 page layout**, exactly as Schwung stores it:

```
byte index  i = page * 128 + x          page 0..7, x 0..127
bit         j = y - page * 8            y = 0..63, bit 0 (LSB) = top row of the page
value       1 = pixel lit, 0 = dark
```

This is the SSD1306 GDDRAM page-addressing layout the Move's own panel uses.
Orientation, scaling and colours are the receiver's business, not part of
the protocol (the Tab5 rotates and scales it, `core/md_render.c`).

### STATUS (`0x03`), Move → receiver

- `flags`: unused (0).
- Payload: `u32 code`:
  - `0` `STOPPING`: the daemon is shutting down cleanly (sent once to every
    client)
  - `1` `NO_SOURCE`: the source has been unavailable for more than 2 s (sent
    once when it starts, then every 1000 ms while it lasts)

## Rules: daemon (Move side)

1. **Clients.** Keep a table of up to 4 clients, keyed by source IP and port.
   A HELLO adds or refreshes an entry. An entry with no HELLO for **5000 ms**
   is dropped silently.
2. **Change detection.** Poll the source at about **1 kHz**. Take a frame by
   copying the 1024 bytes twice and accepting only when both copies match
   (Schwung's segment has no sequence counter, so this guards against a torn
   read). Retry otherwise. If it differs from the last sent frame, send it.
3. **Refresh.** If nothing was sent for **1000 ms**, send the current frame
   with `REFRESH` set. This repairs a lost datagram and acts as a keepalive.
4. **Immediate frame** on a HELLO from a new client, or one with
   `WANT_FRAME_NOW`.
5. **No queueing.** Never buffer frames. If `sendto` fails with
   `EAGAIN`/`ENOBUFS`, skip that frame; the next change or refresh carries
   the truth. Rate is naturally bounded by Schwung (≤ 344 Hz); no extra cap
   is needed, but a minimum interval (for example 2 ms) is allowed.
6. **Stop.** On SIGTERM or SIGINT, send STATUS `STOPPING` to all clients,
   then exit.

## Rules: client (receiver side)

1. **Accepting a FRAME.** If `session` differs from the last accepted one,
   accept the frame and adopt the new session (the daemon restarted).
   Otherwise accept only if `(int32_t)(seq - last_seq) > 0`; drop older or
   duplicate frames.
2. **Draw as soon as a frame is accepted.** No buffering, no frame pacing.
   If a frame arrives while the panel transfer of the previous one is still
   running, keep only the newest pending frame.
3. A frame with `REFRESH` whose content matches what is shown may skip the
   panel write.
4. **No signal.** If no FRAME arrives for **3000 ms**, or STATUS `STOPPING`
   arrives, show a "no signal" state. Keep sending HELLO (with
   `WANT_FRAME_NOW` on the first one after that).
5. **Wi-Fi power saving off** (on ESP-IDF `esp_wifi_set_ps(WIFI_PS_NONE)`).
   It is the largest single latency factor on this path.
6. **Finding the Move.** Resolve `move.local` via mDNS (the Tab5 uses
   lwIP's mDNS lookup through `getaddrinfo`), with a configurable fixed IP
   as fallback. A Move whose
   hostname was changed (for example `move-2` with two Moves on one network)
   needs the configured name.

## Versioning

`version` is bumped on any incompatible change. Both sides drop other
versions. New optional fields go into new message types or `flags` bits, not
into the existing layouts.

## Ideas parked for later

- Page-diff frames (a bitmask of changed pages plus only those pages). Not
  needed at Wi-Fi bandwidth.
- Input from the receiver back to the Move (touch on the Tab5). Blocked by
  the "only read Schwung's shared memory" rule; see move-display-tab5's
  `docs/CONCEPT.md`, "Touch".
