#!/usr/bin/env python3
"""Integration test: runs the real daemon against plain files on the PC.

    test_daemon.py path/to/move-display-d

Covers the daemon rules in docs/PROTOCOL.md: immediate frame on HELLO,
change detection, refresh, SOURCE_STALE, NO_SOURCE, late source, dropping
bad datagrams, status.json, and STOPPING on --stop. Then docs/SSH_START.md:
a missing control segment means "on", --start --auto and the `stopped` file,
receiver keys in authorized_keys, and (if sshd is installed) a real ssh
login that runs the forced command.
"""

import json
import os
import random
import shutil
import socket
import stat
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

    def args(self):
        return ["--source", self.source, "--control", self.control, "--state-dir", self.state,
                "--port", str(self.port), "--ssh-dir", os.path.join(self.dir, "home", ".ssh")]

    def daemon(self, verb, *extra):
        return subprocess.run([DAEMON, "--" + verb, *extra, *self.args()], timeout=5).returncode

    def daemon_out(self, verb, *extra):
        r = subprocess.run([DAEMON, "--" + verb, *extra, *self.args()], timeout=5,
                           capture_output=True, text=True)
        return r.returncode, r.stdout.strip()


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

    c = Client(e.port, b"tab5-bench")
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
    check(st["source"] == "live" and st["clients"][0]["name"] == "tab5-bench",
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


def test_control_missing(tmp):
    e = Env(tmp)
    os.unlink(e.control)  # no Schwung shim, e.g. Movy booted directly
    check(e.daemon("start") == 0, "starts without a control segment")
    c = Client(e.port)
    c.hello()
    m = c.recv_type(p.FRAME, 0.5)
    check(m is not None and not m[1] & p.SOURCE_STALE, "no control segment: mirror on, live")
    m = c.recv_type(p.STATUS, 2.5)
    check(m is None, "no control segment: no NO_SOURCE")
    with open(e.control, "wb") as f:
        f.write(bytes(10))  # too short to hold offset 33
    c.hello(flags=p.WANT_FRAME_NOW)
    time.sleep(0.3)
    c.hello(flags=p.WANT_FRAME_NOW)
    m = c.recv_type(p.FRAME, 0.5)
    check(m is not None and not m[1] & p.SOURCE_STALE, "short control segment: still on")
    e.daemon("stop")


def test_auto_start(tmp):
    e = Env(tmp)
    os.makedirs(e.state)
    stopped = os.path.join(e.state, "stopped")
    open(stopped, "w").close()
    check(e.daemon_out("start", "--auto") == (0, "stopped"), "--auto with 'stopped': exit 0, 'stopped'")
    check(e.daemon("status") == 1, "--auto with 'stopped': not started")
    check(e.daemon("start") == 0 and e.daemon("status") == 0, "plain --start ignores 'stopped'")
    check(e.daemon_out("start", "--auto") == (0, "stopped"), "--auto, running but 'stopped': 'stopped'")
    e.daemon("stop")
    os.unlink(stopped)
    check(e.daemon_out("start", "--auto") == (0, "started"), "--auto: 'started'")
    check(e.daemon("status") == 0, "--auto: running")
    check(e.daemon_out("start", "--auto") == (0, "running"), "--auto again: 'running'")
    e.daemon("stop")


def make_key(tmp, name, comment="move-display-tab5"):
    """An ECDSA P-256 key pair from ssh-keygen (the Tab5's key type); returns
    the private key path. The .pub is next to it."""
    path = os.path.join(tmp, name)
    subprocess.run(["ssh-keygen", "-q", "-t", "ecdsa", "-b", "256", "-N", "", "-C", comment,
                    "-f", path], check=True)
    return path


def keys_json(e):
    with open(os.path.join(e.state, "keys.json")) as f:
        return json.load(f)


def test_keys(tmp):
    e = Env(tmp)
    home = os.path.join(tmp, "home")
    ssh_dir = os.path.join(home, ".ssh")
    auth = os.path.join(ssh_dir, "authorized_keys")
    inbox = os.path.join(e.state, "keys")
    os.makedirs(inbox)
    os.makedirs(home)

    check(e.daemon("keys") == 0, "--keys with nothing: 0")
    check(keys_json(e) == {"pending": [], "added": []}, "keys.json empty")

    key = make_key(tmp, "k1")
    shutil.copy(key + ".pub", os.path.join(inbox, "move-display.key.pub"))
    with open(os.path.join(inbox, "bad.pub"), "w") as f:
        f.write('command="sh" ' + open(key + ".pub").read())  # brings its own options
    with open(os.path.join(inbox, "lie.pub"), "w") as f:
        f.write("ssh-ed25519 " + open(key + ".pub").read().split()[1] + "\n")  # type mismatch
    check(e.daemon("keys") == 0, "--keys: 0")
    pend = {k["file"]: k for k in keys_json(e)["pending"]}
    check(pend.get("move-display.key.pub", {}).get("ok") is True and
          pend["move-display.key.pub"]["name"] == "move-display-tab5", "pending key listed with its name")
    check(pend.get("bad.pub", {}).get("ok") is False, "key file with options: not ok")
    check(pend.get("lie.pub", {}).get("ok") is False, "key blob of another type: not ok")
    check(e.daemon("key-add", "bad.pub") == 3, "--key-add of a bad file: 3")
    check(e.daemon("key-add", "../x.pub") == 4, "--key-add with a path: 4")
    check(e.daemon("key-add", "none.pub") == 4, "--key-add of a missing file: 4")

    os.makedirs(ssh_dir, mode=0o755)
    with open(auth, "w") as f:
        f.write("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOther other@pc\n")
    os.chmod(auth, 0o644)
    check(e.daemon("key-add", "move-display.key.pub") == 0, "--key-add: 0")
    lines = open(auth).read().splitlines()
    check(lines[0] == "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOther other@pc", "other keys kept")
    check(len(lines) == 2 and lines[1].startswith('restrict,command="') and
          " --start --auto" in lines[1] and lines[1].endswith(" move-display-tab5"),
          "added with restrict and the forced command")
    check(stat.S_IMODE(os.stat(auth).st_mode) == 0o600 and
          stat.S_IMODE(os.stat(ssh_dir).st_mode) == 0o700, "file 0600, dir 0700")
    check(not os.path.exists(os.path.join(inbox, "move-display.key.pub")), "key file taken from keys/")
    added = keys_json(e)["added"]
    check(len(added) == 1 and added[0]["name"] == "move-display-tab5", "keys.json lists the added key")

    shutil.copy(key + ".pub", os.path.join(inbox, "again.pub"))
    check(e.daemon("key-add", "again.pub") == 0 and len(open(auth).read().splitlines()) == 2,
          "adding the same key twice: one line")

    check(e.daemon("key-remove", "AAAAnope") == 4, "--key-remove unknown: 4")
    check(e.daemon("key-remove", added[0]["key"]) == 0, "--key-remove: 0")
    check(open(auth).read().splitlines() == lines[:1], "only our line removed")
    check(keys_json(e)["added"] == [], "keys.json: none added")


def free_tcp_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def start_sshd(tmp, auth):
    """A throwaway sshd as the current user, or None if there is none."""
    sshd = shutil.which("sshd") or ("/usr/sbin/sshd" if os.path.exists("/usr/sbin/sshd") else None)
    if not sshd:
        return None, None
    hk = os.path.join(tmp, "host_ecdsa")
    subprocess.run(["ssh-keygen", "-q", "-t", "ecdsa", "-N", "", "-f", hk], check=True)
    port = free_tcp_port()
    cfg = os.path.join(tmp, "sshd_config")
    with open(cfg, "w") as f:
        f.write(f"""Port {port}
ListenAddress 127.0.0.1
HostKey {hk}
AuthorizedKeysFile {auth}
PasswordAuthentication no
KbdInteractiveAuthentication no
UsePAM no
StrictModes no
PidFile {tmp}/sshd.pid
""")
    proc = subprocess.Popen([sshd, "-D", "-e", "-f", cfg], stderr=subprocess.DEVNULL)
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", port), 0.1).close()
            return proc, port
        except OSError:
            time.sleep(0.1)
    proc.kill()
    return None, None


def test_ssh_forced_command(tmp):
    e = Env(tmp)
    os.makedirs(os.path.join(e.state, "keys"))
    os.makedirs(os.path.join(tmp, "home"))
    key = make_key(tmp, "k")
    shutil.copy(key + ".pub", os.path.join(e.state, "keys", "tab5.pub"))
    check(e.daemon("key-add", "tab5.pub") == 0, "key added for the ssh test")
    proc, port = start_sshd(tmp, os.path.join(tmp, "home", ".ssh", "authorized_keys"))
    if not proc:
        print("skip ssh login test: no usable sshd")
        return
    try:
        def ssh(cmd):
            r = subprocess.run(["ssh", "-F", "/dev/null", "-p", str(port), "-i", key,
                                "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=no",
                                "-o", "UserKnownHostsFile=/dev/null", "-o", "LogLevel=ERROR",
                                "127.0.0.1", cmd], timeout=10, capture_output=True, text=True)
            return r.returncode, r.stdout.strip()

        check(ssh("id") == (0, "started"), "ssh login runs the forced command, not 'id'")
        check(e.daemon("status") == 0, "daemon runs after the ssh session ended")
        check(ssh("") == (0, "running"), "second login: 'running'")
        e.daemon("stop")
        open(os.path.join(e.state, "stopped"), "w").close()
        check(ssh("") == (0, "stopped") and e.daemon("status") == 1, "'stopped' honoured over ssh")
        r = subprocess.run(["ssh", "-F", "/dev/null", "-p", str(port), "-i", key, "-N",
                            "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=no",
                            "-o", "UserKnownHostsFile=/dev/null", "-o", "LogLevel=ERROR",
                            "-o", "ExitOnForwardFailure=yes", "-R", f"{free_tcp_port()}:127.0.0.1:22",
                            "127.0.0.1"], timeout=10, capture_output=True, text=True)
        check(r.returncode != 0, "port forwarding refused (restrict)")
    finally:
        proc.kill()
        e.daemon("stop")


if __name__ == "__main__":
    for t in (test_main, test_late_source, test_short_source, test_port_in_use,
              test_control_missing, test_auto_start, test_keys, test_ssh_forced_command):
        print(f"--- {t.__name__}")
        with tempfile.TemporaryDirectory() as d:
            t(d)
    print("all passed" if not failures else f"{failures} failed")
    sys.exit(1 if failures else 0)
