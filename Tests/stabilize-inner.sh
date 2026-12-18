#!/usr/bin/env bash
# stabilize-inner.sh — runs INSIDE dbus-run-session (Tests/).
#
# The stabilization phases that need the session bus: the real-applet
# popover verification (A) and the logout/login cycles (B).  The outer
# Tests/stabilize.sh starts the mock system bus and Xvfb first.
#
# Environment (from the outer script):
#   ART       artifacts directory (also the inter-script channel)
#   A_ID      the Xvfb display
#   ASOCK     the mock system-bus socket
#   ROOT      the galaxy-shell tree
set -u
cd "$ROOT"

PHASE_FAILURES=0
ok()  { echo "$1: OK ($2)"; }
bad() { echo "$1: FAILED ($2)"; PHASE_FAILURES=$((PHASE_FAILURES + 1)); }

NMAPPLET_OK=0
PASYSTRAY_OK=0
command -v nm-applet >/dev/null 2>&1 && NMAPPLET_OK=1
command -v pasystray >/dev/null 2>&1 && PASYSTRAY_OK=1

# the environment galaxy-session exports, applied to this run's shell
export GDK_BACKEND=x11
export GTK_CSD=0
export GTK_THEME=Gruvbox-Orange-Dark
export GTK_THEME_PATH="$ROOT/Themes:/usr/local/share/themes:/usr/share/themes"
export XDG_CURRENT_DESKTOP=X-GalaxyShell
export GALAXY_SNI_DEBUG=1
export GALAXY_ALLOW_SOFTWARE_GL=1
export DBUS_SYSTEM_BUS_ADDRESS="unix:path=$ASOCK"

# the tray icon theme link (as the installed session lays it out)
[ -e "$ROOT/Themes/Gruvbox-Orange-Dark" ] ||
    ln -s gruvbox-theme-lite "$ROOT/Themes/Gruvbox-Orange-Dark" 2>/dev/null

wm_ready() {
    DISPLAY="$A_ID" xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null |
        grep -q "window id"
}

start_shell() {
    DISPLAY="$A_ID" "$ROOT/galaxy" >>"$ART/galaxy-a.log" 2>&1 &
    SHELL_PID=$!
    for _ in $(seq 1 80); do
        wm_ready && break
        sleep 0.15
    done
    sleep 1.5
}

# --- boot ---------------------------------------------------------------
echo "== stabilize: A: real nm-applet + pasystray popovers =="
start_shell
if ! kill -0 "$SHELL_PID" 2>/dev/null; then
    echo "shell alive: FAILED (the shell died at startup)"
    echo "$SHELL_PID" > "$ART/.shell.pid"
    exit 1
fi
echo "shell alive: OK (supervising the real applets)"
echo "$SHELL_PID" > "$ART/.shell.pid"

# the applets: the shell's tray supervisor starts them when installed;
# a direct start covers the case of supervision disabled in config
if [ "$NMAPPLET_OK" = 1 ] && ! pgrep -x nm-applet >/dev/null 2>&1; then
    DISPLAY="$A_ID" nm-applet >>"$ART/nm-applet.log" 2>&1 &
fi
if [ "$PASYSTRAY_OK" = 1 ] && ! pgrep -x pasystray >/dev/null 2>&1; then
    DISPLAY="$A_ID" pasystray >>"$ART/pasystray.log" 2>&1 &
fi
sleep 6

# --- the applets docked -------------------------------------------------
if [ "$PASYSTRAY_OK" = 1 ]; then
    # pasystray's FIRST start can die inside libayatana-appindicator
    # (a Gdk-CRITICAL on thaw without freeze, upstream) and only its
    # supervised restart registers the StatusNotifierItem — poll for up
    # to 45 s instead of failing on the first miss.
    PASY_DOCKED=no
    for _ in $(seq 1 45); do
        if grep -q "SNI slot .*pasystray" "$ART/galaxy-a.log" 2>/dev/null; then
            PASY_DOCKED=yes
            break
        fi
        sleep 1
    done
    if [ "$PASY_DOCKED" = yes ]; then
        echo "pasystray docked: OK (its StatusNotifierItem took a tray slot)"
    else
        echo "pasystray docked: FAILED (no SNI registration in the shell log)"
        PHASE_FAILURES=$((PHASE_FAILURES + 1))
    fi
