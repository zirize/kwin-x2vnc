"""What x2vnc's smaller options put on the wire: fake input devices on one side, a fake VNC server on the other.
Run it with dbus-run-session."""
import contextlib
import socket
import struct
import subprocess
import threading
import time

import evdev
from evdev import ecodes as e
from gi.repository import Gio, GLib

from common import BUS_NAME, OBJ_PATH, PROGRAM

TAG = "x2vncoptions"
LEFT, RIGHT, UP, DOWN, ALT, CTRL = 0xFF51, 0xFF53, 0xFF52, 0xFF54, 0xFFE9, 0xFFE3
wire = []


def server():
    """Notes keys as (keysym, down), buttons as a mask whenever it changes, and plain cut text."""
    while True:
        c, _ = lst.accept()
        with contextlib.suppress(OSError, struct.error):
            f = c.makefile("rb")
            c.sendall(b"RFB 003.008\n")
            f.read(12)
            c.sendall(b"\1\1")
            f.read(1)
            c.sendall(bytes(4))
            f.read(1)
            c.sendall(struct.pack(">HH16sI", 800, 600, b"", 0))
            mask = 0
            while kind := f.read(1):
                if kind == b"\2":
                    f.read(4 * struct.unpack(">xH", f.read(3))[0])
                elif kind == b"\4":
                    wire.append(struct.unpack(">?xxI", f.read(7))[::-1])
                elif kind == b"\5":
                    new = struct.unpack(">BHH", f.read(5))[0]
                    if new != mask:
                        wire.append(new)
                    mask = new
                elif kind == b"\6":
                    wire.append(f.read(struct.unpack(">xxxI", f.read(7))[0]))
                else:
                    wire.append(("strange message", kind))


lst = socket.create_server(("127.0.0.1", 0))
threading.Thread(target=server, daemon=True).start()
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
bus.register_object("/klipper", Gio.DBusNodeInfo.new_for_xml(
    '<node><interface name="org.kde.klipper.klipper"><method name="getClipboardContents">'
    '<arg type="s" direction="out"/></method></interface></node>').interfaces[0],
    lambda *a: a[6].return_value(GLib.Variant("(s)", ("  https://a.example/\u00e9\u20ac \n",))), None, None)
Gio.bus_own_name_on_connection(bus, "org.kde.klipper", 0, None, None)
threading.Thread(target=GLib.MainLoop().run, daemon=True).start()
mouse = evdev.UInput({e.EV_REL: [e.REL_X, e.REL_Y, e.REL_WHEEL, e.REL_HWHEEL],
                      e.EV_KEY: [e.BTN_LEFT, e.BTN_RIGHT, e.BTN_MIDDLE, e.BTN_SIDE, e.BTN_EXTRA]}, name=TAG)
time.sleep(0.5)


def click(code):
    for down in (1, 0):
        mouse.write(e.EV_KEY, code, down)
        mouse.syn()


def wheel(axis, value):
    mouse.write(e.EV_REL, axis, value)
    mouse.syn()


def active():
    with contextlib.suppress(GLib.Error):
        return bus.call_sync(BUS_NAME, OBJ_PATH, "org.freedesktop.DBus.Properties", "Get",
                             GLib.Variant("(ss)", (BUS_NAME, "Active")), None, 0, 2000, None).unpack()[0]


def wait(cond, limit=3):
    end = time.monotonic() + limit
    while not cond() and time.monotonic() < end:
        time.sleep(0.02)
    return cond()


def taps(key, n=1):
    return [(key, True), (key, False)] * n


def session(options, act, want):
    wire.clear()
    p = subprocess.Popen([PROGRAM, "-no-kwin", "-backend", "evdev", "-device-name", TAG, "-layout", "us", *options.split(),
                          f"127.0.0.1::{lst.getsockname()[1]}"], stdout=subprocess.DEVNULL)
    try:
        assert wait(lambda: active() is False), "does not start"
        bus.call_sync(BUS_NAME, OBJ_PATH, BUS_NAME, "Enter", None, None, 0, 4000, None)
        if not wait(active):                # ungrabbed, the fake mouse would work the real desktop
            raise SystemExit("stopping: the fake devices are not grabbed")
        act()
        wait(lambda: len(wire) >= len(want), 2)
        time.sleep(0.1)
        assert wire == want, (options, wire, want)
        print("ok  ", options or "(none)")
    finally:
        p.terminate()
        assert p.wait(5) == 0


def side_buttons():
    click(e.BTN_SIDE)
    click(e.BTN_EXTRA)


session("-no-clipboard", lambda: (click(e.BTN_RIGHT), side_buttons(), wheel(e.REL_WHEEL, 2), wheel(e.REL_HWHEEL, -1),
                                  wheel(e.REL_HWHEEL, 1)), [4, 0, 128, 0, 8, 0, 8, 0, 32, 0, 64, 0])
session("-no-clipboard -mac", lambda: click(e.BTN_RIGHT), [(CTRL, True), 1, (CTRL, False), 0])
session("-no-clipboard -navhack", side_buttons,
        [(ALT, True), *taps(LEFT), (ALT, False), (ALT, True), *taps(RIGHT), (ALT, False)])
session("-no-clipboard -wheelhack -scrolllines 3", lambda: (wheel(e.REL_WHEEL, 1), wheel(e.REL_WHEEL, -1)),
        taps(UP, 3) + taps(DOWN, 3))
session("-no-clipboard -wheelhack -reversewheel", lambda: wheel(e.REL_WHEEL, 1), taps(DOWN))
session("-trimsel", lambda: None, ["https://a.example/\u00e9?".encode("latin-1")])
session("", lambda: None, ["  https://a.example/\u00e9? \n".encode("latin-1")])
print("ok")
