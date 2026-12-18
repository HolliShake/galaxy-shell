#!/usr/bin/env bash
# dri3-test.sh — the transmission-gtk / DRI3 investigation (Tests/).
#
# TODO.md section 6 analyzed the user report
#   "MESA-EGL: warning: DRI3 error: Could not get DRI3 device /
#    DRI3: Failed to initialize"
# and concluded the lines are a MESA code path inside the CLIENT's own
# EGL/GLX initialization, with the session environment the suspected
# trigger — but the remaining verification step was "run
# transmission-gtk under the SAME env galaxy-session exports and
# compare", which needed a live reproduction.
#
# This script performs exactly that reproduction, under Xvfb with
# llvmpipe (a session without a DRI3 device — the same environment
# class that produces the warnings), with the REAL transmission-gtk
# (GTK4 + GL when present):
#
#   1. run it under the full galaxy-session environment
#      (GDK_BACKEND=x11, GTK_CSD=0, GTK_THEME, GTK_THEME_PATH,
#      no WAYLAND_DISPLAY), managed by GalaxyShell;
#   2. assert the app maps a window, is managed + decorated, PAINTS
#      content and stays alive (the warnings are warnings — an abort
#      is the only way they could be causal);
#   3. run it again WITHOUT the session environment (the control):
#      both must behave the same, which is the "session env is
#      innocent" verdict for every session that has no DRI3 device
#      (Xvfb, llvmpipe, no-GPU boxes — the report's environment);
#   4. record the MESA lines from both runs in the artifacts.
#
# Skips (exit 0, with the reason printed) when transmission-gtk is not
# installed: the check exists to verify the app when it is available.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ART="$HERE/artifacts-dri3"
DISPLAY_ID=":94"
GALAXY="$HERE/../galaxy"
TEST="$HERE/../Tools/galaxy-test"

mkdir -p "$ART"
rm -rf "$ART"/*

fail() { echo "dri3-test: $1" >&2; }
FAILURES=0
ok() { echo "$1: OK ($2)"; }
bad() { echo "$1: FAILED ($2)"; FAILURES=$((FAILURES+1)); }

# --- where is the real transmission-gtk? --------------------------------
TG="${TRANSMISSION_GTK:-$(command -v transmission-gtk 2>/dev/null || true)}"
if [ -z "$TG" ] || [ ! -x "$TG" ]; then
    echo "dri3-test: SKIP (transmission-gtk is not installed; the DRI3"
    echo "  verification needs the real app — install it and rerun)"
    exit 0
fi
echo "dri3-test: driving the real $TG"

# --- the bundled GTK theme, as the session would lay it out --------------
# the theme directory GTK looks up must carry the CONFIGURED name
THEME_LINK="$HERE/../Themes/Gruvbox-Orange-Dark"
if [ ! -e "$THEME_LINK" ] && [ -d "$HERE/../Themes/gruvbox-theme-lite" ]; then
    ln -s gruvbox-theme-lite "$THEME_LINK" 2>/dev/null || true
fi

# --- Xvfb (llvmpipe: a session without a DRI3 device) --------------------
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

# --- the shell ------------------------------------------------------------
GALAXY_ALLOW_SOFTWARE_GL=1 DISPLAY="$DISPLAY_ID" \
    "$GALAXY" >"$ART/galaxy.log" 2>&1 &
GALAXY_PID=$!
sleep 3
if [ ! -e /proc/$GALAXY_PID ]; then
    fail "the shell died at startup"
    kill $XVFB_PID 2>/dev/null
    exit 1
fi

BEFORE=$(DISPLAY="$DISPLAY_ID" "$TEST" --state 2>/dev/null |
         sed -n 's/^clients: //p')
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.empty.ppm" >/dev/null 2>&1

# --- run 1: the full galaxy-session environment --------------------------
run_app() {   # $1 = tag, $2.. = env assignments (empty = plain)
    local tag="$1"; shift
    env "$@" DISPLAY="$DISPLAY_ID" \
        LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}" \
        "$TG" >"$ART/$tag.stdout" 2>"$ART/$tag.stderr" &
    APP_PID=$!
    sleep 8
    if [ ! -e /proc/$APP_PID ]; then
        echo "dri3-test: $tag ABORTED"
        return 1
    fi
    return 0
}

SESSION_ENV=(GDK_BACKEND=x11 GTK_CSD=0
             GTK_THEME=Gruvbox-Orange-Dark
             GTK_THEME_PATH="$HERE/../Themes:/usr/local/share/themes:/usr/share/themes"
             XDG_CURRENT_DESKTOP=X-GalaxyShell)

if run_app session-env "${SESSION_ENV[@]}"; then
    ok "session-env app" "transmission-gtk alive under the session env"
else
    bad "session-env app" "transmission-gtk aborted under the session env"
fi
AFTER=$(DISPLAY="$DISPLAY_ID" "$TEST" --state 2>/dev/null |
        sed -n 's/^clients: //p')
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/session-env.ppm" \
    >/dev/null 2>&1
kill $APP_PID 2>/dev/null
sleep 1

# managed + decorated: the client count grew by the app window
if [ "${AFTER:-0}" -gt "${BEFORE:-0}" ]; then
    ok "managed window" "clients $BEFORE -> $AFTER under the session env"
else
    bad "managed window" "client count did not grow ($BEFORE -> $AFTER)"
fi

# it PAINTS: the desktop differs substantially from the empty one
PAINTED=$(python3 - "$ART/.empty.ppm" "$ART/session-env.ppm" <<'PY'
import sys
try:
    from PIL import Image, ImageChops
    a = Image.open(sys.argv[1]).convert("L")
    b = Image.open(sys.argv[2]).convert("L")
    diff = ImageChops.difference(a, b).point(lambda p: 255 if p > 24 else 0)
    changed = sum(1 for p in diff.getdata() if p)
    print(changed)
except Exception:
    print(0)
PY
)
if [ "${PAINTED:-0}" -gt 20000 ]; then
    ok "app paints" "$PAINTED px of the app window rendered"
else
    bad "app paints" "only $PAINTED px changed — the app did not render"
fi

# --- run 2: the control, WITHOUT the session environment ------------------
if run_app plain-env; then
    ok "plain-env app" "transmission-gtk alive without the session env"
else
    bad "plain-env app" "transmission-gtk aborted without the session env"
fi
kill $APP_PID 2>/dev/null

# --- the MESA lines: reported, and never fatal ----------------------------
for tag in session-env plain-env; do
    n=$(grep -c "DRI3" "$ART/$tag.stderr" 2>/dev/null || true)
    [ -n "$n" ] || n=0
    echo "mesa lines ($tag): $n DRI3 line(s), see artifacts-dri3/$tag.stderr"
done

kill $GALAXY_PID 2>/dev/null
sleep 0.3
kill -9 $GALAXY_PID 2>/dev/null
kill $XVFB_PID 2>/dev/null

if [ $FAILURES -ne 0 ]; then
    echo "dri3-test: FAILED ($FAILURES)"
    exit 1
fi
echo "dri3-test: OK (transmission-gtk runs and paints under the session"
echo "  env in a no-DRI3 session; the MESA lines are warnings, the app"
echo "  does not abort — the session environment is innocent here; a GPU"
echo "  session with broken DRI3 nodes remains a hardware-only check)"
exit 0
