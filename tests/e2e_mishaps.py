"""Run by portal.sh: what must never cost the user the mouse and keyboard. Cases, by the second argument:
mishaps (servers and portals that hang or die, a remote desktop that changes size), screens (two screens of
different size) and endure-SIDE (crossings for a minute, with a look at what they leave behind)."""
import os
import random
import re
import shlex
import signal
import subprocess
import sys
import time

from evdev import ecodes as e

from virtual_kwin import PORT, active, allow, check, fails, local, move, out, press, said, spin, start, tap, wait

CASE = sys.argv[2]
OPTS = ["-layout", "us", "-no-clipboard"]


def goto(x, y):
    """Move the local pointer to a place, from a known one."""
    move(-9000, -9000)
    spin(0.05)
    for _ in range(12):             # KWin holds the pointer back between two screens
        dx, dy = x - round(local[0][0]), y - round(local[0][1])
        if not (dx or dy):
            break
        move(dx, dy)
        spin(0.02)


def push(dx, dy):
    """Push outward until it has crossed over."""
    end = time.monotonic() + 1.5
    while active() is not True and time.monotonic() < end:
        move(dx * 4, dy * 4)
    return active() is True


def is_local():
    """Whether the local pointer obeys the mouse, and KWin the keyboard."""
    goto(300, 300)
    before = local[0]
    move(50, 30)
    if not wait(lambda: local[0] and round(local[0][0] - before[0]) == 50, 0.5):
        return False
    for code, down in ((e.KEY_LEFTMETA, 1), (e.KEY_J, 1), (e.KEY_J, 0), (e.KEY_LEFTMETA, 0)):
        press(code, down)
    heard = wait(lambda: local[0] == (-7.5, -7.5), 0.5)
    move(1, 0)
    return heard


def hotkey():
    press(e.KEY_LEFTCTRL, True)
    press(e.KEY_F12, True)
    came = wait(lambda: active() is False, 0.5)
    press(e.KEY_F12, False)
    press(e.KEY_LEFTCTRL, False)
    return came


def pids(name):
    """Processes of this private session by command name."""
    mine = os.environ["PORTAL_TEST_DIR"].encode()
    found = []
    for pid in filter(str.isdigit, os.listdir("/proc")):
        try:
            with open(f"/proc/{pid}/comm") as f, open(f"/proc/{pid}/environ", "rb") as env:
                if f.read().strip() == name[:15] and mine in env.read():
                    found.append(int(pid))
        except OSError:
            pass
    return found


def endure(side):
    from xstate import keys, pointer
    rnd = random.Random(5)
    dx, dy = ("east" in side) - ("west" in side), ("south" in side) - ("north" in side)
    corner = bool(dx and dy)
    proc = start("-" + side, *OPTS)

    def cost():
        with open(f"/proc/{proc.pid}/status") as f:
            rss = int(re.search(r"VmRSS:\s+(\d+)", f.read())[1])
        return rss, len(os.listdir(f"/proc/{proc.pid}/fd"))

    count, bad, early = 0, [], None
    try:
        check("set up", allow())
        end = time.monotonic() + 75
        while not fails and not bad and time.monotonic() < end:
            spin(0.45)
            if corner:
                goto(300, 600)
                move(dx * 5000, dy * 5000)
            else:
                goto(rnd.randint(50, 1100), rnd.randint(50, 850))
                move(dx * 5000, dy * 5000)
            if not push(dx, dy):
                bad.append((count, "did not cross"))
                break
            count += 1
            for _ in range(rnd.randint(0, 6)):
                move(rnd.randint(1, 60) * dx, rnd.randint(1, 60) * (dy or 1))
            code = rnd.choice((e.KEY_A, e.KEY_LEFTSHIFT, e.KEY_ENTER, e.KEY_LEFTMETA))
            tap(code)
            how = rnd.choice(("push", "hotkey", "held key"))
            if how == "push":
                move(-dx * 9000, -dy * 9000)
                for _ in range(60):
                    if active() is not True:
                        break
                    move(-dx * 5, -dy * 5)
                came = wait(lambda: active() is False, 0.5)
            else:
                if how == "held key":
                    press(e.KEY_B, True)
                came = hotkey()
                if how == "held key":
                    press(e.KEY_B, False)
            if not came:
                bad.append((count, how, "did not return"))
            elif not wait(lambda: not keys() and not pointer()[2], 0.5):
                bad.append((count, how, "left pressed", keys(), pointer()))
            elif not is_local():
                bad.append((count, how, "the local pointer is dead", local[0]))
            if count == 10:
                early = cost()
        late = cost()
        check("every crossing worked", not bad and count > 25, f"{count} crossings {bad}")
        check("nothing piles up", early and late[1] <= early[1] and late[0] < early[0] + 1500,
              f"kB of memory and open files {early} -> {late}")
    finally:
        proc.terminate()
        check("clean exit", proc.wait(5) == 0, proc.returncode)


