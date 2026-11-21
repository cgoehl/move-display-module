# module/: Schwung tool and daemon (Move side)

Implemented, tested on the PC, **not yet run on a Move** (see the open
questions in SCHWUNG_INTEGRATION.md section 7). Design is in:

- [../docs/SCHWUNG_INTEGRATION.md](../docs/SCHWUNG_INTEGRATION.md): file
  layout, draft `module.json`, start/stop verbs, device rules, build and
  release.
- [../docs/PROTOCOL.md](../docs/PROTOCOL.md): what the daemon sends and
  accepts.

Build order:

1. `daemon/protocol.h`, and a host-side test that round-trips every message
   and pins the sizes (20 / 1044 / 24).
2. `daemon/move-display-d.c`, runnable on a Linux PC against a plain 1024-byte
   file standing in for `/dev/shm/schwung-display-live` (make the path an
   option).
3. A PC-side fake client (Python is fine) that sends HELLO and renders frames
   in a terminal or window. That lets the daemon be finished before any
   firmware exists.
4. `src/ui.js` and `src/module.json`, then the Docker build and on-device
   tests.

## Develop on the PC

```sh
cd module/daemon
make test        # protocol round-trip + integration test against the real binary

# Manual: daemon against a plain file, fake client drawing in the terminal
head -c 1024 /dev/urandom > /tmp/frame.bin
build/move-display-d --run --source /tmp/frame.bin --control none --state-dir ./state -v
../tools/fake_client.py 127.0.0.1
```

`--control none` skips the mirror switch check (there is no Schwung control
segment on a PC). `tools/mdproto.py` is the protocol in Python for such
tools.

## Build and install on the Move

```sh
module/scripts/build.sh            # aarch64 static build in docker/podman → module/dist/
module/scripts/install.sh          # build, stop the daemon, copy to move.local
```

Then on the Move: Tools → Move Display, click the jog wheel to start.
