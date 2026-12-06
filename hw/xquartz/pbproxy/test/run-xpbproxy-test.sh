#!/bin/sh
#
# Runs xpbproxy-test against a private Xvfb and a standalone xpbproxy on a private pasteboard, so that it leaves the
# running XQuartz and the general pasteboard alone.
#
# usage: run-xpbproxy-test.sh XPBPROXY XPBPROXY_TEST [XVFB] [-- TEST ARGS]
#
# The untrusted-owner test needs the SECURITY extension. Pass an Xvfb built with -Dxcsecurity=true to run it.

set -u

xpbproxy=$1
xpbproxy_test=$2
shift 2

xvfb=
if [ $# -gt 0 ] && [ "$1" != "--" ]; then
    xvfb=$1
    shift
fi
[ $# -gt 0 ] && [ "$1" = "--" ] && shift

if [ -z "$xvfb" ]; then
    xvfb=$(command -v Xvfb || true)
    [ -z "$xvfb" ] && [ -x /opt/X11/bin/Xvfb ] && xvfb=/opt/X11/bin/Xvfb
fi
if [ -z "$xvfb" ]; then
    echo "Xvfb not found; skipping" >&2
    exit 77
fi

pasteboard=org.xquartz.pbproxy.test.$$
xvfb_pid=
xpbproxy_pid=

cleanup() {
    [ -n "$xpbproxy_pid" ] && kill "$xpbproxy_pid" 2>/dev/null
    [ -n "$xvfb_pid" ] && kill "$xvfb_pid" 2>/dev/null
    wait 2>/dev/null
}
trap cleanup EXIT
trap 'exit 1' INT TERM

# Find a free display number.
display=
for n in 90 91 92 93 94 95 96 97 98 99; do
    if [ ! -e "/tmp/.X$n-lock" ] && [ ! -e "/tmp/.X11-unix/X$n" ]; then
        display=:$n
        break
    fi
done
if [ -z "$display" ]; then
    echo "no free display number" >&2
    exit 77
fi

"$xvfb" "$display" -nolisten tcp >/dev/null 2>&1 &
xvfb_pid=$!

tries=0
while [ ! -e "/tmp/.X11-unix/X${display#:}" ]; do
    tries=$((tries + 1))
    if [ $tries -gt 100 ] || ! kill -0 "$xvfb_pid" 2>/dev/null; then
        echo "Xvfb did not start" >&2
        exit 77
    fi
    sleep 0.1
done

# Pin the preferences, so that the user's own XQuartz settings do not change the result.
DISPLAY=$display "$xpbproxy" -pasteboard "$pasteboard" \
    -sync_clipboard_to_pasteboard YES -sync_pasteboard_to_clipboard YES -sync_pasteboard_to_primary YES \
    -sync_primary_on_select NO -sync_pasteboard_concealed NO -sync_pasteboard_from_untrusted_clients YES &
xpbproxy_pid=$!

DISPLAY=$display "$xpbproxy_test" -display "$display" -pasteboard "$pasteboard" "$@"
