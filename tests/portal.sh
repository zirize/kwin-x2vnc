#!/bin/bash
# End-to-end test of --backend portal: virtual KWin, the real KDE portal with its dialog, the real corner
# script and a throwaway Xtigervnc, all on a private bus. The live session is not touched.
#   tests/portal.sh [SCALE [TEST [CASE]]]   screen scale of the virtual KWin (default 1); e2e_portal (default),
#                                     e2e_edges or e2e_mishaps, whose cases (see there) can run at the same time
#   X2VNC=/path/to/kwin-x2vnc         test that program instead of the one here
cd "$(dirname "$0")" || exit 1
scale=${1:-1}
test=${2:-e2e_portal}
case=${3:-}
limit=55; outputs=1
[ "$test" != e2e_mishaps ] || limit=110
[ "$case" != screens ] || outputs=2
if [ -z "${PORTAL_TEST_DIR:-}" ]; then
    PORTAL_TEST_DIR=$(mktemp -d); export PORTAL_TEST_DIR
    trap 'fusermount3 -uq "$PORTAL_TEST_DIR/run/doc"; rm -rf --one-file-system "$PORTAL_TEST_DIR"' EXIT
    mkdir -m 700 "$PORTAL_TEST_DIR"/{run,config,data,state,cache}
    unset DISPLAY
    export XDG_RUNTIME_DIR=$PORTAL_TEST_DIR/run XDG_CONFIG_HOME=$PORTAL_TEST_DIR/config \
        XDG_DATA_HOME=$PORTAL_TEST_DIR/data XDG_STATE_HOME=$PORTAL_TEST_DIR/state \
        XDG_CACHE_HOME=$PORTAL_TEST_DIR/cache XDG_CURRENT_DESKTOP=KDE \
        WAYLAND_DISPLAY=x2vnctest-0 QT_QPA_PLATFORM=wayland LC_ALL=C.UTF-8
    timeout $limit dbus-run-session -- bash "$PWD/$(basename "$0")" "$scale" "$test" "$case" 2>&1 | grep --line-buffered -v "dbus-daemon\|WARNING\|^$\|qt.qpa\|Deprecat\|register_object("
    exit "${PIPESTATUS[0]}"
fi
D=$PORTAL_TEST_DIR
n=$((80 + ${scale%%.*} + ${#scale}))        # another display for another scale or test
security=(-SecurityTypes none)
if [ "$test" = e2e_edges ]; then
    n=$((n + 8))
    echo secret12 | tigervncpasswd -f >"$D/passwd"
    security=(-SecurityTypes VncAuth -PasswordFile "$D/passwd")
fi
case $case in                               # and for each case
    mishaps) n=61 ;; screens) n=62 ;; endure-east) n=63 ;; endure-south) n=64 ;; endure-southwest) n=65 ;;
esac
(unset WAYLAND_DISPLAY; exec kwin_wayland --virtual --width 1200 --height 900 --scale "$scale" --no-lockscreen \
    --no-kactivities --output-count $outputs --socket x2vnctest-0) >"$D/kwin.log" 2>&1 &
export VNC_SERVER="Xtigervnc :$n -rfbport 59$n ${security[*]} -localhost=1 -ac -geometry 1280x720 -depth 24"
if [ "$case" != mishaps ]; then           # that one starts and stops its own
    $VNC_SERVER >/dev/null 2>&1 &
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
for _ in $(seq 50); do [ -S "$XDG_RUNTIME_DIR/x2vnctest-0" ] && break; sleep 0.1; done
QT_LOGGING_RULES='xdp-kde-*.debug=false' /usr/lib/x86_64-linux-gnu/libexec/xdg-desktop-portal-kde >"$D/kde.log" 2>&1 &
sleep 1
/usr/libexec/xdg-desktop-portal >"$D/portal.log" 2>&1 &
sleep 1
DISPLAY=:$n /usr/bin/python3 "$test.py" 59$n $case; code=$?
[ $code = 0 ] || tail -n 8 "$D"/{kwin,kde,portal}.log
exit $code
