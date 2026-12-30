"""Option parsing, the RFB handshake in versions 3.3, 3.7 and 3.8, and hostile servers."""
import contextlib
import os
import pty
import random
import re
import socket
import struct
import subprocess
import tempfile
import threading
import time
import zlib

from common import PROGRAM, ROOT, UNITS


def units(*args, status=0, data=None):
    r = subprocess.run([UNITS, *map(str, args)], capture_output=True, input=data, timeout=60)
    assert r.returncode == status, (args, r)
    return (r.stdout + r.stderr).decode()


# -- options --
def options(text, status=0):
    return units("options", *text.split(), status=status)


a = options("-layout us host:0")
assert a.startswith("host 5900 east 1,0 portal Ctrl+F12 500003b timeout=590 accel=1 speed=0 delay=0 lines=1 "
                    "wheel=00 nav=0 mac=0 trim=0 clip=1 layout=us passwd="), a
# the examples of x2vnc's manual, and its other options in one go
assert "passwd=/tmp/x\n" in options("-passwdfile /tmp/x -resurface host:0")
a = options("-passwd /tmp/x -shared -west -edgewidth 2 -wheelhack -reversewheel -scrolllines 3 -navhack -mac -trimsel "
            "-debug -noreconnect -nowheel -display :0 -restingx -1 -restingy 0 -accel 1.5 -timeout 0 -hotkey s-a-c-F1 h:12")
assert a.startswith("h 5912 west -1,0 portal Ctrl+Alt+Shift+F1 f000030 timeout=0 accel=1.5 ") \
    and "lines=3 wheel=11 nav=1 mac=1 trim=1 " in a, a
assert options("-noblank -lockdelay 60 -desktop -1 host").count("no effect") == 3
for text, want in (("-southwest h:5901", "h 5901 southwest -1,1"), ("h::80", "h 80 "), ("[fe80::1]:2", "fe80::1 5902 "),
                   (":3", "localhost 5903 "), ("--north --hotkey none h", "h 5900 north 0,-1 portal none 0"),
                   ("-hotkey m-x h", "h 5900 east 1,0 portal Meta+x 10000058"), ("h -delay 300", "h 5900 ")):
    assert options(text).startswith(want), (text, options(text))
for bad in ("-delay -5 h", "", "-listen h", "-via g h", "-edgewidth 0 h", "-nosuch h", "h:x", "h:", "h::0", "h:70000", "[::1 h",
            "h i", "-delay", "-delay 5x h", "-accel nan h", "-hotkey x-F1 h", "-hotkey ctrl- h", "-backend x h", "[a]b:1"):
    assert "error:" in options(bad, status=2), bad
with open(ROOT + "/man/kwin-x2vnc.1") as f:
    man = f.read().replace("\\-", "-")
listed = set(re.findall(r"^  -([\w-]+)", options("-h"), re.M))
documented = set(re.findall(r"^\.(?:B|BI|BR) -([\w-]+)", man, re.M))
assert listed == documented, listed ^ documented
version = options("-version").split()[1]
assert version in man
assert units("keys", "de(nodeadkeys)", "F12", "Scroll_Lock", "z", "f12", "NoSuchKey") == "88 70 21 88 0 \n"      # QWERTZ
units("keys", "nosuchlayout", "a", status=1)


# -- the wrong kind of session, and bad words --
def refusal(env, *args):
    r = subprocess.run(["dbus-run-session", "--", PROGRAM, *args], text=True, capture_output=True, stdin=subprocess.DEVNULL,
                       env=dict(os.environ, **env))
    assert r.returncode == 1, r
    return r.stderr


assert "x2vnc -south h:3" in refusal({"XDG_SESSION_TYPE": "x11"}, "-south", "h:3")
assert "KWin is not running" in refusal({"XDG_SESSION_TYPE": "wayland"}, "h")
assert "no key 'nosuch'" in refusal({}, "-no-kwin", "-escape", "nosuch", "h")
assert "bad keyboard layout" in refusal({}, "-no-kwin", "-layout", "nosuch", "h")


# -- handshake: a proxy presents an older version, and the server then follows the client --
def serve(handle, times=1):
    lst = socket.create_server(("127.0.0.1", 0))

    def run():
        for i in range(times):
            c, _ = lst.accept()
            c.settimeout(2)
            with contextlib.suppress(OSError), c:
                handle(c, i)
    threading.Thread(target=run, daemon=True).start()
    return lst.getsockname()[1]


def older(port, minor):
    def handle(c, _):
        s = socket.create_connection(("127.0.0.1", port))
        s.recv(12)
        c.sendall(b"RFB 003.%03d\n" % minor)

        def pump(x, y):
            with contextlib.suppress(OSError):
                while d := x.recv(4096):
                    y.sendall(d)
                y.shutdown(socket.SHUT_WR)
        threading.Thread(target=pump, args=(c, s), daemon=True).start()
        pump(s, c)
    return handle


