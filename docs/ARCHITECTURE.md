# Architecture and design decisions

## Goal

Show the Move's 128×64 screen on a bigger external screen (the M5Stack
Tab5's 5" panel) with the lowest practical latency. It is not a phone, it
is not a browser, and it must not take anything away from the Move's own
MIDI or USB.

## Components

1. **Frame source (existing, in Schwung).** Schwung's shim writes the final
   composited screen into `/dev/shm/schwung-display-live`. That covers Move's
   own UI, Schwung's UI, modules and overlays. See
   [SCHWUNG_INTEGRATION.md](SCHWUNG_INTEGRATION.md).
2. **`move-display-d` (this repo, `daemon/`).** A small native Linux daemon
   on the Move. It maps that segment read-only, notices changes and sends
   whole frames over UDP to any receiver that has said hello.
3. **Tool module (this repo, `src/`).** A Schwung tool, listed under Tools,
   that starts and stops the daemon, switches on Schwung's mirror switch,
   and adds or removes the receivers' ssh keys. There is no autostart.
4. **Receiver: [move-display-esp](https://github.com/cgoehl/move-display-esp)** (the M5Stack Tab5 first).
   Joins Wi-Fi, says hello to the Move and draws every frame it receives,
   scaled to its panel. When the daemon does not answer, it starts it over
   ssh (`docs/SSH_START.md` there).

## Decisions

### Wi-Fi, not USB-A MIDI SysEx

Investigated first, and rejected for latency and reliability. The numbers
come from Schwung's own measurements (`docs/SYSEX.md` and
`docs/E16_REMOTE.md` in the Schwung repo):

- Only about 12 USB-MIDI packets (36 bytes) of Schwung's own output fit into
  each 2.9 ms SPI frame, and they share 20 slots with Move's own MIDI and LED
  traffic. That is about 12 KB/s. A full frame (1024 B, 1171 B once packed
  into 7-bit bytes) takes about 100 ms.
- A long SysEx message gets Move's own notes and clock spliced into it. The
  OXI E16 full-screen mirror garbled because of this and was never fixed.
  Chunks of 12 packets or fewer arrive intact, but then a full frame needs
  about 37 chunks.
- The XMOS USB host passes SysEx only to single-jack USB-MIDI devices.
- USB-A devices are not visible to Linux at all: the XMOS chip owns that port
  and passes only MIDI over SPI. A raw or vendor-class USB device cannot be
  reached from a Linux program. The Move's USB-C port is a device port, not a
  host port.

Wi-Fi has a hundred times the bandwidth, takes no USB port, and a Linux
program can reach it with no change to Schwung.

### Whole frames, not diffs, and not draw commands

- With Wi-Fi bandwidth, a full 1024-byte frame per change costs nothing
  (350 KB/s even at the 344 Hz ceiling, and typically far less). Whole frames
  mean nothing to reassemble and no stale regions: every packet is a complete
  truth.
- Intercepting draw calls (`js_display.c` in Schwung) was considered and
  rejected:
  - It does not see Move's own screen, which is pixels only, pushed by a
    statically linked binary.
  - It does not see the shim's overlays or JACK/norns apps either.
  - Every view redraws the whole scene immediate-mode, so a command stream is
    not smaller than pixels.
  - The receiver would need a pixel-exact copy of Schwung's renderer and
    every module's fonts and images.
  - Latency would not improve: a frame is only complete at the frame
    boundary, either way.

### UDP, not TCP

The stream is "the latest frame wins". With TCP, one lost Wi-Fi packet blocks
everything behind it until it is resent, which on Linux takes at least 200 ms.
The screen freezes and then replays stale frames. With UDP, each datagram is
a complete frame with a sequence number. A loss is replaced by the next frame
or by the periodic refresh, and the receiver drops anything older than what
it last drew. 1044 bytes fit one datagram (under the 1472-byte payload of a
1500-byte MTU), so there is no IP fragmentation.

### Client announces itself (HELLO), the daemon answers

The receiver sends a HELLO every second to `move.local:7690`. The daemon
streams to each source address that said hello recently, and stops once the
hellos stop. That covers discovery (mDNS on the receiver side, or a fixed
IP), liveness, and several screens at once (up to 4), with no connection
state to manage.

## Latency budget (estimated, to be measured)

| stage | expected |
|---|---|
| Change lands in `schwung-display-live` | ≤ 2.9 ms after the frame is final (Move's own screen arrives in 6 slices, so a complete native frame lands every ~17 ms) |
| Daemon notices (polls at 1 kHz, compares 1 KB) | ≤ 1 ms |
| `sendto` → Wi-Fi → receiver | ~2–10 ms, **only with the receiver's Wi-Fi power saving OFF** (`esp_wifi_set_ps(WIFI_PS_NONE)`); with it on, 100 ms+ spikes |
| Tab5: scale into the hidden framebuffer, show it | render ≈ 1 ms, then up to one panel refresh until it is shown (double-buffered, no tearing) |
| **Total** | **~5–15 ms** plus up to one panel refresh |

For comparison, the existing browser mirror shows about 200 ms. It polls at
30 Hz, goes through an SSE connection and a proxy, and once the page has been
clicked, holds every picture back by the audio buffer (≥150 ms) to keep it in
sync with the sound.

## Out of scope (for now)

- Start at boot on the Move. Not needed: a receiver may start the daemon on
  demand over ssh, with a key that can only run `move-display-d --start
  --auto` (the Tab5 does, see move-display-esp's `docs/SSH_START.md`). That
  works however the Move was booted, including straight into a standalone
  like Movy, which publishes its screen to the same segment.
- Sending input from the receiver back to the Move (see PROTOCOL.md, "Ideas
  parked for later").
- Authentication: plain UDP on the local network, the same exposure as
  Schwung's existing web mirror (which serves the same pixels to the LAN on
  port 7681).
