#!/bin/bash
# The daemon against other VNC servers than TigerVNC, each a throwaway one on a private bus.
#   tests/servers.sh x11vnc|tightvnc|wayvnc|qemu     they can run at the same time
# Needs the server in PATH (wayvnc: also sway, wev and wl-clipboard); none is a dependency of the program.
# Without installing: apt-get download them, dpkg-deb -x into one directory, and set PATH and LD_LIBRARY_PATH to it.
set -u
cd "$(dirname "$0")" || exit 1
kind=${1:?which server}
if [ -z "${SERVERS_DIR:-}" ]; then
    SERVERS_DIR=$(mktemp -d); export SERVERS_DIR
    trap 'rm -rf --one-file-system "$SERVERS_DIR"' EXIT
    mkdir -m 700 "$SERVERS_DIR/run"
    timeout 60 dbus-run-session -- bash "$PWD/$(basename "$0")" "$kind" 2>&1 | grep -v "Deprecat\|register_object("
    exit "${PIPESTATUS[0]}"
fi
D=$SERVERS_DIR
trap 'kill $(jobs -p) 2>/dev/null; wait' EXIT
screen=(-localhost -ac -geometry 1280x720 -depth 24)
case $kind in
x11vnc)
    n=71
    Xtigervnc :$n -rfbport 5871 -SecurityTypes none "${screen[@]}" 2>/dev/null &
    sleep 1
    x11vnc -display :$n -rfbport 59$n -localhost -nopw -forever -shared -xrandr >"$D/log" 2>&1 & ;;
tightvnc)
    n=70
    Xtightvnc :$n -rfbport 59$n "${screen[@]}" -alwaysshared >"$D/log" 2>&1 & ;;
wayvnc)
    n=73
    unset DISPLAY WAYLAND_DISPLAY SWAYSOCK
    export XDG_RUNTIME_DIR=$D/run WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
    printf '%s\n' 'output HEADLESS-1 resolution 1280x720' 'default_border none' 'xwayland disable' \
        "exec wayvnc 127.0.0.1 59$n >$D/log 2>&1" >"$D/config"
    sway -c "$D/config" >"$D/sway.log" 2>&1 &
    sleep 1
    export WAYLAND_DISPLAY=wayland-1 SWAYSOCK=$(echo "$D"/run/sway-ipc.*)
    # Not through sway's exec: that puts it out of reach of the trap, and wev spins at 100% CPU once sway is gone.
    stdbuf -oL wev >"$D/events" 2>&1 & ;;
qemu)
    n=74
    qemu-system-x86_64 -nodefaults -vga std -device qemu-xhci -device usb-tablet -m 64 -display none \
        -vnc 127.0.0.1:$n -trace 'input_event_*' -D "$D/events" >"$D/log" 2>&1 & ;;
*)  echo "unknown server"; exit 2 ;;
esac
sleep 2
case $kind in x11vnc|tightvnc) export DISPLAY=:$n; xterm -geometry 200x50+0+0 -e "cat >$D/typed" & sleep 1 ;; esac
/usr/bin/python3 e2e_servers.py 59$n "$kind"; code=$?
[ $code = 0 ] || tail -n 15 "$D/log"
exit $code
