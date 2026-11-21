# module/: Schwung tool and daemon (Move side)

Not implemented yet. Everything needed to start is in:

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
