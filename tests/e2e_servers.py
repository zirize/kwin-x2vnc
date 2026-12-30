"""Run by servers.sh: pointer, keys, clipboard and a change of size with another kind of VNC server."""
import os
import re
import subprocess
import sys
import threading
import time

import evdev
from evdev import ecodes as e
from gi.repository import Gio, GLib

from common import BUS_NAME, OBJ_PATH, PROGRAM, REENTER_S

PORT, KIND = int(sys.argv[1]), sys.argv[2]
D = os.environ["SERVERS_DIR"]
TAG = f"x2vnctest{PORT}"
TEXT = "Hello, World! 123 @#$%^&*() [x] {y} a_b-c=d+e ~/;:'\"<>?|\\`"
fails = 0


def check(name, ok, info=""):
    global fails
    fails += not ok
    print("ok  " if ok else "FAIL", f"{KIND}: {name}", info, flush=True)


def run(*cmd, **kw):
    try:
        return subprocess.run(cmd, capture_output=True, timeout=5, **kw).stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        return "(timeout)"


def read(name):
    with open(f"{D}/{name}", errors="replace") as f:
        return f.read()


class XServer:
    """These two keep the text in the old cut buffer only, not in the selections of today's programs."""
    has_clipboard = True

    def paste(self):
        text = run("xprop", "-root", "-notype", "CUT_BUFFER0").partition(" = ")[2].strip()
        return re.sub(r"\\(.)", r"\1", text[1:-1])

    def copy(self, text):
        run("xprop", "-root", "-f", "CUT_BUFFER0", "8s", "-set", "CUT_BUFFER0", text)

    def pointer(self):
        from xstate import pointer
        return pointer()

    def pressed(self):
        from xstate import keys
        return keys()

    def typed(self):
        return read("typed").rstrip("\n")

    def resize(self):
        run("xrandr", "-s", "1024x768")