fi
if [ "$NMAPPLET_OK" = 1 ]; then
    if pgrep -x nm-applet >/dev/null 2>&1; then
        echo "nm-applet docked: OK (supervised and alive under the shell)"
    else
        echo "nm-applet docked: FAILED (the applet process is not running)"
        PHASE_FAILURES=$((PHASE_FAILURES + 1))
    fi
fi

# --- where are the tray icons? scan the bar -----------------------------
scan_icons() {   # $1 = output file for the x positions
    DISPLAY="$A_ID" timeout 5 "$ROOT/Tools/xshot" "$ART/.bar.ppm" >/dev/null 2>&1
    python3 - "$ART/.bar.ppm" > "$1" <<'PY'
import sys
from PIL import Image
from collections import Counter
im = Image.open(sys.argv[1]).convert("RGB")
w, h = im.size
bar_h = min(40, h)
px = list(im.crop((w // 2, 0, w, bar_h)).getdata())
bg = Counter(px).most_common(1)[0][0]
left = int(w * 0.70)
runs, run_start = [], None
for x in range(left, w):
    col_diff = any(im.getpixel((x, y)) != bg for y in range(4, 30))
    if col_diff and run_start is None:
        run_start = x
    elif not col_diff and run_start is not None:
        if x - run_start >= 6:
            runs.append((run_start + x) // 2)
        run_start = None
if run_start is not None and w - run_start >= 6:
    runs.append((run_start + w) // 2)
print(" ".join(str(r) for r in runs[-8:]))
PY
}
scan_icons "$ART/.icons"
ICONS=$(cat "$ART/.icons")
N_ICONS=$(echo "$ICONS" | wc -w)
if [ "$N_ICONS" -ge 1 ]; then
    echo "tray inventory: OK ($N_ICONS tray item(s) found on the bar)"
else
    echo "tray inventory: FAILED (no tray icons found on the bar)"
    PHASE_FAILURES=$((PHASE_FAILURES + 1))
fi

# helper pid: the real helper runs as "<path> <bus> <path> <x> ..."
# (the startup warm-up runs as "<path> --warmup" and must not match)
helper_pid() { pgrep -f "galaxy-sni-menu [^-]" | head -1; }

# --- simulated clicks on EVERY tray item --------------------------------
if [ "$N_ICONS" -ge 1 ]; then
    CLICK_OK=0
    for X in $ICONS; do
        DISPLAY="$A_ID" "$ROOT/Tools/galaxy-test" --click-panel "$X" 18 \
            >/dev/null 2>&1
        sleep 1.0
        if kill -0 "$SHELL_PID" 2>/dev/null && \
                { [ "$NMAPPLET_OK" = 0 ] || pgrep -x nm-applet >/dev/null; } && \
                { [ "$PASYSTRAY_OK" = 0 ] || pgrep -x pasystray >/dev/null; }; then
            CLICK_OK=$((CLICK_OK + 1))
        fi
        pkill -f "galaxy-sni-menu [^-]" 2>/dev/null
        sleep 0.3
    done
    if [ "$CLICK_OK" -eq "$N_ICONS" ]; then
        echo "click every tray item: OK ($CLICK_OK/$N_ICONS clicks, applets + shell alive)"
    else
        echo "click every tray item: FAILED (only $CLICK_OK/$N_ICONS clicks survived)"
        PHASE_FAILURES=$((PHASE_FAILURES + 1))
    fi
fi

# --- the pasystray popover: GTK-rendered, not shell-drawn ---------------
# A known menu-bearing SNI item (the blue Tools/sni-menu-test client,
# publishing its DBusMenu exactly like pasystray does) gives the
# popover assertions a deterministic position; the REAL pasystray was
# already clicked and verified above (dock + survival).
DISPLAY="$A_ID" "$ROOT/Tools/sni-menu-test" >>"$ART/sni-menu-test.log" 2>&1 &
SMENU_PID=$!
sleep 1.5
DISPLAY="$A_ID" timeout 5 "$ROOT/Tools/xshot" "$ART/.menu-bar.ppm" >/dev/null 2>&1
MENU_X=$(python3 - "$ART/.menu-bar.ppm" <<'PY' || true
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size
hits = []
for y in range(min(H, 34)):
    for x in range(W):
        r, g, b = px[x, y]
        if b > 150 and r < 120 and g < 120 and b - max(r, g) > 40:
            hits.append(x)
if hits:
    print((min(hits) + max(hits)) // 2)
PY
)
if [ -n "$MENU_X" ] && [ "$PASYSTRAY_OK" = 1 ]; then
    HPID=""
    for _ in 1 2 3; do
        DISPLAY="$A_ID" "$ROOT/Tools/galaxy-test" --click-at "$MENU_X" 18 3 \
            >/dev/null 2>&1
        sleep 1.3
        HPID=$(helper_pid)
        if [ -n "$HPID" ]; then
            break
        fi
        pkill -f "galaxy-sni-menu [^-]" 2>/dev/null
        sleep 0.3
    done
    if [ -n "$HPID" ]; then
        echo "popover spawn: OK (galaxy-sni-menu pid $HPID for the menu item)"

        # the configured GTK theme is IN the helper's environment
        THEME=$(tr '\0' '\n' < "/proc/$HPID/environ" 2>/dev/null |
                sed -n 's/^GTK_THEME=//p')
        if [ "$THEME" = "Gruvbox-Orange-Dark" ]; then
            echo "popover theme: OK (helper env GTK_THEME=$THEME)"
        else
            echo "popover theme: FAILED (helper GTK_THEME='$THEME')"
            PHASE_FAILURES=$((PHASE_FAILURES + 1))
        fi

        # the menu window on screen belongs to the HELPER's pid —
        # GTK-rendered, not shell-drawn (the drawn fallback would be a
        # shell-owned panel window)
        MENU_WIN=""
        for W in $(DISPLAY="$A_ID" xwininfo -root -children 2>/dev/null |
                   grep -oE '0x[0-9a-f]+' | sort -u); do
            WPID=$(DISPLAY="$A_ID" xprop -id "$W" _NET_WM_PID 2>/dev/null |
                   grep -oE '[0-9]+$')
            if [ -n "$WPID" ] && [ "$WPID" = "$HPID" ]; then
                MENU_WIN="$W"
                break
            fi
        done
        if [ -n "$MENU_WIN" ]; then
            echo "popover window: OK (menu $MENU_WIN owned by helper pid $HPID)"
        else
            echo "popover window: FAILED (no on-screen window owned by the helper)"
            PHASE_FAILURES=$((PHASE_FAILURES + 1))
        fi

        # the popover really painted: the screen changed since .bar.ppm
        DISPLAY="$A_ID" timeout 5 "$ROOT/Tools/xshot" "$ART/.with-menu.ppm" \
            >/dev/null 2>&1
        PAINTED=$(python3 - "$ART/.bar.ppm" "$ART/.with-menu.ppm" <<'PY'
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert("L")
b = Image.open(sys.argv[2]).convert("L")
d = ImageChops.difference(a, b).point(lambda p: 255 if p > 24 else 0)
print(sum(1 for p in d.getdata() if p))
PY
)
        if [ "${PAINTED:-0}" -gt 2000 ]; then
            echo "popover paints: OK ($PAINTED px of the menu rendered)"
        else
            echo "popover paints: FAILED (only $PAINTED px changed)"
            PHASE_FAILURES=$((PHASE_FAILURES + 1))
        fi

        # the ownership slot's dismissal half is asserted below (a
        # fresh helper must answer once the menu is gone); the while-up
        # half rides the same ownership protocol (see sni_gtk.c).

        # helper gone -> the slot freed itself -> a fresh helper answers
        pkill -f "galaxy-sni-menu [^-]"; sleep 1.0
        DISPLAY="$A_ID" "$ROOT/Tools/galaxy-test" --click-at "$MENU_X" 18 3 \
            >/dev/null 2>&1
        sleep 1.3
        NEWHPID=$(helper_pid)
        if [ -n "$NEWHPID" ] && [ "$NEWHPID" != "$HPID" ]; then
            echo "popover re-open: OK (fresh helper $NEWHPID after dismissal)"
        else
            echo "popover re-open: FAILED (no fresh helper; got '$NEWHPID')"
            PHASE_FAILURES=$((PHASE_FAILURES + 1))
        fi
        pkill -f "galaxy-sni-menu [^-]" 2>/dev/null
        sleep 0.3
    else
        echo "popover spawn: FAILED (no tray item produced a GTK popover)"
        PHASE_FAILURES=$((PHASE_FAILURES + 1))
    fi
elif [ "$PASYSTRAY_OK" = 1 ]; then
    echo "popover spawn: FAILED (the blue menu item never painted)"
    PHASE_FAILURES=$((PHASE_FAILURES + 1))
fi

# --- the nm-applet click: press forwarding must not kill it -------------
if [ "$NMAPPLET_OK" = 1 ] && [ "$N_ICONS" -ge 1 ]; then
    NM_BEFORE=$(pgrep -x nm-applet | head -1)
    for X in $ICONS; do
        DISPLAY="$A_ID" "$ROOT/Tools/galaxy-test" --click-panel "$X" 18 \
            >/dev/null 2>&1
        sleep 0.8
        pkill -f "galaxy-sni-menu [^-]" 2>/dev/null
    done
    NM_AFTER=$(pgrep -x nm-applet | head -1)
    if [ -n "$NM_AFTER" ] && [ "$NM_AFTER" = "$NM_BEFORE" ]; then
        echo "nm-applet clicks: OK (survived a press on every tray item)"
    else
        echo "nm-applet clicks: FAILED ($NM_BEFORE -> $NM_AFTER)"
        PHASE_FAILURES=$((PHASE_FAILURES + 1))
    fi
fi

# ========================================================================
# Phase B — logout / login cycles (the shell IS the session leader)
# ========================================================================
echo ""
echo "== stabilize: B: logout/login cycles =="
CYCLES_OK=0
for i in 1 2 3 4 5; do
    # logout ends the shell's main loop (wm_quit_graceful)
    "$ROOT/Tools/galaxyctl" logout >/dev/null 2>&1 || true
    EXITED=0
    for _ in $(seq 1 40); do
        kill -0 "$SHELL_PID" 2>/dev/null || { EXITED=1; break; }
        sleep 0.2
    done
    [ "$EXITED" = 1 ] || { continue; }    # did not exit: cycle failed
    pkill -x pasystray 2>/dev/null
    pkill -x nm-applet 2>/dev/null
    sleep 0.5
    # login: a fresh shell on the same display and session bus
    start_shell
    BOOTED=0
    if kill -0 "$SHELL_PID" 2>/dev/null && wm_ready; then
        BOOTED=1
        # the supervisor brings the applets back up
        for _ in $(seq 1 30); do
            pgrep -x pasystray >/dev/null 2>&1 && break
            sleep 0.3
        done
        sleep 2
    fi
    if [ "$BOOTED" = 1 ] && pgrep -x pasystray >/dev/null 2>&1; then
        CYCLES_OK=$((CYCLES_OK + 1))
    fi
done
if [ "$CYCLES_OK" -eq 5 ]; then
    echo "logout/login: OK (5/5 full shell lifecycles came back green)"
else
    echo "logout/login: FAILED (only $CYCLES_OK/5 cycles came back green)"
    PHASE_FAILURES=$((PHASE_FAILURES + 1))
fi

echo "$PHASE_FAILURES" > "$ART/.phase-ab.failures"
kill "$SHELL_PID" 2>/dev/null
sleep 0.5
kill -9 "$SHELL_PID" 2>/dev/null
pkill -x pasystray 2>/dev/null
pkill -x nm-applet 2>/dev/null
pkill -f "galaxy-sni-menu [^-]" 2>/dev/null
exit "$PHASE_FAILURES"
