"""Run by portal.sh: a corner, through the real portal."""
import signal
import sys

from evdev import ecodes as e

from common import BUS_NAME, OBJ_PATH
from virtual_kwin import (L, activations, active, allow, bus, check, ctx, devs, fails, frame, local, move, now,
                          press, spin, start, tap, wait)
from xstate import keys, pointer, wheel_buttons

ARGS = "-southwest -speed 1 -layout us -escape Scroll_Lock -no-clipboard".split()


def cross():
    move(-3000, 0)
    move(0, 3000)
    move(-6, 6, 12)
    return wait(lambda: active() is True, 1)


proc = start(*ARGS)
try:
    check("the dialog is answered and the session set up", allow())
    if fails:
        raise SystemExit(1)
    move(-3000, -3000)
    move(400, 0)
    move(0, 3000)
    move(0, 10, 30)
    check("pushing at the middle of the bottom edge does nothing", active() is False)

    check("pushing into the corner crosses over", cross())
    if fails:
        raise SystemExit(1)
    move(-3000, 3000)
    move(0, -3000)
    move(1279, 0)                             # to the corner exactly: any more would return
    check("reaches the remote corners", wait(lambda: pointer()[:2] == (1279, 0)), pointer())
    move(-300, 200)
    check("motion", wait(lambda: pointer()[:2] == (979, 200)), pointer())
    press(e.BTN_LEFT, True, "ptr")
    check("button down", wait(lambda: pointer()[2] == 1), pointer())
    press(e.BTN_LEFT, False, "ptr")
    check("button up", wait(lambda: pointer()[2] == 0), pointer())
    def scroll():
        for x, y in ((0, -120), (0, 60), (0, 60), (0, 120), (120, 0)):      # two halves make a notch
            L.ei_device_scroll_discrete(devs["ptr"], x, y)
            frame(devs["ptr"], now(ctx))
            spin(0.03)

    got = wheel_buttons(scroll)
    check("wheel up, down, down, right", got == [4, 5, 5, 7], got)

    bad = []
    for code in (e.KEY_A, e.KEY_1, e.KEY_ENTER, e.KEY_LEFT, e.KEY_F5, e.KEY_LEFTMETA, e.KEY_RIGHTCTRL):
        press(e.KEY_LEFTSHIFT, True)
        press(code, True)
        if not wait(lambda: keys() == {e.KEY_LEFTSHIFT + 8, code + 8}, 0.5):
            bad.append((e.KEY[code], sorted(k - 8 for k in keys())))
        press(code, False)
        press(e.KEY_LEFTSHIFT, False)
        if not wait(lambda: not keys(), 0.5):
            bad.append(("stuck", e.KEY[code]))
    check("keys, with Shift", not bad, bad)

    move(300, -200)
    move(10, 0, 10)
    check("pushing right in the corner returns", wait(lambda: active() is False))
    spin(0.3)
    at = local[0]
    check("the local pointer comes back near the corner", at and at[0] < 120 and at[1] > 500, at)
    move(100, -100)
    check("and moves again", wait(lambda: local[0] and local[0][0] > at[0] + 50), local[0])

    spin(0.6)
    check("crosses a second time", cross())
    tap(e.KEY_SCROLLLOCK)
    check("escape key returns", wait(lambda: active() is False))

    spin(0.6)
    move(400, 0)
    move(0, 3000)
    move(0, 10, 10)
    check("the edges are off again after a return", len(activations) == 2, activations)
    bus.call_sync(BUS_NAME, OBJ_PATH, BUS_NAME, "Enter", None, None, 0, 4000, None)
    spin(1.8)
    move(0, 10, 10)
    check("a corner report without a push runs out", len(activations) == 2, activations)

    move(100, -200)
    check("crosses a third time", cross())
    proc.send_signal(signal.SIGKILL)
    proc.wait()
    spin(0.5)
    local[0] = None
    move(60, -60, 3)
    check("a killed daemon gives the input back", wait(lambda: local[0] is not None), local[0])

    proc = start(*ARGS)
    check("a restarted daemon works again", allow() and cross())
finally:
    proc.terminate()
    check("clean exit", proc.wait(5) == 0, proc.returncode)
print("failures:", len(fails))
sys.exit(bool(fails))
