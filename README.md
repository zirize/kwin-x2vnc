# kwin-x2vnc: x2vnc for KDE Plasma on Wayland

📄 Project page: **[kwin-x2vnc: x2vnc for KDE Plasma on Wayland](https://zirize.github.io/kwin-x2vnc/)** · More projects: **[zirize.github.io](https://zirize.github.io/)**

`kwin-x2vnc` does on KDE Plasma Wayland what [x2vnc](http://fredrik.hubbe.net/x2vnc.html) does on X11: push the
pointer over the edge of your screen, and your mouse and keyboard drive the desktop of a VNC server, as if its
screen stood next to yours. Go back over the edge to return.

```
kwin-x2vnc -passwdfile ~/.vncpasswd otherhost:0
```

- **The other side needs only a VNC server.** No companion program, unlike Deskflow or Lan Mouse.
- **No picture is transferred.** It is for a desktop you already see on a screen of its own: a second computer, a
  Raspberry Pi running a VNC viewer, a wall display. Other viewers stay connected.
- **x2vnc's command line works**: `-north -south -east -west -hotkey -passwdfile -accel -timeout` and others, with
  the same defaults. [What is the same and what differs](docs/x2vnc-compat.md).
- **Corners too**: `-southwest` and so on.
- **Copied text goes along** in both directions, in UTF-8 where the server supports it.
- **No access to `/dev/input` needed**: it uses the InputCapture portal, the way KDE provides for this.

## Install

Needs KDE Plasma 6.1 or later on Wayland, which means Debian 13 or later and Ubuntu/Kubuntu 25.04 or later.

**Debian, Ubuntu on a PC (amd64)**: download the `.deb` from [Releases](https://github.com/zirize/kwin-x2vnc/releases) and

```
sudo apt install ./kwin-x2vnc_0.1.0_amd64.deb
```

It can be installed beside the `x2vnc` package.

**From source**, for everything else. It is a small C program; on Debian the build needs

```
sudo apt install build-essential pkg-config libglib2.0-dev libei-dev libxkbcommon-dev zlib1g-dev
make && sudo make install
```

elsewhere the development files of GLib 2.74, libei 1.2, libxkbcommon and zlib. `xdg-desktop-portal-kde` has to be installed to
run it. `packaging/build-deb.sh` builds the package.

## Use

```
kwin-x2vnc otherhost:0                    # the right edge, as in x2vnc
kwin-x2vnc -south otherhost:0             # the bottom edge
kwin-x2vnc -southwest otherhost:0         # the bottom left corner
```

Plasma asks once per start whether the program may take over the pointer and keyboard; allow it. Then push the
pointer over the edge. To come back, move back over the same edge or press `Ctrl-F12`. `man kwin-x2vnc` describes all
options. To start it at login, add the command in *System Settings → Autostart*.

If your input ever does not come back, press `Meta+Shift+Esc`; KWin then ends the capture itself.

### Things to know

- Plasma shows an "Input Capture started" notification at every crossing. This program cannot prevent it.
- Up to Plasma 6.6 the permission dialog appears at every start. From Plasma 6.7 on, tick "Allow restoring on future
  sessions" in it and it stays away.
- With the portal, the hotkey only comes back: a capture can start only at a screen edge.
- Only for Wayland. In an X11 session it tells you to use the original x2vnc.
- `-backend evdev` works without dialog and notification, and with the hotkey in both directions (Plasma
  has Ctrl+F12 on "Show Desktop", so free it or choose another with `-hotkey`), but needs read access to
  `/dev/input`. That access lets every program you run read everything you type.
- VNC is not encrypted. Use it on a network you trust or through `ssh -L`.

## Tested on

| System | Plasma | How |
|---|---|---|
| Debian 13 | 6.3 | package installed in a virtual machine, full Plasma session, both backends |
| Ubuntu 26.04 LTS | 6.6 | portal backend in a virtual KWin with the real KDE portal; evdev backend on a real desktop |
| Debian sid | 6.7 | like Debian 13 |

VNC servers: TigerVNC 1.12, 1.15 and 1.16; also x11vnc 0.9.17, TightVNC 1.3, wayvnc 0.9 (sway) and QEMU 10.2, all for
pointer, keys and return. The clipboard works fully with TigerVNC and wayvnc. x11vnc and TightVNC keep the text
in the old X cut buffer, which today's programs do not read; with QEMU it was not tried. Windows and macOS servers, and other
distributions, have not been tried.

Also tried, with the portal: hundreds of crossings, two screens of different size, and servers that hang, die or
change their desktop size while the input is over there.

The tests are in Python and work the finished program from outside. They need `make all build/units`, TigerVNC's server, `xclip`, `xev`, `xrandr`, python-evdev and PyGObject; `tests/portal.sh` runs in a virtual KWin of its own and
`tests/run.sh` uses fake input devices, so neither disturbs your session.

## How it works

A small KWin script reports when the pointer is pushed against the edge. The program then connects to the VNC server and
enables an input capture through the portal; KWin hands over the events, which go out as VNC pointer and key messages. No
framebuffer update is ever requested. More in [docs/design.md](docs/design.md) and [docs/portal.md](docs/portal.md).

## License

GPL-2.0-or-later. Written from scratch; x2vnc by Fredrik Hübinette served as the model for options and behaviour.
