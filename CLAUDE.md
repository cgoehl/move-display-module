# CLAUDE.md

The Move side of move-display: a Schwung tool module (`src/`) plus the
`move-display-d` daemon (`daemon/`, C, aarch64, runs on the Move).

Related repos (checked out next to this one):

- `../move-display`: the ESP32-C3/C6 receiver and the shared docs.
  `docs/PROTOCOL.md` there is **the contract**. Change it first, then
  `daemon/protocol.h` and the receivers, and bump `version` on any
  incompatible change.
- `../move-display-tab5`: the M5Stack Tab5 receiver. It copies
  `daemon/protocol.h` verbatim and runs its interop test against this daemon.
- `../schwung` (upstream `charlesvestal/schwung`). This project must **not**
  require changes to it.

Read before working:

- `docs/SCHWUNG_INTEGRATION.md`: before touching anything on the Move side.
- move-display's `docs/ARCHITECTURE.md`: do not reopen USB-A MIDI or
  draw-command interception without new facts.

## Device rules (from Schwung, non-negotiable)

- Never write to `/tmp` or the root filesystem on the Move; use
  `/data/UserData/move-display/`.
- The daemon runs `SCHED_OTHER`, pinned to cores 0–2. Core 3 is the audio/SPI
  thread.
- Only **read** Schwung's shared memory. Map exactly the size that exists.
- Device access: `ssh ableton@move.local`.

## Conventions

- C: snake_case, explicit little-endian packed structs, `_Static_assert` on
  every wire size.
- Keep the daemon a single C file with libc only, runnable on a PC against a
  plain file, so it can be tested without a Move (`make -C daemon test`).
- `release.json` stays at the repo root (Schwung Manager fetches it from
  `main`); the release workflow rewrites it.
