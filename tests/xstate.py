"""What the X server on $DISPLAY itself says about pointer, buttons and keys."""
import ctypes
import re
import subprocess
import time

X = ctypes.CDLL("libX11.so.6")
X.XOpenDisplay.restype = ctypes.c_void_p
X.XDefaultRootWindow.restype = ctypes.c_ulong
X.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
X.XQueryPointer.argtypes = [ctypes.c_void_p, ctypes.c_ulong] + [ctypes.c_void_p] * 7
X.XQueryKeymap.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
dpy = X.XOpenDisplay(None)
assert dpy, "no display"


def pointer():
    r = [ctypes.c_ulong(), ctypes.c_ulong()] + [ctypes.c_int() for _ in range(4)] + [ctypes.c_uint()]
    X.XQueryPointer(dpy, X.XDefaultRootWindow(dpy), *[ctypes.byref(v) for v in r])
    return r[2].value, r[3].value, r[6].value >> 8


def keys():
    buf = ctypes.create_string_buffer(32)
    X.XQueryKeymap(dpy, buf)
    return {i for i in range(256) if buf.raw[i // 8] >> (i % 8) & 1}


def wheel_buttons(scroll):
    """Run scroll() and return the X buttons pressed meanwhile (4 up, 5 down, 6 left, 7 right)."""
    xev = subprocess.Popen(["stdbuf", "-oL", "xev", "-root", "-event", "button"], stdout=subprocess.PIPE, text=True)
    time.sleep(0.4)
    scroll()
    time.sleep(0.3)
    xev.terminate()
    text = xev.communicate()[0]
    return [int(n) for n in re.findall(r"ButtonPress event.*?button (\d+)", text, re.S)]
