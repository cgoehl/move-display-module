# move-display-module

The Move side of [move-display](https://github.com/cgoehl/move-display): a
[Schwung](https://github.com/charlesvestal/schwung) tool, **Move Display**,
and the `move-display-d` daemon it starts. The daemon sends the Move's screen
over Wi-Fi to the receivers that ask for it:

- [move-display](https://github.com/cgoehl/move-display): ESP32-C3/C6 with a
  128×64 OLED
- [move-display-tab5](https://github.com/cgoehl/move-display-tab5): M5Stack
  Tab5, full screen

The wire protocol is move-display's
[docs/PROTOCOL.md](https://github.com/cgoehl/move-display/blob/main/docs/PROTOCOL.md);
`daemon/protocol.h` implements it. Nothing in Schwung is changed.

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

## Develop on the PC

```sh
make -C daemon test   # protocol round-trip + integration test against the real binary

# Manual: daemon against a plain file, fake client drawing in the terminal
head -c 1024 /dev/urandom > frame.bin
daemon/build/move-display-d --run --source frame.bin --control none --state-dir ./state -v
tools/fake_client.py 127.0.0.1
```

`--control none` skips the mirror switch check (there is no Schwung control
segment on a PC). `tools/mdproto.py` is the protocol in Python for such
tools.

## Build and deploy

```sh
scripts/build.sh      # aarch64 static build in docker/podman → dist/move-display-module.tar.gz
scripts/install.sh    # build, stop the daemon, copy to ableton@move.local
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
- [ARCHITECTURE.md](https://github.com/cgoehl/move-display/blob/main/docs/ARCHITECTURE.md)
  in move-display: why Wi-Fi, UDP and whole frames.
