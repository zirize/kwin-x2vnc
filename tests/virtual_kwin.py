"""For the tests run by portal.sh: input injected into the virtual KWin, and the daemon under test."""
import ctypes as C
import os
import signal
import subprocess
import sys
import threading
import time

from evdev import ecodes as e
from gi.repository import Gio, GLib

from common import BUS_NAME, OBJ_PATH, PROGRAM

PORT = sys.argv[1]
fails = []


def check(name, ok, info=""):
    if not ok:
        fails.append(name)
    print("ok  " if ok else "FAIL", name, info, flush=True)


def wait(cond, limit=2.0):
    end = time.monotonic() + limit
    while time.monotonic() < end:
        if cond():
            return True
        spin(0.02)
    return False


bus = Gio.bus_get_sync(Gio.BusType.SESSION)

# -- a notification server: KWin's announcement of a capture would wait for one --
activations = []
bus.signal_subscribe("org.kde.KWin", "org.kde.KWin.EIS.InputCapture", "activated", None, None, 0,
                     lambda *a: activations.append(a[5].unpack()))
bus.register_object("/org/freedesktop/Notifications", Gio.DBusNodeInfo.new_for_xml(
    '<node><interface name="org.freedesktop.Notifications"><method name="Notify"><arg type="s" direction="in"/>'
    '<arg type="u" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/>'
    '<arg type="s" direction="in"/><arg type="as" direction="in"/><arg type="a{sv}" direction="in"/>'
    '<arg type="i" direction="in"/><arg type="u" direction="out"/></method><method name="CloseNotification">'
    '<arg type="u" direction="in"/></method><method name="GetCapabilities"><arg type="as" direction="out"/>'
    '</method><method name="GetServerInformation"><arg type="s" direction="out"/><arg type="s" direction="out"/>'
    '<arg type="s" direction="out"/><arg type="s" direction="out"/></method></interface></node>').interfaces[0],
    lambda c, s, p, i, m, a, inv: inv.return_value({
        "Notify": lambda: GLib.Variant("(u)", (1,)),
        "GetCapabilities": lambda: GLib.Variant("(as)", (["body"],)),
        "GetServerInformation": lambda: GLib.Variant("(ssss)", ("t", "t", "1", "1.2"))}.get(m, lambda: None)()),
    None, None)
Gio.bus_own_name_on_connection(bus, "org.freedesktop.Notifications", 0, None, None)

# -- where KWin's own pointer is, told by a small KWin script --
local = [None]
bus.register_object("/t", Gio.DBusNodeInfo.new_for_xml(
    '<node><interface name="x2vnc.test"><method name="Pos"><arg type="d" direction="in"/>'
    '<arg type="d" direction="in"/></method></interface></node>').interfaces[0],
    lambda c, s, p, i, m, a, inv: (local.__setitem__(0, a.unpack()), inv.return_value(None)), None, None)
Gio.bus_own_name_on_connection(bus, "x2vnc.test", 0, None, None)
threading.Thread(target=GLib.MainLoop().run, daemon=True).start()
script = os.path.join(os.environ["PORTAL_TEST_DIR"], "pos.js")
with open(script, "w") as f:
    f.write('workspace.cursorPosChanged.connect(function () { callDBus("x2vnc.test", "/t", "x2vnc.test", "Pos",'
            ' workspace.cursorPos.x + 0.0001, workspace.cursorPos.y + 0.0001); });'
            'registerShortcut("x2vnc test", "x2vnc test", "Meta+J", function () {'
            ' callDBus("x2vnc.test", "/t", "x2vnc.test", "Pos", -7.5, -7.5); });')


def kwin(path, iface, method, sig=None, *args):
    return bus.call_with_unix_fd_list_sync("org.kde.KWin", path, iface, method,
                                           GLib.Variant(sig, args) if sig else None, None, 0, 3000, None, None)


