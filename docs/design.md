# Design

- **Edge detection**: the KWin script `kwin/edge.js`, filled in by the daemon, calls `registerScreenEdge` and
  reports over D-Bus (`net.zirize.x2vnc`, `/x2vnc`, `EnterAt` with the pointer position and desktop size;
  `Enter`/`Leave` by hand, property `Active`). KWin wants about 75 ms of pushing first,
  a setting shared by all its edges; `-delay` waits longer on top. Watching `cursorPosChanged` instead was tried and
  dropped: it runs on every motion, shows no glow, and has to imitate KWin's rules for full screen and drags. A Wayland client
  cannot see the global pointer itself. The daemon loads the script, reloads it when KWin restarts,
  and unloads it on exit.
- **Two capture backends** with one interface (`Capture` in `src/x2vnc.h`): `src/evdev.c`, below, and `src/portal.c`
  (`docs/portal.md`), the default. They call `begin`, `input_motion`, `input_wheel`, `input_key` and `leave` of `src/daemon.c`.
- **Errors while crossed over**: sending returns nothing. The first failure is kept in `Rfb.error`, later sends do nothing, and
  `still_connected()` after every event leaves. So no caller can forget to give the input back.
- **C with GLib**: a first version was in Python. It took 37 MB of memory instead of 8, and people who look for an x2vnc
  expect a small C program.
- **evdev capture**: `EVIOCGRAB` on the physical mice and keyboards (needs read access to `/dev/input`). The kernel
  drops the grab when the process dies. uinput devices (input tools, macro programs; recognised by
  their `/sys/devices/virtual` path, since a `phys` can be made up) and keyboards that carry
  only media keys stay local. The grab is refused while any key or button is held, since
  KWin would never see the release.
- **Raw counts**: grabbed events skip libinput, so there is no pointer acceleration with evdev. evdev also
  cannot place the local pointer: after an edge crossing it reappears where it left, not where it came back.
- **No pixels**: the server sends framebuffer data only on request, and none is made. Motion is
  sent at most every 8 ms, because other viewers still have to follow the cursor.
- **Connect per crossing**: an idle connection would look like a viewer to scripts that count connections to
  the VNC port.
- **DesktopSize is announced** although no update is requested: without it TigerVNC closes the connection when the desktop
  changes its size. TigerVNC then sends the new size unasked; servers that do not are up to date at the next crossing.
- **Shared flag** is set in ClientInit, or TigerVNC would drop the other viewers.
- **Keys go as keysyms** (libxkbcommon, layout `--layout`). TigerVNC ignores the scancode of the QEMU
  key event unless the server runs with `RawKeyboard=1`.
- **Clipboard**: extended clipboard (UTF-8) with klipper's D-Bus API locally. TigerVNC fetches text
  lazily and forgets it when the client that offered it disconnects.
  Older servers get Latin-1, which TightVNC and x11vnc put into the X cut buffer only, not into the selections.
- **When the other side fails**: a server that dies ends the crossing at once. One that hangs is not noticed until the
  send buffer is full, but the return works locally and needs no answer. A network that swallows everything
  ends it after 5 s (`TCP_USER_TIMEOUT`). If this program is killed, the kernel or KWin gives the input back.
- **Idle time**: KWin sees captured input as activity with the portal, but nothing of a grabbed device, so
  `src/evdev.c` calls `SimulateUserActivity` every 20 s of use, or the screen would lock meanwhile.
- **Several screens**: the KWin script sends the geometry of every screen, because the side of the whole desktop may lie where
  a smaller screen does not reach; the pointer has to come back on a screen. KWin itself resists at the seam
  between two screens (its edge barrier), which looks like a stuck pointer in tests that move slowly.
- **Ways of x2vnc** (options, edges, return, speed, hotkey) and where this differs: `docs/x2vnc-compat.md`.
- **Not supported**: security types other than None and VNC password, the BTN_EXTRA mouse button,
  clipboard formats other than text.

Prior art (2026-12-30): x2vnc is X11 only; no Wayland port was found. Deskflow and Lan Mouse do edge
switching on KDE Wayland but need their own peer program on the other side instead of a VNC server.
