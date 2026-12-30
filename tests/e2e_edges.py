"""Run by portal.sh: used like x2vnc, with its defaults, a password file and each of the four edges."""
import os
import sys
import time

from evdev import ecodes as e

from virtual_kwin import (active, allow, check, fails, local, move, press, said, spin, start, wait)
from xstate import keys, pointer

W, H = 1280, 720
PW = os.environ["PORTAL_TEST_DIR"] + "/passwd"


def corner_of_desktop():
    move(3000, 3000)
    wait(lambda: False, 0.1)
    return round(local[0][0]) + 1, round(local[0][1]) + 1


def near(a, b, slack=12):
    return abs(a - b) <= slack


def goto(x, y):
    """Move the local pointer to a place, from a known one."""
    move(-5000, -5000)
    spin(0.05)
    move(x, y)


SETS = {"east": (1, 0), "west": (-1, 0), "south": (0, 1), "north": (0, -1)}
DW = DH = 0
for side, (dx, dy) in SETS.items():
    # east is x2vnc's default and is not named
    proc = start("-passwdfile", PW, *([] if side == "east" else ["-" + side]), "-timeout", "2", "-layout", "us",
                 "-no-clipboard")
    try:
        check(f"{side}: set up", allow())
        if fails:
            raise SystemExit(1)
        DW, DH = corner_of_desktop()
        spin(0.6)
        # a quarter of the way along the edge, pushed outward
        goto(DW // 4 if dy else DW // 2, DH // 4 if dx else DH // 2)
        spin(0.05)
        move(dx * 5000, dy * 5000)
        move(dx * 4, dy * 4, 20)
        check(f"{side}: crosses", wait(lambda: active() is True, 1))
        if fails:
            raise SystemExit(1)
        # stop pushing, then look along the edge: the position there is proportional
        spin(0.05)
        x, y, _ = pointer()
        along = near(y, H / 4) if dx else near(x, W / 4)
        check(f"{side}: arrives at the same proportion along the edge", along, (x, y))
        # move a third of the desktop along the edge, then straight back
        spin(0.05)
        move(dx * 40, dy * 40)
        move(abs(dy) * 200, abs(dx) * 200)
        spin(0.05)
        x, y, _ = pointer()
        press(e.BTN_LEFT, True, "ptr")
        move(-dx * 3000, -dy * 3000)
        check(f"{side}: a drag is held inside", active() is True)
        press(e.BTN_LEFT, False, "ptr")
        move(-dx * 4, -dy * 4)
        check(f"{side}: comes back at once", wait(lambda: active() is False, 0.5))
        spin(0.2)
        lx, ly = local[0]
        want = (y / H * DH) if dx else (x / W * DW)
        got = ly if dx else lx
        edge = {"east": DW - lx, "west": lx, "south": DH - ly, "north": ly}[side]
        check(f"{side}: reappears there", near(got, want, 25) and edge < 40, f"{local[0]} wanted {want:.0f}")
        if side in ("east", "north"):
            spin(0.6)
            move(dx * 5000, dy * 5000)
            move(dx * 4, dy * 4, 20)
            check(f"{side}: crosses again", wait(lambda: active() is True, 1))
            if side == "east":
                press(e.KEY_LEFTCTRL, True)
                press(e.KEY_F12, True)
                check("Ctrl-F12 comes back", wait(lambda: active() is False, 0.5) and wait(lambda: not keys()), keys())
                press(e.KEY_F12, False)
                press(e.KEY_LEFTCTRL, False)
            else:
                spin(1)
                check("stays before the timeout", active() is True)
                check("-timeout comes back", wait(lambda: active() is False, 2))
    finally:
        proc.terminate()
        check(f"{side}: clean exit", proc.wait(5) == 0, proc.returncode)
for delay, least in ((0, 60), (400, 460)):                  # KWin's 75 ms, measured roughly, and ours
    proc = start("-passwdfile", PW, "-south", "-delay", str(delay), "-layout", "us", "-no-clipboard")
    try:
        check(f"-delay {delay}: set up", allow())
        if fails:
            raise SystemExit(1)
        goto(DW // 2, DH // 2)
        spin(0.1)
        if delay:
            move(0, 5000)
            move(0, 4, 12)                                  # about 150 ms: enough for KWin, not for this
            goto(DW // 2, DH // 2)
            spin(0.4)
            check("a short push does not cross", active() is False)
        began = time.monotonic()
        move(0, 5000)
        while active() is not True and time.monotonic() - began < 1.5:
            move(0, 4)
        took = (time.monotonic() - began) * 1000
        check(f"-delay {delay}: crosses in time", active() is True and least <= took < least + 90, f"{took:.0f} ms")
    finally:
        proc.terminate()
        proc.wait(5)

# The way over by key needs evdev, which a virtual KWin does not feed: see only that the key arrives.
proc = start("-passwdfile", PW, "-backend", "evdev", "-device-name", "no such device", "-edgewidth", "0")
try:
    check("hotkey only: set up", wait(lambda: said("waiting for the hotkey"), 3))
    press(e.KEY_LEFTCTRL, True)
    press(e.KEY_F12, True)
    press(e.KEY_F12, False)
    press(e.KEY_LEFTCTRL, False)
    check("KWin reports Ctrl-F12", wait(lambda: said("not entering: no input device"), 4))
finally:
    proc.terminate()
    proc.wait(5)
print("failures:", len(fails))
sys.exit(bool(fails))
