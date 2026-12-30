#!/bin/bash
# End-to-end test against a throwaway Xtigervnc; never touches a running desktop or the real mouse.
#   tests/run.sh          local server
#   tests/run.sh HOST     server of the version installed on HOST, over ssh forwards
set -euo pipefail
cd "$(dirname "$0")/.."
opts=(-SecurityTypes none -localhost=1 -ac -geometry 1280x720 -depth 24)
host=${1:-}
if [ -n "$host" ]; then
    n=79
    [ ! -e /tmp/.X11-unix/X$n ] || { echo "display :$n is in use"; exit 1; }
    ssh -o ExitOnForwardFailure=yes -L 5979:127.0.0.1:5979 \
        -L /tmp/.X11-unix/X$n:/tmp/.X11-unix/X$n "$host" \
        "exec timeout 90 Xtigervnc :$n -rfbport 5979 ${opts[*]}" </dev/null >/dev/null 2>&1 &
else
    n=77
    Xtigervnc :$n -rfbport 5977 "${opts[@]}" >/dev/null 2>&1 &
fi
pid=$!
cleanup() {
    if [ $n = 79 ]; then            # our own server: only this script uses :79
        timeout 5 ssh "$host" 'kill $(cat /tmp/.X79-lock)' 2>/dev/null || true
        rm -f /tmp/.X11-unix/X79
    fi
    kill $pid 2>/dev/null || true
}
trap cleanup EXIT
for _ in $(seq 50); do DISPLAY=:$n timeout 2 xclip -version >/dev/null 2>&1 && (exec 3<>/dev/tcp/127.0.0.1/59$n) 2>/dev/null && break; sleep 0.2; done
sleep 1
DISPLAY=:$n timeout 50 dbus-run-session -- /usr/bin/python3 tests/e2e.py 59$n
