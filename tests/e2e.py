"""Drives the program with fake uinput devices and checks the X server's own state."""
import os
import socket
import subprocess
import sys
import threading
import time

import evdev
from evdev import ecodes as e
from gi.repository import Gio, GLib

from common import BUS_NAME, OBJ_PATH, PROGRAM, REENTER_S, viewer as connect_viewer
from xstate import keys, pointer, wheel_buttons

PORT = int(sys.argv[1])
W, H = 1280, 720
KEYS = [*range(1, 84), *(getattr(e, "KEY_" + k) for k in '''F11 F12 KPENTER RIGHTCTRL KPSLASH SYSRQ
    RIGHTALT HOME UP PAGEUP LEFT RIGHT END DOWN PAGEDOWN INSERT DELETE PAUSE LEFTMETA RIGHTMETA COMPOSE
    HANGEUL HANJA'''.split())]
TAG = f"x2vnctest{PORT}"
fails = 0


def check(name, ok, info=""):
    global fails
    fails += not ok
    print("ok  " if ok else "FAIL", name, info, flush=True)


# -- byte-counting proxy between x2vnc and the server --
from_server = [0]
conns = []


def pump(a, b, count):
    try:
        while data := a.recv(65536):
            if count:
                from_server[0] += len(data)
            b.sendall(data)
    except OSError:
        pass
    for s in (a, b):
        try:
            s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass


def proxy():
    while True:
        c, _ = lst.accept()
        s = socket.create_connection(("127.0.0.1", PORT))
        for k in (c, s):
            k.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        conns.append(c)
        threading.Thread(target=pump, args=(c, s, False), daemon=True).start()
        threading.Thread(target=pump, args=(s, c, True), daemon=True).start()


lst = socket.create_server(("127.0.0.1", 0))
threading.Thread(target=proxy, daemon=True).start()

# -- stand-in for klipper on the private bus --
clip = {"text": "로컬 text\n둘째 줄"}


def klipper(_c, _s, _p, _i, method, params, inv):
    if method == "getClipboardContents":
        inv.return_value(GLib.Variant("(s)", (clip["text"],)))
    else:
        clip["text"] = params.unpack()[0]
        inv.return_value(None)


bus = Gio.bus_get_sync(Gio.BusType.SESSION)
bus.register_object("/klipper", Gio.DBusNodeInfo.new_for_xml(
    '<node><interface name="org.kde.klipper.klipper"><method name="getClipboardContents">'
    '<arg type="s" direction="out"/></method><method name="setClipboardContents">'
    '<arg type="s" direction="in"/></method></interface></node>').interfaces[0], klipper, None, None)
Gio.bus_own_name_on_connection(bus, "org.kde.klipper", 0, None, None)
awake = []
bus.register_object("/ScreenSaver", Gio.DBusNodeInfo.new_for_xml(
    '<node><interface name="org.freedesktop.ScreenSaver"><method name="SimulateUserActivity"/></interface></node>')
    .interfaces[0], lambda *a: (awake.append(1), a[6].return_value(None)), None, None)
Gio.bus_own_name_on_connection(bus, "org.freedesktop.ScreenSaver", 0, None, None)
threading.Thread(target=GLib.MainLoop().run, daemon=True).start()


def active():
    return bus.call_sync(BUS_NAME, OBJ_PATH, "org.freedesktop.DBus.Properties", "Get",
                         GLib.Variant("(ss)", (BUS_NAME, "Active")), None, 0, 2000, None).unpack()[0]


def call(method):
    bus.call_sync(BUS_NAME, OBJ_PATH, BUS_NAME, method, None, None, 0, 4000, None)


def wait(cond, limit=3.0):
    end = time.monotonic() + limit
    while time.monotonic() < end:
        if cond():
            return True
        time.sleep(0.02)
    return False


def enter():
    time.sleep(REENTER_S + 0.1)
    call("Enter")
    return wait(active, 1)


