#!/usr/bin/env python3
"""Integration test: runs the real daemon against plain files on the PC.

    test_daemon.py path/to/move-display-d

Covers the daemon rules in docs/PROTOCOL.md: immediate frame on HELLO,
change detection, refresh, SOURCE_STALE, NO_SOURCE, late source, dropping
bad datagrams, status.json, and STOPPING on --stop.
"""

import json
import os
import random
import socket
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mdproto as p  # noqa: E402

DAEMON = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/move-display-d")
failures = 0


def check(cond, what):
    global failures
    print(("ok   " if cond else "FAIL ") + what, flush=True)
    if not cond:
        failures += 1


class Env:
    def __init__(self, tmp, source_present=True):
        self.dir = tmp
        self.source = os.path.join(tmp, "display-live")
        self.control = os.path.join(tmp, "control")
        self.state = os.path.join(tmp, "state")
        self.port = random.randint(20000, 60000)
        if source_present:
            self.write_frame(bytes(1024))
        self.set_mirror(1)

    def write_frame(self, data):
        # Write in place, like the shim (the daemon keeps its mmap).
        mode = "r+b" if os.path.exists(self.source) else "wb"
        with open(self.source, mode) as f:
            f.write(data)

    def set_mirror(self, v):
        b = bytearray(64)
        b[33] = v
        with open(self.control, "wb") as f:
            f.write(b)

    def daemon(self, verb):
        return subprocess.run([DAEMON, "--" + verb, "--source", self.source, "--control",
                               self.control, "--state-dir", self.state, "--port",
                               str(self.port)], timeout=5).returncode


class Client:
    def __init__(self, port, name=b"test"):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.addr = ("127.0.0.1", port)
        self.name = name
        self.session = random.getrandbits(32) or 1

    def hello(self, flags=0, seq=0):
        self.sock.sendto(p.hello(self.session, seq, 0, flags, self.name), self.addr)

    def recv(self, timeout):
        """Next valid message within timeout, or None."""
        end = time.monotonic() + timeout
        while True:
            left = end - time.monotonic()
            if left <= 0:
                return None
            self.sock.settimeout(left)
            try:
                data, _ = self.sock.recvfrom(2048)
            except socket.timeout:
                return None
            m = p.decode(data)
            if m:
                return m

    def recv_type(self, typ, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            m = self.recv(end - time.monotonic())
            if m and m[0] == typ:
                return m
        return None


def frame_with(byte):
    return bytes([byte]) * 1024


def test_main(tmp):
    e = Env(tmp)
    check(e.daemon("start") == 0, "--start returns 0")
    check(e.daemon("status") == 0, "--status: running")
    check(e.daemon("start") == 0, "--start again: already running, 0")

    c = Client(e.port, b"esp32-oled")
    c.hello()
    m = c.recv_type(p.FRAME, 0.5)
    check(m is not None and m[5] == bytes(1024), "HELLO from new client gets an immediate frame")
    check(m is not None and m[1] == 0, "frame flags 0 while live")
    first_seq, session = (m[3], m[2]) if m else (0, 0)

    e.write_frame(frame_with(0xAA))
    m = c.recv_type(p.FRAME, 0.5)
    check(m is not None and m[5] == frame_with(0xAA), "changed pixels are sent")
    check(m is not None and m[3] == first_seq + 1 and m[2] == session, "seq +1, same session")

    m = c.recv_type(p.FRAME, 1.5)
    check(m is not None and m[1] & p.REFRESH and m[5] == frame_with(0xAA), "refresh after 1 s")

    c.hello(flags=p.WANT_FRAME_NOW)
    m = c.recv_type(p.FRAME, 0.3)
    check(m is not None and not m[1] & p.REFRESH, "WANT_FRAME_NOW gets a frame at once")

    with open(os.path.join(e.state, "status.json")) as f:
        st = json.load(f)
    check(st["source"] == "live" and st["clients"][0]["name"] == "esp32-oled",
          "status.json lists the client")

    # Bad datagrams: dropped, never answered.
    bad = Client(e.port)
    bad.sock.sendto(b"MDSP\x02\x01" + bytes(14), bad.addr)
    bad.sock.sendto(b"XXXX\x01\x01" + bytes(14), bad.addr)
    bad.sock.sendto(b"MDSP\x01\x01" + bytes(10), bad.addr)
    check(bad.recv(0.3) is None, "bad version/magic/length get no reply")

    e.set_mirror(0)
    c.hello()
    m = c.recv_type(p.FRAME, 1.5)
    check(m is not None and m[1] & p.SOURCE_STALE, "mirror off: frames carry SOURCE_STALE")
    m = c.recv_type(p.STATUS, 2.5)
    check(m is not None and int.from_bytes(m[5], "little") == p.NO_SOURCE,
          "mirror off > 2 s: STATUS NO_SOURCE")
    e.set_mirror(1)

    c.hello()
    check(e.daemon("stop") == 0, "--stop returns 0")
    m = c.recv_type(p.STATUS, 1.0)
    check(m is not None and int.from_bytes(m[5], "little") == p.STOPPING, "STATUS STOPPING on stop")
    check(e.daemon("status") == 1, "--status: not running")
    check(not os.path.exists(os.path.join(e.state, "move-display.pid")), "pid file removed")
    check(e.daemon("stop") == 0, "--stop when not running returns 0")


def test_late_source(tmp):
    e = Env(tmp, source_present=False)
    check(e.daemon("start") == 0, "starts without a source")
    c = Client(e.port)
    c.hello()
    check(c.recv_type(p.FRAME, 0.5) is None, "no frame without a source")
    m = c.recv_type(p.STATUS, 2.5)
    check(m is not None and int.from_bytes(m[5], "little") == p.NO_SOURCE, "NO_SOURCE after 2 s")
    e.write_frame(frame_with(0x55))
    c.hello()
    m = c.recv_type(p.FRAME, 3.0)
    check(m is not None and m[5] == frame_with(0x55), "picks the source up once it appears")
    e.daemon("stop")


def test_short_source(tmp):
    e = Env(tmp, source_present=False)
    with open(e.source, "wb") as f:
        f.write(bytes(100))  # shorter than 1024: must not be mapped (SIGBUS)
    check(e.daemon("start") == 0, "starts with a short source")
    c = Client(e.port)
    c.hello()
    check(c.recv_type(p.FRAME, 0.5) is None, "short source is not mapped")
    check(e.daemon("status") == 0, "still running")
    e.daemon("stop")


def test_port_in_use(tmp):
    e = Env(tmp)
    blocker = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    blocker.bind(("0.0.0.0", e.port))
    check(e.daemon("start") == 1, "--start fails (1) when the port is taken")
    blocker.close()


if __name__ == "__main__":
    for t in (test_main, test_late_source, test_short_source, test_port_in_use):
        print(f"--- {t.__name__}")
        with tempfile.TemporaryDirectory() as d:
            t(d)
    print("all passed" if not failures else f"{failures} failed")
    sys.exit(1 if failures else 0)
