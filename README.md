# move-display-module

Mirror the Ableton Move's screen to a bigger screen over Wi-Fi, with as
little latency as the link allows. This repo is the Move side: a
[Schwung](https://github.com/charlesvestal/schwung) tool, **Move Display**,
and the `move-display-d` daemon it starts. The daemon sends the Move's screen
to the receivers that ask for it:
[move-display-esp](https://github.com/cgoehl/move-display-esp), ESP-IDF
firmware for receiver boards (the M5Stack Tab5, full screen).

```
 Ableton Move (Linux, aarch64)                                 Tab5
 ┌──────────────────────────────────────────────┐           ┌──────────────┐
 │ MoveOriginal + schwung-shim.so               │           │              │
 │   composites the final screen every SPI      │           │  UDP :7690   │
 │   frame (2.9 ms) into                        │           │  FRAME ──►   │
 │   /dev/shm/schwung-display-live (1024 B)     │           │  scale ──►   │
 │                    │ mmap, read-only         │   Wi-Fi   │  panel       │
 │                    ▼                         │◄──HELLO───│              │
 │ move-display-d  (daemon, SCHED_OTHER, 0-2)  ─┼──FRAME───►│              │
 │                    ▲ start/stop              │◄───ssh────│ (start only) │
 │ Tools ▸ Move Display  (Schwung tool module)  │           └──────────────┘
 └──────────────────────────────────────────────┘
```

The wire protocol is [docs/PROTOCOL.md](docs/PROTOCOL.md); `daemon/protocol.h`
implements it. Nothing in Schwung is changed, and nothing starts at boot.

## Install

Needs Schwung on the Move.

1. Open Schwung Manager (`http://move.local:7700`).
2. **Install Custom Module** → **From GitHub URL**:
   `https://github.com/cgoehl/move-display-module`
3. Restart Schwung (or rescan modules) so that Tools lists **Move Display**.

Updates come the same way: Schwung Manager reads `release.json` from this
repo's `main` branch.

## Use

On the Move: Tools → **Move Display**, click the jog wheel to start or stop
the daemon. Back leaves the tool; the daemon keeps running until you stop it
or reboot. The tool screen lists the receivers that are connected.

Start switches on Schwung's Mirror Display for the session; Stop restores
the previous setting.

### Receiver keys (Tab5)

A Tab5 can start the daemon itself over ssh, so the mirror comes up when
you switch the Tab5 on, also when the Move booted straight into a
standalone such as Movy. It needs its key added once:

The Tab5 writes `move-display.key.pub` to its SD card on first boot. Add
that file (the `.pub`, never `move-display.key`, which is the private key)
in one of two ways:

- **On the Move:** copy it with Schwung Manager's file browser
  (`http://move.local:7700/files`) into `/data/UserData/move-display/keys/`,
  then open Tools → **Move Display**: it shows **New receiver key**; click
  to add it.
- **From a PC with ssh access to the Move** (Schwung's installation set that
  up): put the Tab5's SD card into the PC and run, with the path to the
  file on the card,

  ```sh
  scripts/add-receiver-key.sh /path/to/card/move-display.key.pub [move.local]
  ```

  or, without a clone of this repo,

  ```sh
  curl -fsSL https://raw.githubusercontent.com/cgoehl/move-display-module/main/scripts/add-receiver-key.sh \
      | sh -s -- /path/to/card/move-display.key.pub
  ```

  It copies the file to the Move as `ableton` and adds it the way the tool
  does. It needs the module installed.

The Tab5 tries again within 60 s (or reset it). The key can only start the
daemon (`restrict` plus a forced command in `ableton`'s `authorized_keys`).
To check it from the PC: `ssh -i /path/to/card/move-display.key
ableton@move.local` prints `started`, `running` or `stopped`. Stop in the
tool stays stopped: the Tab5 does not restart the daemon until you press
Start again. Keys → select a key → click removes it. Details:
move-display-esp's
[docs/SSH_START.md](https://github.com/cgoehl/move-display-esp/blob/main/docs/SSH_START.md).

## Develop on the PC

```sh
make -C daemon test   # protocol round-trip + integration test against the real binary

# Manual: daemon against a plain file, fake client drawing in the terminal
head -c 1024 /dev/urandom > frame.bin
daemon/build/move-display-d --run --source frame.bin --control none --state-dir ./state -v
tools/fake_client.py 127.0.0.1
```

`--control none` skips the mirror switch check. A missing control segment
counts as "on" anyway (no Schwung shim, e.g. Movy booted directly); only an
explicit 0 at offset 33 means off. The integration test also runs a
throwaway `sshd` (if installed) to check the receiver key's forced command. `tools/mdproto.py` is the protocol in Python for such
tools.

## Build and deploy

```sh
scripts/build.sh      # aarch64 static build in docker/podman → dist/move-display-module.tar.gz
scripts/install.sh    # build, stop the daemon, copy to ableton@move.local
scripts/add-receiver-key.sh KEY.pub   # add a receiver's ssh key on the Move
```

## Release

Bump `version` in `src/module.json`, then tag: `git tag v0.1.0 && git push
--tags`. The release workflow checks the tag against `module.json`, runs the
tests, builds, attaches `move-display-module.tar.gz` to the release and
rewrites `release.json` on `main`.

## Docs

- [docs/SCHWUNG_INTEGRATION.md](docs/SCHWUNG_INTEGRATION.md): everything
  the Move side depends on in Schwung (frame source, mirror switch, tool
  lifecycle, device rules, packaging).
- [docs/PROTOCOL.md](docs/PROTOCOL.md): the Wi-Fi wire protocol (v1), byte
  by byte. The contract between the daemon and every receiver.
- [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md): why it is built this way:
  Wi-Fi rather than USB-A MIDI, pixels rather than draw commands, UDP rather
  than TCP. The latency budget.
