#!/usr/bin/env bash
# smoke.sh — the GalaxyShell end-to-end test (Tests/), Wayland edition.
#
# The shell is a native wlroots compositor now, so the harness runs it
# on the headless backend with the pixman renderer: no DRM master, no
# Xvfb, no real input devices.  A private dbus-run-session provides the
# session bus the Control IPC (galaxyctl) needs; every step drives the
# shell through that IPC and asserts on what comes back.
#
# Steps:
#   boot           the compositor starts headless and stays up
#   state          galaxyctl GetState answers (IPC is alive)
#   workspaces     SwitchWorkspace 2 -> 1 round-trips
#   dnd            SetDnd on/off round-trips
#   launcher       OpenLauncher opens and closes cleanly
#   screenshot     Screenshot writes a real PNG of the composited
#                  scene — asserted non-blank and panel-painted
#   shutdown       SIGTERM exits gracefully (goodbye path)
#
# XWayland is intentionally absent in this environment: the shell must
# boot without it (the XEmbed tray simply stays empty).
set -u
FAILURES=0
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES+1)); }
pass() { echo "ok:   $1"; }

HERE="$(cd "$(dirname "$0")" && pwd)"   # Tests/ directory
ROOT="$(cd "$HERE/.." && pwd)"
ART="$HERE/artifacts"
RUN="$(mktemp -d /tmp/galaxy-smoke.XXXXXX)"
export XDG_RUNTIME_DIR="$RUN"
export WLR_BACKENDS=headless
export WLR_RENDERER=pixman
export WLR_LIBINPUT_NO_DEVICES=1
export HOME="${HOME:-/tmp}"
mkdir -p "$ART" "$RUN"

# ---------------------------------------------------------------- boot
dbus-run-session -- "$HERE/smoke-inner.sh" "$ROOT" "$ART" "$RUN"
INNER_RC=$?

if [ "$INNER_RC" -ne 0 ]; then
    fail "inner harness (see $RUN/galaxy.log)"
    echo "--- last 30 lines of the shell log ---"
    tail -30 "$RUN/galaxy.log" 2>/dev/null || true
fi

if [ "$FAILURES" -eq 0 ] && [ "$INNER_RC" -eq 0 ]; then
    pass "smoke test complete"
    rm -rf "$RUN"
    exit 0
fi
echo "$FAILURES failure(s); runtime kept at $RUN"
exit 1
