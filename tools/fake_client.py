#!/usr/bin/env python3
"""Stand-in for a receiver: says HELLO, draws received frames in the terminal.

    fake_client.py [host] [--port 7690] [--name fake] [--quiet]

Follows the client rules of docs/PROTOCOL.md (session/seq acceptance,
3 s no-signal, WANT_FRAME_NOW after no-signal), so it also checks the daemon.
"""

import argparse
import os
import random
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mdproto as p  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("host", nargs="?", default="move.local")
    ap.add_argument("--port", type=int, default=p.PORT)
    ap.add_argument("--name", default="fake-client")
    ap.add_argument("--quiet", action="store_true", help="no drawing, one line per frame")
    a = ap.parse_args()

    addr = (socket.gethostbyname(a.host), a.port)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(0.05)
    session = random.getrandbits(32) or 1

    srv_session = None
    last_seq = 0
    drawn_seq = drawn_t = 0
    want_now = True
    last_frame_at = time.monotonic()
    no_signal = False
    next_hello = 0.0
    frames = 0

    while True:
        now = time.monotonic()
        if now >= next_hello:
            flags = p.WANT_FRAME_NOW if want_now else 0
            sock.sendto(p.hello(session, drawn_seq, drawn_t, flags, a.name.encode()), addr)
            want_now = False
            next_hello = now + 1.0
        try:
            data, _ = sock.recvfrom(2048)
        except socket.timeout:
            data = None
        now = time.monotonic()
        if data:
            m = p.decode(data)
            if m is None:
                continue
            typ, flags, sess, seq, t_us, payload = m
            if typ == p.FRAME:
                if sess != srv_session or p.seq_newer(seq, last_seq):
                    srv_session, last_seq = sess, seq
                    drawn_seq, drawn_t = seq, t_us
                    last_frame_at = now
                    no_signal = False
                    frames += 1
                    tags = ("R" if flags & p.REFRESH else "-") + ("S" if flags & p.SOURCE_STALE else "-")
                    if a.quiet:
                        print(f"frame seq={seq} flags={tags}", flush=True)
                    else:
                        sys.stdout.write("\x1b[H\x1b[2J" + p.render(payload) +
                                         f"\nseq={seq} flags={tags} frames={frames}\n")
                        sys.stdout.flush()
            elif typ == p.STATUS:
                code = int.from_bytes(payload, "little")
                print("STATUS", {p.STOPPING: "STOPPING", p.NO_SOURCE: "NO_SOURCE"}.get(code, code),
                      flush=True)
                if code == p.STOPPING:
                    no_signal = True
                    want_now = True
        if not no_signal and now - last_frame_at > 3.0:
            no_signal = True
            want_now = True
            print("no signal", flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