with tempfile.TemporaryDirectory() as d:
    units("writepw", d + "/pw", "secret12")
    servers = [subprocess.Popen(["Xtigervnc", f":{n}", "-rfbport", f"59{n}", "-localhost=1", "-geometry", "800x600", *opt],
                                stderr=subprocess.DEVNULL)
               for n, opt in ((75, ["-SecurityTypes", "None"]), (76, ["-SecurityTypes", "VncAuth", "-PasswordFile", d + "/pw"]))]
    try:
        for port in (5975, 5976):
            for _ in range(50):
                with contextlib.suppress(OSError):
                    socket.create_connection(("127.0.0.1", port)).close()
                    break
                time.sleep(0.1)
        for minor in (3, 7, 8, 889):
            for port in (5975, 5976):
                assert units("connect", serve(older(port, minor)), "secret12", 1) == "800x600\n", (minor, port)
        assert "wrong password (" in units("connect", 5976, "wrong", 1)
        assert "wants a password" in units("connect", 5976, "", 1)

        # asked for on a terminal: a new password file is written, then used
        path = d + "/new"
        pid, tty = pty.fork()
        if not pid:
            os.execvp("dbus-run-session", ["dbus-run-session", "--", PROGRAM, "-no-kwin", "-backend", "evdev", "-device-name",
                                           "no such device", "-passwdfile", path, "127.0.0.1:76"])
        seen = b""
        while b"Password: " not in seen:
            seen += os.read(tty, 999)
        time.sleep(0.2)
        os.write(tty, b"secret12\n")
        end = time.monotonic() + 3
        while not os.path.exists(path) and time.monotonic() < end:
            time.sleep(0.05)
        os.write(tty, b"\3")
        assert units("readpw", path) == "secret12\n" and b"secret12" not in seen + os.read(tty, 999)
    finally:
        for p in servers:
            p.terminate()

# -- messages after the handshake, whole and byte by byte --
def cut(text):
    return struct.pack(">BxxxI", 3, len(text)) + text


def rich(flags, payload=b""):
    return struct.pack(">BxxxiI", 3, -4 - len(payload), flags) + payload


def packed(text, size=None):
    return zlib.compress(struct.pack(">I", len(text) if size is None else size) + text)


SIZE = struct.pack(">BxHHHHHi", 0, 1, 0, 0, 1024, 768, -223)
for data, want in (
        (b"\2" + SIZE + b"\2", "1024x768 ok||0"),
        (SIZE[:-1], "800x600 ok||15"),
        (struct.pack(">BxHHHHHi", 0, 1, 0, 0, 0, 0, -223), "800x600 ok||0"),
        (SIZE + struct.pack(">BxHHHHHi", 0, 1, 0, 0, 8, 8, 0), "1024x768 unexpected update, encoding 0||"),
        (cut(b"a \xe9") + b"\2", "800x600 ok|a \u00e9|0"),
        (rich(1 << 28 | 1, packed("한\r\n글\0".encode())), "800x600 ok|한\n글|0"),
        (rich(1 << 28 | 1, packed(b"abc", 999999)), "800x600 ok|abc|0"),           # a wrong size inside
        (rich(1 << 28 | 1, packed(b"\xff\xfe")), "800x600 ok|\ufffd\ufffd|0"),
        (rich(1 << 28 | 1, packed(b"x" * (64 << 20)))[:60000], "800x600 "),         # a bomb: cut off, not unpacked for ever
        (rich(1 << 28 | 1, b"nonsense"), "800x600 bad clipboard message||"),
        (struct.pack(">Bxxxi", 3, -2) + b"ab", "800x600 bad clipboard message||"),
        (struct.pack(">BxxxI", 3, 0x80000000), "800x600 clipboard message too large||"),
        (struct.pack(">BxxxI", 3, 0x7fffffff), "800x600 clipboard message too large||"),
        (b"\1", "800x600 unexpected server message 1||")):
    for step in (1, 65536):
        assert units("parse", step, data=data).startswith(want), (data[:40], want, units("parse", step, data=data))

# -- servers that say anything at all during the handshake --
rnd = random.Random(3)
SCRIPT = [b"RFB 003.008\n", b"\2\1\2", bytes(4), struct.pack(">HH16sI", 800, 600, b"", 4) + b"name"]


def hostile(c, _):
    script = list(SCRIPT)
    i = rnd.randrange(len(script))
    part = bytearray(script[i])
    how = rnd.randrange(4)
    if how == 0:
        part[rnd.randrange(len(part))] = rnd.randrange(256)
    elif how == 1:
        part = part[:rnd.randrange(len(part))]
    elif how == 2:
        part = bytearray(rnd.randbytes(rnd.randrange(1, 300)))
    else:
        part[-4:] = b"\xff\xff\xff\xff"
    script[i] = bytes(part)
    for part in script:
        c.sendall(part)
    if len(part):
        c.shutdown(socket.SHUT_WR)
    with contextlib.suppress(OSError):
        while c.recv(4096):
            pass


answers = units("connect", serve(hostile, 400), "pw", 400).splitlines()
assert len(answers) == 400
print("hostile handshakes:", len(set(answers)), "different answers;", units("fuzz", 6, rnd.randrange(1 << 30)).strip())
print("ok")
