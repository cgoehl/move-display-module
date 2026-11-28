# Schwung integration (Move side)

Everything the Move side relies on in Schwung, and how the module and the
daemon fit in. Source references are to the Schwung repo at commit
`cd168db5` (host 1.9.4). Re-check them when Schwung moves on; none of this is
a documented module API.

## 1. The frame source: `/dev/shm/schwung-display-live`

| property | value |
|---|---|
| path | `/dev/shm/schwung-display-live` (`SHM_DISPLAY_LIVE` in `src/host/shadow_constants.h`) |
| size | exactly 1024 bytes, no header |
| layout | SSD1306 pages, see [PROTOCOL.md](https://github.com/cgoehl/move-display/blob/main/docs/PROTOCOL.md#frame-0x02-move--esp32) (`js_display_pack()` in `src/host/js_display.c`) |
| writer | the shim (`schwung-shim.so` inside MoveOriginal), on the audio thread, once per SPI frame (2.9 ms) |
| gate | written **only while the mirror switch is on** (`shadow_control->display_mirror`) |
| lifetime | created with `O_CREAT`, `ftruncate` and never unlinked (`src/host/shadow_shm_util.c`), so it **outlives shim restarts**, and an existing `mmap` stays valid across them |
| consistency | **no sequence counter**: a reader can catch a 1 KB copy half done. Read twice and compare (rule 2 in PROTOCOL.md). |

**What it contains** (`src/schwung_shim.c` around line 7470): the
**final composited screen**, whichever source is on the panel:

- a JACK app's display plus the shim's overlays (Skipback toast, recording
  dot, MIDI indicator), when one is active
- otherwise the **shadow UI** frame (`/schwung-display`, written by
  `shadow_ui` at the end of each drawing pass, 60 Hz), while Schwung's UI is
  shown
- otherwise **Move's own screen**, rebuilt from the 6 slices Move pushes
  through SPI; a full frame is copied in only once all 6 are seen, so roughly
  every 17 ms
- plus the recording dot when the sampler is recording

So **every write is a complete frame**: Schwung's views clear and redraw
before publishing, and Move's frame is published only after its last slice.
There is no separate "flush" to listen for. "The bytes changed" means "a new
frame is ready".

**Do not use** `/dev/shm/schwung-display`: that is the shadow UI's own frame
only, without Move's screen and without overlays.

Schwung's `display-server` (port 7681, the browser mirror) reads the same
segment the same way (`src/host/display_server.c`), so this source is unlikely
to change without notice.

## 2. The mirror switch

The shim writes the segment only while `display_mirror` is on. Ways to switch
it:

| where | effect |
|---|---|
| Global Settings → Display → **Mirror Display** (on the device) | persisted (`display_mirror_enabled` in `features.json`) |
| schwung-manager settings (web) | writes the control segment |
| JS `display_mirror_set(1)` from `shadow_ui` (so: from our tool) | control segment **and** `features.json` (persisted) |
| JS `display_mirror_set_shm(1)` | control segment only, **not persisted**: a reboot returns to the saved setting |
| `/dev/shm/schwung-control`, byte offset **33** (`uint8`, 0/1) | what schwung-manager reads and writes (`schwung-manager/shmconfig.go`, `offDisplayMirror = 33`) |

Plan: the tool uses `display_mirror_set_shm(1)` on Start and remembers the
previous value (`display_mirror_get()`). On Stop it restores that value. This
leaves the user's saved setting alone, and a reboot cleans up anything left
over. The daemon only **reads** offset 33, to set `SOURCE_STALE` and send
STATUS `NO_SOURCE`; it never writes the control segment.

Only an explicit **0** at offset 33 means "off". If the control segment does
not exist (or is shorter than 34 bytes), the daemon treats the switch as on:
booted straight into a standalone such as Movy, Schwung's shim never runs,
so there is no control segment, but `movy-host` still writes
`/dev/shm/schwung-display-live` (and stops writing it when its own Mirror
Display setting in `features.json` is off). Under Schwung the segment always
exists, so nothing changes there.

A daemon started over ssh by a receiver (section 3, "Receiver keys") does
not switch Mirror Display on; only the tool's Start does. With Mirror
Display off under Schwung, the receiver shows "no source".

The switch also enables Schwung's audio capture for the web mirror
(`schwung_shim.c:174`). That is a small extra cost on the audio thread while
the mirror is on; it is not ours to change.

## 3. The tool module

A Schwung **tool** (`component_type: "tool"`) shows up under Tools in the
shadow UI. Its UI is plain JS running inside `shadow_ui`, with that process's
host functions available. It only exists to start and stop the daemon; it does
not stay loaded.

### Files

```
src/
  module.json
  ui.js                      Start / Stop / status screen
  help.json                  optional, shown by Schwung's Module Help
daemon/
  move-display-d.c           the daemon (single C file, no deps beyond libc)
  protocol.h                 PROTOCOL.md as structs + _Static_asserts
  test_protocol.c, Makefile  host build and tests (make test)
tools/
  mdproto.py                 the protocol in Python
  fake_client.py             stand-in ESP32, draws frames in a terminal
  test_daemon.py             integration test of the real binary
scripts/
  build.sh                   container cross-compile → dist/move-display-module.tar.gz
  Dockerfile                 aarch64 toolchain
  install.sh                 dev deploy over ssh
release.json                   {version, download_url} for schwung-manager
```

`release.json` must be at the **repository root**: schwung-manager fetches
`https://raw.githubusercontent.com/<repo>/main/release.json`
(`resolveDownloadURL` in `schwung-manager/main.go`).

Installed by schwung-manager to
`/data/UserData/schwung/modules/tools/move-display/`.

### module.json (draft)

```json
{
  "id": "move-display",
  "name": "Move Display",
  "version": "0.1.0",
  "description": "Mirror the screen to an external ESP32 OLED over Wi-Fi",
  "author": "cgoehl",
  "component_type": "tool",
  "tool_config": {
    "interactive": true,
    "skip_file_browser": true,
    "overtake": false
  }
}
```

Reference tools in the Schwung tree: `src/modules/tools/config-test/` (minimal
interactive tool), `src/modules/tools/file-browser/`. Tool lifecycle:
`globalThis.init`, `tick`, `onMidiMessageInternal`, and `host_exit_module()`
to return to the Tools menu on Back. Full API: Schwung `docs/API.md` and
`docs/MODULES.md` (Tool modules section).

### Starting and stopping: `host_system_cmd`

`host_system_cmd(cmd)` (`src/shadow/shadow_ui.c:2247`) is the only way a tool
can run a program:

- **Allowlist by prefix:** `tar `, `cp `, `mv `, `mkdir `, `rm `, `ls `,
  `test `, `chmod `, `sh `. Our binary is not on it, so every call goes
  through `sh -c '...'`.
- It `fork`s, switches the child to `SCHED_OTHER` (shadow_ui runs at
  `SCHED_FIFO 70`, inherited from MoveOriginal's audio thread), `exec`s
  `/bin/sh -c`, then **waits** for the shell and returns its exit code (−1 on
  error). Nothing is returned except the code.

So all logic lives in the daemon binary, and the tool calls it with verbs:

| verb | does | tool reads |
|---|---|---|
| `move-display-d --start` | forks, `setsid()`, writes pid file, returns 0 at once; child runs the daemon | exit 0 = started (or already running) |
| `move-display-d --stop` | SIGTERM to the pid in the pid file, waits ≤ 1 s | exit 0 = stopped |
| `move-display-d --status` | `kill(pid, 0)` on the pid file | exit 0 = running, 1 = not |

```js
const D = "/data/UserData/schwung/modules/tools/move-display/move-display-d";
host_system_cmd("sh -c '" + D + " --start'");
```

The daemon detaches **itself** (double fork plus `setsid`). That avoids
depending on `nohup` or `setsid` being on the device, and the shell returns
immediately, so `host_system_cmd` does not block the UI. Verify on hardware
that the detached daemon survives leaving the tool and a `shadow_ui` restart.

Leaving the tool does not stop the daemon. The screen keeps mirroring while
you use the Move normally, which is the point. Stop is explicit (the tool's
Stop button), or it happens at reboot.

### Receiver keys: the Tab5 starts the daemon over ssh

The design is move-display-tab5's `docs/SSH_START.md`. The Move side:

- A receiver's public key goes into **`ableton`'s own**
  `/data/UserData/.ssh/authorized_keys` (never `/data/authorized_keys`,
  which applies to root too), as

  ```
  restrict,command="/data/UserData/schwung/modules/tools/move-display/move-display-d --start --auto" ecdsa-sha2-nistp256 AAAA… move-display-tab5
  ```

  so the key can start the daemon and nothing else: no shell, no pty, no
  forwarding, and the command the client sends is ignored.
- `--start --auto` prints one word for the receiver: `started`, `running`,
  `stopped` or `failed` (exit 1 only for `failed`).
- **Stop stays stopped.** The tool's Stop writes
  `/data/UserData/move-display/stopped` before stopping; its Start removes
  it. `--auto` does nothing while the file exists (also across reboots).
  Plain `--start` (the tool) ignores it.
- Adding: copy the `.pub` into `/data/UserData/move-display/keys/` (Schwung
  Manager's file browser, `:7700/files`). The tool asks "New receiver key"
  and on a jog click runs `--key-add FILE`, which validates the file (one
  `type base64 [comment]` line, no options of its own, the blob's type
  matching the line's), writes the line above (`.ssh` mode 700, the file
  600, other lines kept, written atomically; chowned to the home's owner
  when run as root), and deletes the file from `keys/`. By hand:
  `scripts/add-receiver-key.sh KEY.pub [host]`.
- Listing and removing: `--keys` writes `keys.json` (`pending`: files in
  `keys/`; `added`: our lines in `authorized_keys`), which the tool reads,
  since `host_system_cmd` returns only an exit code and there is no
  directory listing in the JS API. `--key-remove BASE64` deletes the line
  with that key. Only lines carrying the `--start --auto` forced command
  are listed or removed; other keys are never touched.

| verb | exit codes |
|---|---|
| `--keys` | 0, 1 cannot write `keys.json` |
| `--key-add FILE` | 0 added (or already there), 1 write error, 3 not a public key, 4 no such file / bad name |
| `--key-remove BASE64` | 0 removed, 1 write error, 4 not one of ours |

### Tool screen

```
 Move Display
 ─────────────────────
>Daemon     RUNNING
 Clients    1  (esp32-oled)
 Mirror     on
 Keys       1  (1 new)
 ─────────────────────
 Click: stop     Back: exit
```

Jog turn selects Daemon or Keys; click starts/stops or opens the key list
(`+` a waiting key: click adds it; an added key: click asks to remove it).
A key waiting in `keys/` is offered on its own page when the tool opens.

The client count and name can come from a small status file the daemon
rewrites (on change only) in its state directory, read with
`host_read_file()`.

## 4. Daemon rules on the device

These come from Schwung's device constraints (`CLAUDE.md` in the Schwung
repo):

- **Never write to `/tmp`** or anywhere on the root filesystem. It is about
  463 MB and usually 100% full. All state goes under `/data/UserData/`:
  - `/data/UserData/move-display/move-display.pid`
  - `/data/UserData/move-display/status.json` (rewritten on change only)
  - `/data/UserData/move-display/daemon.log` (rare lines only, size-capped;
    it is eMMC)
  - `/data/UserData/move-display/stopped` (left by the tool's Stop)
  - `/data/UserData/move-display/keys/` (receiver keys waiting to be
    added) and `keys.json`

  That directory is outside the module folder, so a module update does not
  wipe it.
- **Scheduling:** call `sched_setscheduler(SCHED_OTHER)` explicitly, and
  `sched_setaffinity` to **cores 0–2**. Core 3 belongs to the SPI/audio
  thread. Never take a realtime priority.
- **CPU:** a 1 kHz poll of a 1 KB `memcmp` plus an occasional `sendto` is
  well under 1% of a core. Use `clock_nanosleep(CLOCK_MONOTONIC,
  TIMER_ABSTIME)` against a deadline, not `usleep` after the work.
- **Mapping:** `open(O_RDONLY)` plus `mmap(PROT_READ, MAP_SHARED)` of exactly
  1024 bytes. If the file is missing or shorter (`fstat`), retry every 2 s;
  never map past the end (SIGBUS). Once mapped, keep it: the segment is never
  unlinked.
- **Never touch** any other Schwung segment for writing.
- **Process names:** Schwung's `install.sh` kills its own processes by a
  fixed name list, which does not include ours. A Schwung update therefore
  leaves our daemon running, and that is fine, because the segment survives
  the restart.
- **Module update:** the manager overwrites the module folder. Stop the
  daemon first (the tool can offer that), or the old binary keeps running
  until the next stop or reboot.

## 5. Build, package, release

Same pattern as every external Schwung module (Schwung `BUILDING.md`, the
"External Module Development" section of its `CLAUDE.md`):

- Cross-compile for **aarch64** in Docker (`${CROSS_PREFIX}gcc`). Link
  statically or against plain glibc only.
- `scripts/build.sh` produces `dist/move-display/`
  (module.json, ui.js, help.json, move-display-d) and
  `dist/move-display-module.tar.gz`. It uses docker or podman when
  no aarch64 gcc is on PATH, and links statically. Keep the
  executable bit in the tarball; the tool can `sh -c 'chmod +x ...'` as a
  fallback.
- `release.json` at the repo root on `main`:
  `{"version": "0.1.0", "download_url": "https://github.com/cgoehl/move-display-module/releases/download/v0.1.0/move-display-module.tar.gz"}`
- `.github/workflows/release.yml` on `v*` tags: checks the tag against
  `src/module.json`, runs the host tests, builds, attaches the
  tarball and rewrites `release.json`.
- Install: schwung-manager → Install Custom Module → From GitHub URL, or a
  catalog entry later.
- Dev loop: `scripts/install.sh [host]` builds, stops a running
  daemon, and copies `dist/move-display/` to
  `ableton@move.local:/data/UserData/schwung/modules/tools/move-display/`.
  A first install needs a Schwung restart or `host_rescan_modules()` before
  Tools lists it.

## 6. Debugging on the device

```bash
ssh ableton@move.local
xxd /dev/shm/schwung-display-live | head        # source alive? (mirror switch on?)
xxd -s 33 -l 1 /dev/shm/schwung-control         # mirror switch byte
cat /data/UserData/move-display/status.json
cat /data/UserData/.ssh/authorized_keys          # receiver keys
grep -E 'receiver|ssh' /data/UserData/move-display/daemon.log
```

Schwung's unified log (`touch /data/UserData/schwung/debug_log_on`, then
`tail -f /data/UserData/schwung/debug.log`) shows the tool's
`console.log()` output.

## 7. Open questions to verify on hardware

- Does the self-detached daemon survive `shadow_ui` restarting and the
  Move's own restart path (`restart-move.sh`)?
- Is `display_mirror_set_shm` enough, or does any Schwung sync write the
  persisted value back over it while the tool is not running?
- Can user `ableton` (or whoever runs `shadow_ui`) bind UDP 7690 on all
  interfaces? Is any firewall active?
- Measured end-to-end latency against the budget in
  [ARCHITECTURE.md](https://github.com/cgoehl/move-display/blob/main/docs/ARCHITECTURE.md).
