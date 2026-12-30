#!/bin/bash
# Runs kwin_capture_probe.py in a private virtual KWin (docs/portal.md); the live session is not touched.
cd "$(dirname "$0")"
[ -n "${PROBE_BUS:-}" ] || PROBE_BUS=1 exec timeout 50 dbus-run-session -- bash "$PWD/$(basename "$0")"
D=$(mktemp -d); export XDG_RUNTIME_DIR=$D XDG_CONFIG_HOME=$D/c; unset WAYLAND_DISPLAY DISPLAY; mkdir $D/c
kwin_wayland --virtual --width 1000 --height 700 --no-lockscreen --no-global-shortcuts --no-kactivities --socket probe-0 >$D/log 2>&1 & k=$!
for i in $(seq 40); do busctl --user --timeout=1 introspect org.kde.KWin /org/kde/KWin/EIS/InputCapture >/dev/null 2>&1 && break; sleep .2; done
timeout 25 python3 kwin_capture_probe.py 1000 700; echo "probe exit $?"; kill $k; wait $k 2>/dev/null; tail -5 $D/log; rm -rf "$D"