num = kwin("/Scripting", "org.kde.kwin.Scripting", "loadScript", "(ss)", script, "pos")[0].unpack()[0]
kwin(f"/Scripting/Script{num}", "org.kde.kwin.Script", "run")

# -- input injection into the virtual KWin (libei sender) --
L = C.CDLL("libei.so.1")
P = C.c_void_p


def fn(name, res, *args):
    f = getattr(L, "ei_" + name)
    f.restype, f.argtypes = res, args
    return f


now = fn("now", C.c_uint64, P)
frame = fn("device_frame", None, P, C.c_uint64)
fn("device_pointer_motion", None, P, C.c_double, C.c_double)
fn("device_button_button", None, P, C.c_uint32, C.c_bool)
fn("device_keyboard_key", None, P, C.c_uint32, C.c_bool)
fn("device_scroll_discrete", None, P, C.c_int32, C.c_int32)
fn("device_start_emulating", None, P, C.c_uint32)
get_event, unref = fn("get_event", P, P), fn("event_unref", P, P)
get_type, get_seat, get_dev = (fn("event_get_" + n, r, P) for n, r in (("type", C.c_int), ("seat", P), ("device", P)))
has_cap, dev_ref, dispatch = fn("device_has_capability", C.c_bool, P, C.c_int), fn("device_ref", P, P), fn("dispatch", None, P)
reply, fds = kwin("/org/kde/KWin/EIS/RemoteDesktop", "org.kde.KWin.EIS.RemoteDesktop", "connectToEIS", "(i)", 3)
ctx = fn("new_sender", P, P)(None)
assert fn("setup_backend_fd", C.c_int, P, C.c_int)(ctx, fds.get(0)) == 0
devs = {}


def spin(secs):
    end = time.monotonic() + secs
    while True:
        dispatch(ctx)
        while ev := get_event(ctx):
            kind = get_type(ev)
            if kind == 3:
                L.ei_seat_bind_capabilities(P(get_seat(ev)), 1, 4, 16, 32, P(None))
            elif kind == 8:
                d = dev_ref(get_dev(ev))
                L.ei_device_start_emulating(d, 1)
                devs["kbd" if has_cap(d, 4) else "ptr"] = d
            unref(ev)
        if time.monotonic() >= end:
            return
        time.sleep(0.005)


def move(dx, dy, times=1):
    for _ in range(times):
        L.ei_device_pointer_motion(devs["ptr"], dx, dy)
        frame(devs["ptr"], now(ctx))
        spin(0.012)


def press(code, down, dev="kbd"):
    (L.ei_device_keyboard_key if dev == "kbd" else L.ei_device_button_button)(devs[dev], code, down)
    frame(devs[dev], now(ctx))
    spin(0.03)


def tap(code):
    press(code, True)
    press(code, False)


assert wait(lambda: len(devs) == 2), "no injected devices"


def active():
    try:
        return bus.call_sync(BUS_NAME, OBJ_PATH, "org.freedesktop.DBus.Properties", "Get",
                             GLib.Variant("(ss)", (BUS_NAME, "Active")), None, 0, 3000, None).unpack()[0]
    except GLib.Error:
        return None


out = []


def start(*args):
    out.clear()
    p = subprocess.Popen([PROGRAM, *args, f"127.0.0.1:{PORT}"],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    def read():
        for line in p.stdout:
            out.append(line.strip())
            if "Deprecat" not in line and "register_object(" not in line:
                print("     |", line.rstrip(), flush=True)

    threading.Thread(target=read, daemon=True).start()
    return p


def said(text):
    return any(text in line for line in out)


def allow():
    """Answer the portal's dialog from the keyboard."""
    spin(1.5)
    for code in (e.KEY_ENTER, e.KEY_TAB, e.KEY_ENTER, e.KEY_TAB, e.KEY_ENTER):
        if said("session ready"):
            return True
        tap(code)
        wait(lambda: said("session ready"), 0.5)
    return said("session ready")