def server(*size):
    p = subprocess.Popen(shlex.split(os.environ["VNC_SERVER"]), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    spin(1)
    return p


def cross_east(name):
    spin(0.7)
    goto(600, 450)
    move(5000, 0)
    check(name, push(1, 0))
    return not fails


def screen_size():
    text = subprocess.run(["xrandr"], capture_output=True, text=True, timeout=5).stdout
    return tuple(map(int, re.search(r"current (\d+) x (\d+)", text).groups()))


def mishaps():
    vnc = server()
    from xstate import pointer
    proc = start("-east", *OPTS, "-wheelhack", "-scrolllines", "1000")
    try:
        check("set up", allow())
        if not cross_east("crosses"):
            return
        # -- the remote desktop changes size --
        for size, name in (("1024x768", "smaller"), ("1920x1080", "larger")):
            subprocess.run(["xrandr", "-s", size], timeout=5, capture_output=True)
            spin(0.3)
            check(f"the remote desktop is {name}", screen_size() == tuple(map(int, size.split("x"))), screen_size())
            check("and we stay over", active() is True)
            move(5000, 5000)
            spin(0.1)
            print("     | farthest place", pointer()[:2])
            move(-5000, 0)
            move(-4, 0)
            check("and come back by the edge", wait(lambda: active() is False, 0.5) and is_local())
            if not cross_east("crosses again"):
                return
            move(5000, 5000)
            spin(0.1)
            w, h = screen_size()
            check("the new size is used", pointer()[:2] == (w - 1, h - 1), pointer())
        # -- the server hangs --
        vnc.send_signal(signal.SIGSTOP)
        move(-50, 20, 20)
        press(e.KEY_A, True)
        check("the hotkey returns from a hung server", hotkey() and is_local())
        press(e.KEY_A, False)
        spin(0.7)
        goto(600, 450)
        move(5000, 0)
        began = time.monotonic()
        move(4, 0, 100)
        check("no crossing to a hung server", active() is False and said("cannot connect"),
              f"{time.monotonic() - began:.1f} s")
        check("the local pointer is free after that", is_local())
        vnc.send_signal(signal.SIGCONT)
        spin(1)
        if not cross_east("crosses once the server is back"):
            return
        vnc.send_signal(signal.SIGSTOP)
        import ctypes
        import virtual_kwin as v
        began = time.monotonic()
        while active() is True and time.monotonic() - began < 15:       # 16 kB a notch, until nothing fits any more
            for _ in range(20):
                v.L.ei_device_scroll_discrete(v.devs["ptr"], 0, ctypes.c_int32(120))
                v.frame(v.devs["ptr"], v.now(v.ctx))
            spin(0.05)
        check("a full connection gives the input back", wait(lambda: active() is False, 3) and is_local(),
              f"{time.monotonic() - began:.1f} s {out[-1]}")
        vnc.send_signal(signal.SIGCONT)
        vnc.kill()
        vnc.wait()
        spin(0.5)
        vnc = server()
        if not cross_east("crosses to the new server"):
            return
        vnc.kill()                                          # -- the server dies --
        vnc.wait()
        check("a dead server gives the input back", wait(lambda: active() is False, 0.5) and is_local())
        vnc = server()
        # -- we die --
        if not cross_east("crosses before we are killed"):
            return
        proc.kill()
        proc.wait()
        check("the input is back when we are killed", is_local())
        # -- a portal dies --
        for name in ("xdg-desktop-portal", "xdg-desktop-portal-kde"):
            for part in ("xdg-desktop-portal-kde", "xdg-desktop-portal"):
                paths = ("/usr/lib/x86_64-linux-gnu/libexec/" + part, "/usr/libexec/" + part)
                if not any(os.readlink(f"/proc/{pid}/exe") in paths for pid in pids(part)):
                    subprocess.Popen([next(filter(os.path.exists, paths))], stderr=subprocess.DEVNULL)
                    spin(1)
            spin(1)
            proc = start("-east", *OPTS)
            check(f"set up again, before {name} dies", allow())
            if not cross_east("crosses"):
                return
            victims = pids(name)
            victims = [p for p in victims if os.readlink(f"/proc/{p}/exe").endswith("/" + name)]
            for pid in victims:
                os.kill(pid, signal.SIGKILL)
            spin(1)
            check(f"the input is back when {name} is killed", len(victims) == 1 and is_local(), (victims, proc.poll(), out[-2:]))
            proc.kill()
            proc.wait()
            for other in ("xdg-desktop-portal",):
                for pid in pids(other):
                    if os.readlink(f"/proc/{pid}/exe").endswith("/" + other):
                        os.kill(pid, signal.SIGKILL)
            spin(0.5)
    finally:
        proc.kill()
        vnc.kill()


def kscreen(*settings):
    subprocess.run(["timeout", "8", "kscreen-doctor", *settings], capture_output=True)
    spin(1)


def screens():
    """1200x900, and right of it, aligned at the top, 800x600. No screen at the bottom right."""
    from xstate import pointer
    kscreen("output.Virtual-1.scale.1.5", "output.Virtual-1.position.1200,0")
    places = {      # side: (start, expected arrival as fractions, name)
        "east": [((1900, 300), (0, 300 / 899), "the right screen")],
        "west": [((100, 450), (1, 450 / 899), "the left screen")],
        "south": [((600, 700), (600 / 1999, 0), "the left screen"), ((1600, 500), (1600 / 1999, 0), "the right screen")],
        "southwest": [((200, 700), (1, 0), "the left screen")],
        "southeast": [((1900, 500), (0, 0), "the right screen")]}
    for side, starts in places.items():
        dx, dy = ("east" in side) - ("west" in side), ("south" in side) - ("north" in side)
        for delay in ("0", "200"):
            proc = start("-" + side, *OPTS, "-delay", delay)
            try:
                check(f"{side}, delay {delay}: set up", allow())
                if side == "east":
                    spin(0.5)
                    goto(1150, 300)
                    move(30, 0, 8)
                    check("from screen to screen", local[0] and local[0][0] > 1220 and active() is False, local[0])
                for (x, y), (fx, fy), name in starts:
                    spin(0.7)
                    goto(x, y)
                    at = local[0]
                    move(dx * 40, dy * 40, 6)       # one great leap would end at some other place in KWin
                    edge = local[0]
                    over = push(dx, dy)
                    spin(0.05)
                    px, py, _ = pointer()
                    ok = over and abs(px - fx * 1279) < 15 and abs(py - fy * 719) < 15
                    check(f"{side}: from {name}", ok, f"{at} -> {local[0]} -> {(px, py)}")
                    if not over:
                        continue
                    move(-dx * 5, -dy * 5, 30)
                    back = wait(lambda: active() is False, 0.5)
                    spin(0.2)
                    lx, ly = local[0]
                    near = abs(lx - edge[0]) < 160 * abs(dx) + 5 and abs(ly - edge[1]) < 160 * abs(dy) + 5
                    check(f"{side}: back to {name}", back and near, local[0])
                    move(-dx * 40, -dy * 40)
                    spin(0.05)
                    check(f"{side}: and usable there", local[0] != (lx, ly), local[0])
            finally:
                proc.terminate()
                proc.wait(5)


if CASE.startswith("endure-"):
    endure(CASE[7:])
else:
    {"mishaps": mishaps, "screens": screens}[CASE]()
print("failures:", len(fails))
sys.exit(bool(fails))
