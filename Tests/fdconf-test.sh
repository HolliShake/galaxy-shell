#!/usr/bin/env bash
# fdconf-test.sh — freedesktop.org conformance suite (Tests/).
#
# One Xvfb display, one shell (software GL path), and the
# Tests/fdconf-test client asserting the EWMH/ICCCM contract the shell
# promises: root hints a pager may read (_NET_SUPPORTED contents,
# _NET_DESKTOP_VIEWPORT/_NET_DESKTOP_GEOMETRY format, per-desktop
# _NET_WORKAREA), the ICCCM WM_STATE / WM_CHANGE_STATE lifecycle, the
# advertised _NET_WM_STATE message semantics (HIDDEN,
# DEMANDS_ATTENTION), the SKIP_TASKBAR echo, _NET_RESTACK_WINDOW
# stacking, and _NET_WM_STRUT_PARTIAL reservation of dock clients.
# The audit itself is Docs/FREEDESKTOP-CONFORMANCE.md.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ART="$HERE/artifacts-fdconf"
DISPLAY_ID=":98"
mkdir -p "$ART"
rm -rf "$ART"/*

fail() { echo "fdconf-test: $1" >&2; }
FAILURES=0

# --- Xvfb ------------------------------------------------------------
# a leftover server on this display would make every later check run
# against a stale shell: clear it before binding
pkill -f "Xvfb $DISPLAY_ID" 2>/dev/null
sleep 0.3
Xvfb "$DISPLAY_ID" -screen 0 1280x800x24 -nolisten tcp \
    >"$ART/xvfb.log" 2>&1 &
XVFB_PID=$!
for _ in $(seq 1 50); do
    if DISPLAY="$DISPLAY_ID" timeout 2 "$HERE/../Tools/xshot" \
            "$ART/.probe.ppm" >/dev/null 2>&1; then
        rm -f "$ART/.probe.ppm"
        break
    fi
    sleep 0.1
done
if [ ! -e /proc/$XVFB_PID ]; then
    fail "Xvfb failed to start"
    exit 1
fi

# --- the conformance client, built if needed -------------------------
if [ ! -x "$HERE/fdconf-test" ]; then
    cc -std=c23 -Wall -Wextra -o "$HERE/fdconf-test" \
        "$HERE/fdconf-test.c" -lX11 || {
        fail "the conformance client did not compile"
        kill $XVFB_PID 2>/dev/null
        exit 1
    }
fi

# --- the shell + client inside one session bus -----------------------
run_shell() {
    GALAXY_ALLOW_SOFTWARE_GL=1 \
    DISPLAY="$DISPLAY_ID" \
        "$HERE/../galaxy" >"$ART/galaxy-fdconf.log" 2>&1 &
    GALAXY_PID=$!
    for _ in $(seq 1 50); do
        if DISPLAY="$DISPLAY_ID" timeout 2 "$HERE/../Tools/xshot" \
                "$ART/.probe.ppm" >/dev/null 2>&1; then
            rm -f "$ART/.probe.ppm"
            break
        fi
        sleep 0.1
    done
    [ -e /proc/$GALAXY_PID ] || { fail "the shell died at startup"; return 1; }
    return 0
}

if ! run_shell; then
    kill $XVFB_PID 2>/dev/null
    exit 1
fi

DISPLAY="$DISPLAY_ID" timeout 60 "$HERE/fdconf-test" \
    >"$ART/fdconf.log" 2>&1
RC=$?
cat "$ART/fdconf.log"

if grep -q "FAILED" "$ART/fdconf.log"; then
    FAILURES=$((FAILURES + 1))
fi
if [ $RC -ne 0 ]; then
    FAILURES=$((FAILURES + 1))
    fail "the conformance client exited $RC"
fi

kill $GALAXY_PID 2>/dev/null
sleep 0.3
if [ -e /proc/$GALAXY_PID ]; then
    kill -9 $GALAXY_PID 2>/dev/null
fi
kill $XVFB_PID 2>/dev/null

if [ $FAILURES -ne 0 ]; then
    echo "fdconf-test: FAILED ($FAILURES)"
    exit 1
fi
echo "fdconf-test: OK (freedesktop.org conformance asserted)"
exit 0
