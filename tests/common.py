"""What the tests share: which program they test, its names on the bus, and a plain VNC viewer."""
import os
import re
import socket
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROGRAM = os.environ.get("X2VNC", ROOT + "/build/kwin-x2vnc")
UNITS = next(
    p for p in (os.path.join(os.path.dirname(PROGRAM), "units"), ROOT + "/build/units") if os.path.exists(p) or "/build/" in p)
os.environ.setdefault("ASAN_OPTIONS", "detect_leaks=0")     # it ends by exit() with everything still open
os.environ.setdefault("UBSAN_OPTIONS", "print_stacktrace=1")
BUS_NAME = "net.zirize.x2vnc"
OBJ_PATH = "/x2vnc"
with open(ROOT + "/src/daemon.c") as _f:
    REENTER_S = int(re.search(r"#define REENTER_US (\d+)", _f.read())[1]) / 1e6


def viewer(port):
    """Another viewer: connects without password, shares the desktop and asks for nothing. Returns its socket."""
    s = socket.create_connection(("127.0.0.1", port), 2)

    def get(n):
        data = b""
        while len(data) < n:
            data += s.recv(n - len(data)) or exit("the server closed the viewer's connection")
        return data
    get(12)
    s.sendall(b"RFB 003.008\n")
    get(get(1)[0])
    s.sendall(b"\1")
    assert get(4) == b"\0\0\0\0"
    s.sendall(b"\1")
    get(20)
    get(struct.unpack(">I", get(4))[0])
    return s
