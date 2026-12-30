# Compatibility with x2vnc

Reference: x2vnc 1.7.2 (Debian/Ubuntu package and its source), read on 2026-12-30. Its command lines are meant
to work unchanged: `x2vnc -passwdfile $HOME/.vncpasswd -resurface host:0`.

## The same

- One-dash options; `host:display`; the east edge by default; `-north -south -west`.
- Entering at the same proportion along the edge, and the local pointer reappearing likewise (portal backend).
- Coming back at once when the pointer crosses back, but not while a button is held.
- `-hotkey` (default Ctrl-F12, same notation), `-timeout` (default 590 s), `-passwdfile`/`-passwd` (vncpasswd
  file, asked for and created if missing), `-accel` with the factor (remote pixels / local pixels)^0.25 and
  small movements left unaccelerated, `-wheelhack -reversewheel -scrolllines -navhack -mac -trimsel`.
- Keys are sent as the local keyboard layout gives them.
- RFB 3.3, 3.7 and 3.8.

## Different

| x2vnc | Here | Why |
|---|---|---|
| crosses on touching the edge | after KWin's activation delay (about 75 ms of pushing) | the edge is KWin's, and so are its glow, its delay and its settings |
| a drag may cross over | not while a button is held | KWin does not report the edge then |
| hotkey crosses both ways | with the portal it only comes back | the portal starts a capture only at an edge |
| Ctrl-F12 is free | Plasma has "Show Desktop" on it; the program says so at the start | with evdev, free it or use `-hotkey` |
| without `-shared` other viewers are dropped | always shared | never wanted |
| stays connected | connects per crossing (`docs/design.md`) | so `-noreconnect` means nothing |
| primary selection | clipboard, UTF-8 where the server can | |
| whole west/north edge | not its top-left corner pixel | Plasma's Overview sits there |
| `-resurface -display -nowheel -debug -restingx -restingy` | accepted, no effect | |
| `-noblank -lockdelay -desktop` | accepted with a notice, no effect | not built |
| `-listen -tunnel -via` | refused with an explanation | not built; `ssh -L` does the latter two |

Added: `-delay` (waits longer, never shorter), corners (`-southwest` ...; coming back takes a short sideways push), `-backend`, `-speed` (instead of
`-accel`), `-escape`, `-layout`, `-no-clipboard`, `host:port` from 100 up and `host::port`.