def must_enter(name):
    """Ungrabbed, the fake mouse would move the real pointer: stop instead."""
    check(name, enter())
    if fails:
        raise SystemExit("stopping: the fake devices are not grabbed")


mouse = evdev.UInput({e.EV_REL: [e.REL_X, e.REL_Y, e.REL_WHEEL],
                      e.EV_KEY: [e.BTN_LEFT, e.BTN_RIGHT, e.BTN_MIDDLE]}, name=TAG + " mouse")
kbd = evdev.UInput({e.EV_KEY: KEYS}, name=TAG + " kbd")
time.sleep(0.5)


def move(dx, dy):
    if dx:
        mouse.write(e.EV_REL, e.REL_X, dx)
    if dy:
        mouse.write(e.EV_REL, e.REL_Y, dy)
    mouse.syn()


def key(dev, code, val):
    dev.write(e.EV_KEY, code, val)
    dev.syn()


viewer = connect_viewer(PORT)      # another viewer that must stay connected
proc = subprocess.Popen([PROGRAM, f"127.0.0.1:{lst.getsockname()[1]}",
                         "-no-kwin", "-device-name", TAG, "-backend", "evdev", "-southwest", "-speed", "1",
                         "-layout", "us", "-escape", "Scroll_Lock"])
try:
    def up():
        try:
            return active() is False
        except GLib.Error:
            return False
    check("daemon starts idle", wait(up) and not conns)

    must_enter("enters")
    check("arrives top-right", wait(lambda: pointer()[:2] == (W - 1, 0)), pointer())
    move(-300, 200)
    if fails:
        raise SystemExit("nothing is forwarded, stopping here")
    check("moves", wait(lambda: pointer()[:2] == (W - 301, 200)), pointer())
    check("KWin is told that the user is active, not at every event", wait(lambda: awake) and len(awake) == 1, awake)
    key(mouse, e.BTN_LEFT, 1)
    check("button down", wait(lambda: pointer()[2] == 1), pointer())
    move(500, -400)
    time.sleep(0.2)
    move(100, 0)
    time.sleep(0.2)
    check("a drag into the corner does not return", active())
    key(mouse, e.BTN_LEFT, 0)
    check("button up", wait(lambda: pointer()[2] == 0), pointer())

    def scroll():
        for step in (1, -1, -1):
            mouse.write(e.EV_REL, e.REL_WHEEL, step)
            mouse.syn()

    got = wheel_buttons(scroll)
    check("wheel up, down, down", got == [4, 5, 5], got)

    bad = []
    for code in KEYS:
        if code == e.KEY_SCROLLLOCK:
            continue
        if len(bad) == 8:
            break
        key(kbd, code, 1)
        if not wait(lambda: keys() == {code + 8}, 0.5):
            bad.append((e.KEY[code], sorted(k - 8 for k in keys())))
        key(kbd, code, 0)
        wait(lambda: not keys(), 0.5)
    check(f"all {len(KEYS) - 1} keys arrive as themselves", not bad, bad)

    bad = []
    for mod in (e.KEY_LEFTSHIFT, e.KEY_RIGHTCTRL, e.KEY_LEFTALT):
        for code in (e.KEY_A, e.KEY_1, e.KEY_SLASH, e.KEY_TAB, e.KEY_F4, e.KEY_LEFT):
            key(kbd, mod, 1)
            key(kbd, code, 1)
            if not wait(lambda: keys() == {mod + 8, code + 8}, 0.5):
                bad.append((e.KEY[mod], e.KEY[code], sorted(k - 8 for k in keys())))
            key(kbd, mod, 0)                # release the modifier first
            key(kbd, code, 0)
            if not wait(lambda: not keys(), 0.5):
                bad.append(("stuck", e.KEY[mod], e.KEY[code]))
    check("modifier combinations", not bad, bad)

    r = subprocess.run(["xclip", "-o", "-selection", "clipboard"], capture_output=True, timeout=5)
    check("clipboard local -> remote", r.stdout.decode() == "로컬 text\n둘째 줄", r)
    subprocess.run(["xclip", "-i", "-selection", "clipboard"], input="원격 복사".encode(), timeout=5)
    time.sleep(0.5)

    key(kbd, e.KEY_LEFTSHIFT, 1)
    wait(lambda: keys())
    call("Leave")
    check("leaves over D-Bus and releases held keys", not active() and wait(lambda: not keys()), keys())
    check("clipboard remote -> local", wait(lambda: clip["text"] == "원격 복사"), clip)
    check("refuses to enter while a key is held", not enter())
    key(kbd, e.KEY_LEFTSHIFT, 0)

    must_enter("enters again")
    move(-5, 3)
    time.sleep(0.05)
    for _ in range(14):                     # 5 back to the edge, then 65 of push
        move(5, 0)
        time.sleep(0.005)
    check("pushing right in the corner returns", wait(lambda: not active()))

    must_enter("enters for the escape key")
    key(kbd, e.KEY_SCROLLLOCK, 1)
    check("escape key returns", wait(lambda: not active()))
    key(kbd, e.KEY_SCROLLLOCK, 0)

    check("server sent no pixels", from_server[0] < 5000, f"{from_server[0]} bytes in all")
    viewer.settimeout(0.3)
    try:
        while viewer.recv(65536):
            pass
        alive = False
    except TimeoutError:
        alive = True
    check("the other viewer is still connected", alive)

    # the hotkey: reported while still held, crosses once it is let go, and leads back too
    time.sleep(REENTER_S + 0.1)
    key(kbd, e.KEY_LEFTCTRL, 1)
    key(kbd, e.KEY_F12, 1)
    bus.call_sync(BUS_NAME, OBJ_PATH, BUS_NAME, "EnterAt",
                  GLib.Variant("(s)", ("hotkey 500 500 0 0 1000 1000",)), None, 0, 4000, None)
    time.sleep(0.2)
    check("the hotkey waits while it is held", not active())
    key(kbd, e.KEY_F12, 0)
    key(kbd, e.KEY_LEFTCTRL, 0)
    check("then crosses", wait(active, 1))
    if not active():
        raise SystemExit("stopping: the fake devices are not grabbed")
    key(kbd, e.KEY_F12, 1)
    key(kbd, e.KEY_F12, 0)
    check("F12 alone does not return", active())
    key(kbd, e.KEY_LEFTCTRL, 1)
    key(kbd, e.KEY_F12, 1)
    check("Ctrl-F12 returns", wait(lambda: not active()) and wait(lambda: not keys()), keys())
    key(kbd, e.KEY_F12, 0)
    key(kbd, e.KEY_LEFTCTRL, 0)

    must_enter("enters before the connection breaks")
    conns[-1].shutdown(socket.SHUT_RDWR)
    check("a lost connection gives the input back", wait(lambda: not active()))
    bad = []
    for i in range(20):
        must_enter(f"crossing {i + 1} of 20")
        move(-9 * i, 5)
        key(kbd, e.KEY_A, 1)
        call("Leave")
        key(kbd, e.KEY_A, 0)
        if active() or not wait(lambda: not keys(), 0.5):
            bad.append((i, keys()))
    check("20 crossings leave no key pressed", not bad, bad)

    must_enter("enters before it is killed")
    proc.kill()
    proc.wait()
    free = [d for d in map(evdev.InputDevice, evdev.list_devices()) if d.name.startswith(TAG)]
    for d in free:
        d.grab()                            # raises if x2vnc still held it
        d.close()
    check("devices are free", len(free) == 2)
finally:
    if proc.poll() is None:
        proc.terminate()
        check("clean exit", proc.wait(5) == 0, proc.returncode)
print("failures:", fails)
sys.exit(bool(fails))