class Sway:
    has_clipboard = True

    def paste(self):
        return run("wl-paste", "-n")

    def copy(self, text):
        subprocess.run(["wl-copy", text], timeout=5, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def pointer(self):
        text = read("events")
        at = re.findall(r"(?:motion|enter):.*?x, y: ([\d.]+), ([\d.]+)", text)
        buttons = re.findall(r"button: \d+ \(\w+\), state: (\d)", text)
        return (*(int(float(v)) for v in (at or [(-1, -1)])[-1]), int(bool(buttons) and buttons[-1] == "1"))

    def events(self):
        found = re.findall(r"wl_keyboard\] key: serial: (\d+);.*?key: (\d+); state: (\d).*?\n\s+sym: (\S+).*?utf8: '(.*?)'\n",
                           read("events"))
        return [event[1:] for event in dict.fromkeys(found)]        # wev tells everything once per seat object

    def pressed(self):
        down = set()
        for code, state, *_ in self.events():
            (down.add if state == "1" else down.discard)(code)
        return down

    def typed(self):
        return "".join(t for _, state, sym, t in self.events() if state == "1" and sym != "Return")

    def resize(self):
        run("swaymsg", "output HEADLESS-1 resolution 1024x768")


class Qemu:
    """Only what reaches the virtual hardware; the text is that of a US keyboard."""
    has_clipboard = False
    chars = dict(zip("minus equal bracket_left bracket_right semicolon apostrophe grave_accent backslash comma dot slash spc".split(),
                     zip("-=[];'`\\,./ ", "_+{}:\"~|<>? ")))

    def pointer(self):
        # No guest has switched the tablet on, so QEMU turns the positions into relative motion.
        text = read("events")
        x, y = (sum(map(int, re.findall(rf"input_event_rel con \S+, axis {a}, value (-?\d+)", text))) for a in "xy")
        b = re.findall(r"input_event_btn con \S+, button (\w+), down (\d)", text)
        return x, y + (self.size[1] - 1) // 2, int(bool(b) and b[-1][1] == "1")

    def events(self):
        return re.findall(r"input_event_key_qcode con \S+, key qcode (\w+), down (\d)", read("events"))

    def pressed(self):
        down = set()
        for code, state in self.events():
            (down.add if state == "1" else down.discard)(code)
        return down

    def typed(self):
        out, shift = "", 0
        for code, state in self.events():
            if code.startswith("shift"):
                shift = int(state)
            elif state == "1" and code != "ret":
                both = self.chars.get(code) or (code, "!@#$%^&*()"["1234567890".index(code)] if code.isdigit() else code.upper())
                out += both[shift]
        return out

    def resize(self):
        pass


server = {"wayvnc": Sway, "qemu": Qemu}.get(KIND, XServer)()
clip = {"text": TEXT}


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
threading.Thread(target=GLib.MainLoop().run, daemon=True).start()


def active():
    try:
        return bus.call_sync(BUS_NAME, OBJ_PATH, "org.freedesktop.DBus.Properties", "Get",
                             GLib.Variant("(ss)", (BUS_NAME, "Active")), None, 0, 2000, None).unpack()[0]
    except GLib.Error:
        return None


def call(method):
    bus.call_sync(BUS_NAME, OBJ_PATH, BUS_NAME, method, None, None, 0, 4000, None)


def wait(cond, limit=2.0):
    end = time.monotonic() + limit
    while time.monotonic() < end:
        if cond():
            return True
        time.sleep(0.03)
    return False


def must_enter(name):
    """Ungrabbed, the fake mouse would move the real pointer: stop instead."""
    time.sleep(REENTER_S + 0.1)
    call("Enter")
    ok = wait(active, 1)
    check(name, ok)
    if not ok:
        raise SystemExit("stopping: the fake devices are not grabbed")


mouse = evdev.UInput({e.EV_REL: [e.REL_X, e.REL_Y, e.REL_WHEEL],
                      e.EV_KEY: [e.BTN_LEFT, e.BTN_RIGHT, e.BTN_MIDDLE]}, name=TAG + " mouse")
kbd = evdev.UInput({e.EV_KEY: range(1, 128)}, name=TAG + " kbd")
time.sleep(0.5)


def send(dev, *events):
    if not active():
        raise SystemExit("stopping: the connection was lost")
    for ev in events:
        dev.write(*ev)
    dev.syn()
    time.sleep(0.01)


def key(code, down):
    send(kbd, (e.EV_KEY, code, down))


CODES = {"-": "MINUS", "=": "EQUAL", "[": "LEFTBRACE", "]": "RIGHTBRACE", ";": "SEMICOLON", "'": "APOSTROPHE",
         "`": "GRAVE", "\\": "BACKSLASH", ",": "COMMA", ".": "DOT", "/": "SLASH", " ": "SPACE", "\n": "ENTER"}
SHIFTED = dict(zip('_+{}:"~|<>?!@#$%^&*()', "-=[];'`\\,./1234567890"))


def write(text):
    for c in text:
        base = SHIFTED.get(c, c.lower())
        shift = base != c
        code = getattr(e, "KEY_" + CODES.get(base, base.upper()))
        if shift:
            key(e.KEY_LEFTSHIFT, 1)
        key(code, 1)
        key(code, 0)
        if shift:
            key(e.KEY_LEFTSHIFT, 0)


proc = subprocess.Popen([PROGRAM, f"127.0.0.1:{PORT}", "-no-kwin", "-device-name", TAG,
                         "-backend", "evdev", "-east", "-speed", "1", "-layout", "us"], stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT, text=True)
said = []


def listen():
    for line in proc.stdout:
        said.append(line.strip())
        print("     |", line.rstrip(), flush=True)


threading.Thread(target=listen, daemon=True).start()


def size():
    return tuple(map(int, re.findall(r"entered (\d+)x(\d+)", "\n".join(said))[-1]))


def near(want):
    def there():
        got = server.pointer()
        return abs(got[0] - want[0]) <= 2 and abs(got[1] - want[1]) <= 2 and got[2] == want[2]
    return there


try:
    check("starts", wait(lambda: active() is False))
    must_enter("crosses")
    time.sleep(0.2)
    w, h = server.size = size()
    mid = h // 2 - 1 if h % 2 == 0 else h // 2
    send(mouse, (e.EV_REL, e.REL_X, 200), (e.EV_REL, e.REL_Y, 60))
    check("pointer", wait(near((200, mid + 60, 0))), (server.pointer(), (200, mid + 60)))
    send(mouse, (e.EV_KEY, e.BTN_LEFT, 1))
    send(mouse, (e.EV_REL, e.REL_X, 30))
    check("drag", wait(near((230, mid + 60, 1))), server.pointer())
    send(mouse, (e.EV_KEY, e.BTN_LEFT, 0))
    check("button up", wait(near((230, mid + 60, 0))), server.pointer())
    write(TEXT + "\n")
    check("text", wait(lambda: server.typed() == TEXT), repr(server.typed()))
    time.sleep(0.4)
    if server.has_clipboard:
        there = server.paste()
        check("clipboard local -> remote", there == TEXT, repr(there))
        server.copy("copied there")
        time.sleep(1.5)
    key(e.KEY_LEFTCTRL, 1)
    key(e.KEY_B, 1)
    check("keys held", wait(lambda: len(server.pressed()) == 2), server.pressed())
    call("Leave")
    check("are let go at the return", wait(lambda: not server.pressed()) and active() is False, server.pressed())
    kbd.write(e.EV_KEY, e.KEY_B, 0)
    kbd.write(e.EV_KEY, e.KEY_LEFTCTRL, 0)
    kbd.syn()
    if server.has_clipboard:
        check("clipboard remote -> local", wait(lambda: clip["text"] == "copied there", 1), repr(clip["text"]))
    must_enter("crosses again")
    server.resize()
    time.sleep(1)
    print("     | after a change of size:", "still over" if active() else "back here")
    if active():
        call("Leave")
    must_enter("crosses after that")
    print("     | size now", size())
    send(mouse, (e.EV_REL, e.REL_X, 9))
    send(mouse, (e.EV_REL, e.REL_X, -20))
    check("returns over the edge", wait(lambda: active() is False))
finally:
    proc.terminate()
    check("clean exit", proc.wait(5) == 0, proc.returncode)
print("failures:", fails)
sys.exit(bool(fails))
