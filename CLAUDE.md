# CLAUDE.md

Mirror the Ableton Move's screen to an external screen over Wi-Fi. This repo
is the Move side: a Schwung tool module (`src/`) plus the `move-display-d`
daemon (`daemon/`, C, aarch64, runs on the Move), and the shared docs:

- `docs/PROTOCOL.md`: **the contract** between the daemon and every
  receiver. Change it first, then `daemon/protocol.h` and the receivers, and
  bump `version` on any incompatible change.

Related repos (checked out next to this one):

- `../move-display-esp`: the receiver firmware (ESP-IDF; boards behind a
  HAL, the M5Stack Tab5 first). It copies
  `daemon/protocol.h` verbatim and runs its interop tests (UDP and ssh
  start) against this daemon.
- `../schwung` (upstream `charlesvestal/schwung`). This project must **not**
  require changes to it.

Read before working:

- `docs/SCHWUNG_INTEGRATION.md`: before touching anything on the Move side.
- `docs/ARCHITECTURE.md`: why Wi-Fi, UDP and whole frames. Do not reopen
  USB-A MIDI or draw-command interception without new facts; both were
  investigated and rejected for measured reasons.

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
