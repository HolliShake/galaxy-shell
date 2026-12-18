#!/usr/bin/env bash
# stabilize.sh — the automated end-to-end stabilization suite (Tests/).
#
# TODO section 11: "require 100% of its checks to pass with zero
# failures before completion: verify pasystray and nm-applet popovers
# actually appear and are GTK-rendered with the configured GTK theme
# (not shell-drawn), including logout/login cycles and simulated
# clicks on every tray item; stress-test tiling, Compiz-like
# animations, and polkit; and repeatedly lock and unlock the desktop."
#
# Phases (each prints OK/FAILED lines; any failure fails the run):
#   A. the REAL applets under the shell: nm-applet against a mock
#      NetworkManager on a private system bus (Tests/mock-networkmanager.c),
#      the REAL pasystray supervised by the shell — both dock, a click
#      is delivered to every tray item, and a menu-bearing item's
#      popover must be GTK-rendered by the native helper WITH the
#      configured GTK theme in its environment and a menu window
#      owned by the helper's pid ("not shell-drawn", machine-checked).
#      The popover ownership slot is asserted both ways (no second
#      helper while a menu is up; a fresh one after it is gone).
#   B. logout/login cycles: five full shell lifecycles in one session —
#      each must boot green (WM up, applets re-docked) and end cleanly
#      through galaxyctl logout.
#   C. tiling + animation stress: six clients, snap storms, tiling
#      toggles, genie minimize/restore cycles, alt-tab and workspace
#      churn — the shell must survive and keep sane geometry.
#   D. polkit: the full authentication-agent suite, hammered 3x.
#   E. the production stress suite: 20 lock/unlock cycles with a wrong
#      password in between (grabs, focus, surfaces), SNI registration
#      flood, SIGHUP config-reload burst, notification storm.
#
# Usage: make stabilize  (or bash Tests/stabilize.sh).
# Artifacts: Tests/artifacts-stabilize/.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
ART="$HERE/artifacts-stabilize"
mkdir -p "$ART"
rm -rf "$ART"/*

FAILURES=0
ok()  { echo "$1: OK ($2)"; }
bad() { echo "$1: FAILED ($2)"; FAILURES=$((FAILURES + 1)); }

# The local dependency root (applet/GTK libraries, real nm-applet and
# pasystray binaries, X11 utilities) from the stabilization campaign;
# harmless when absent.  The deps libraries must reach ONLY the applet
# binaries: a global LD_LIBRARY_PATH would also load them into the
# shell and — worse — into the spawned galaxy-sni-menu GTK helper
# (built against the system GTK), which crashes on the version
# mismatch.  PATH wrappers hand the applets their lib path instead.
DEPSROOT=/home/z/my-project/deps/root
# Sandbox notes (the no-root dependency tree from the stabilization
# campaign): Debian's pasystray hardcodes /usr/share/pasystray for its
# glade file, which we cannot write without root — a byte-length
# patched copy (deps/root/usr/bin/pasystray-patched, glade redirected
# to /tmp/galaxy-pasystra, built by scripts/setup-deps.sh) takes its
# place; nm-applet aborts without its compiled gsettings schema, so
# its wrapper points GSETTINGS_SCHEMA_DIR at the copy under deps.
if [ -d "$DEPSROOT" ]; then
    mkdir -p "$ART/bin" /tmp/galaxy-pasystra
    if [ -x "$DEPSROOT/usr/bin/pasystray-patched" ]; then
        cp "$DEPSROOT/usr/share/pasystray/pasystray.gtk3.glade" \
           /tmp/galaxy-pasystra/pasystray.gtk3.glade 2>/dev/null || true
    fi
    for app in nm-applet pasystray xdotool xwininfo xprop; do
        real="$DEPSROOT/usr/bin/$app"
        [ "$app" = pasystray ] && [ -x "$DEPSROOT/usr/libexec-galaxy/pasystray" ] \
            && real="$DEPSROOT/usr/libexec-galaxy/pasystray"
        [ -x "$real" ] || continue
        extra=""
        [ "$app" = nm-applet ] && [ -d /home/z/my-project/deps/gschemas ] \
            && extra='export GSETTINGS_SCHEMA_DIR="/home/z/my-project/deps/gschemas"'
        printf '#!/usr/bin/env bash\nexport LD_LIBRARY_PATH="%s/usr/lib/x86_64-linux-gnu"\n%s\nexec -a %s "%s" "$@"\n' \
            "$DEPSROOT" "$extra" "$app" "$real" > "$ART/bin/$app"
        chmod +x "$ART/bin/$app"
    done
    export PATH="$ART/bin:$DEPSROOT/usr/bin:$PATH"
fi

XSHOT() { DISPLAY="$1" timeout 5 "$ROOT/Tools/xshot" "$2" >/dev/null 2>&1; }

# ======================================================================
# Phases A + B — inside one dbus-run-session (session bus + mock NM)
# ======================================================================
echo "== stabilize: setup (Xvfb + mock NetworkManager system bus) =="
A_ID=":92"
ASOCK="$ART/mock-system-bus.sock"

rm -f "$ASOCK"
python3 - "$ASOCK" >"$ART/mock-bus.conf" <<'PYCONF'
import sys
print("""<!DOCTYPE busconfig PUBLIC "-//freedesktop.org//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/bus/spec/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <auth>EXTERNAL</auth>
  <listen>unix:path=%s</listen>
  <policy context="default">
    <allow send_destination="*"/>
    <allow receive_sender="*"/>
    <allow own="*"/>
  </policy>
</busconfig>""" % sys.argv[1])
PYCONF
dbus-daemon --config-file="$ART/mock-bus.conf" --nopidfile --nofork \
    >"$ART/mock-bus-daemon.log" 2>&1 &
ABUS_PID=$!
sleep 0.5

DBUS_SYSTEM_BUS_ADDRESS="unix:path=$ASOCK" \
    "$ROOT/Tools/mock-networkmanager" >"$ART/mock-networkmanager.log" 2>&1 &
ANM_PID=$!
sleep 0.5

pkill -f "Xvfb $A_ID" 2>/dev/null; sleep 0.3
Xvfb "$A_ID" -screen 0 1280x800x24 -nolisten tcp -noreset \
    >"$ART/xvfb-a.log" 2>&1 &
AXVFB_PID=$!
for _ in $(seq 1 50); do
    XSHOT "$A_ID" "$ART/.probe.ppm" && break
    sleep 0.1
done

ART="$ART" A_ID="$A_ID" ASOCK="$ASOCK" ROOT="$ROOT" \
    dbus-run-session -- bash "$HERE/stabilize-inner.sh" \
    2>&1 | tee "$ART/phase-ab.log"
ABFAIL=$(cat "$ART/.phase-ab.failures" 2>/dev/null || echo "?")
if [ "$ABFAIL" != "0" ]; then
    FAILURES=$((FAILURES + 1))
    echo "stabilize: phases A+B FAILED ($ABFAIL failure(s))" >&2
fi

kill "$ANM_PID" "$ABUS_PID" "$AXVFB_PID" 2>/dev/null
pkill -f "Xvfb $A_ID" 2>/dev/null

# ======================================================================
# Phase C — tiling and animation stress
# ======================================================================
echo ""
echo "== stabilize: C: tiling + animation stress =="
C_ID=":93"
pkill -f "Xvfb $C_ID" 2>/dev/null; sleep 0.3
Xvfb "$C_ID" -screen 0 1280x800x24 -nolisten tcp \
    >"$ART/xvfb-c.log" 2>&1 &
CXVFB_PID=$!
for _ in $(seq 1 50); do
    XSHOT "$C_ID" "$ART/.probe.ppm" && break
    sleep 0.1
done
GALAXY_ALLOW_SOFTWARE_GL=1 DISPLAY="$C_ID" "$ROOT/galaxy" \
    >"$ART/galaxy-c.log" 2>&1 &
CGAL_PID=$!
CBOOT=0
for _ in $(seq 1 200); do
    if DISPLAY="$C_ID" xprop -root _NET_SUPPORTING_WM_CHECK 2>/dev/null |
            grep -q "window id"; then
        CBOOT=1
        break
    fi
    sleep 0.15
done
sleep 1.5
if [ "$CBOOT" = 1 ]; then
    ok "C shell up" "the shell is the WM on $C_ID"
else
    bad "C shell up" "the shell never claimed the WM role"
fi

# six clients: galaxy-test's default (no-argument) mode IS the sample
# client — each process maps three windows with _NET_WM_ICONs and loops
for i in 1 2; do
    DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" >>"$ART/galaxy-c.log" 2>&1 &
done
sleep 4
CLIENTS=$(DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --state |
          sed -n 's/^clients: //p')
if [ "${CLIENTS:-0}" -ge 6 ]; then
    ok "client storm" "$CLIENTS windows managed + tiled"
else
    bad "client storm" "only ${CLIENTS:-0} of 6 windows managed"
fi

# snap storm: every arrow snap + quarter combos on the focused window
for key in super+left super+right super+up super+down super+shift+left \
           super+shift+right super+ctrl+left super+ctrl+down; do
    DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --key "$key" >/dev/null 2>&1
    sleep 0.15
done
GEO=$(DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --active-geometry)
if [ -n "$GEO" ]; then
    ok "snap storm" "survived 8 snaps; active frame at $GEO"
else
    bad "snap storm" "no active geometry after the snaps"
fi

# tiling toggles + workspace churn + alt-tab
for i in 1 2 3 4 5; do
    DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --key super+t >/dev/null 2>&1
    DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --ws $((i % 2)) >/dev/null 2>&1
    DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --key super+tab >/dev/null 2>&1
    sleep 0.25
done
DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --ws 0 >/dev/null 2>&1
sleep 0.5

# genie animation cycles: minimize (super+i) + restore through the dock
GENIE_OK=0
for i in $(seq 1 8); do
    DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --key super+i >/dev/null 2>&1
    sleep 0.6
    # restore: click the first taskbar button
    TG=$(DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --taskbar-geometry \
         2>/dev/null | head -1)
    if [ -n "$TG" ]; then
        TX=$(echo "$TG" | cut -d' ' -f1)
        TY=$(echo "$TG" | cut -d' ' -f2)
        DISPLAY="$C_ID" "$ROOT/Tools/galaxy-test" --click-taskbar \
            "$((TX + 30))" "$((TY + 30))" >/dev/null 2>&1
    fi
    sleep 0.6
    kill -0 "$CGAL_PID" 2>/dev/null && GENIE_OK=$((GENIE_OK + 1))
done
if [ "$GENIE_OK" -eq 8 ]; then
    ok "genie cycles" "8 minimize/restore warps survived"
else
    bad "genie cycles" "only $GENIE_OK/8 warps survived"
fi

if kill -0 "$CGAL_PID" 2>/dev/null; then
    ok "animation survivor" "the shell stands after the churn"
else
    bad "animation survivor" "the shell died during the churn"
fi
pkill -f "galaxy-test" 2>/dev/null
kill "$CGAL_PID" "$CXVFB_PID" 2>/dev/null

# ======================================================================
# Phase D — polkit hammer
# ======================================================================
echo ""
echo "== stabilize: D: polkit stress =="
POLKIT_OK=0
for run in 1 2 3; do
    if bash "$HERE/polkit-test.sh" >>"$ART/polkit-$run.log" 2>&1; then
        POLKIT_OK=$((POLKIT_OK + 1))
    else
        tail -3 "$ART/polkit-$run.log" | sed 's/^/  /'
    fi
    pkill -f "Xvfb :9" 2>/dev/null; sleep 0.5
done
if [ "$POLKIT_OK" -eq 3 ]; then
    ok "polkit hammer" "3x the full agent suite (register/reject/grant/cancel/escape)"
else
    bad "polkit hammer" "only $POLKIT_OK/3 polkit runs passed"
fi

# ======================================================================
# Phase E — the production stress suite (lock/unlock storm + floods)
# ======================================================================
echo ""
echo "== stabilize: E: lock/unlock + flood stress =="
if GALAXY_ALLOW_SOFTWARE_GL=1 dbus-run-session -- \
        bash "$HERE/stress.sh" >"$ART/stress.log" 2>&1; then
    ok "stress suite" "20 lock/unlock cycles, SNI flood, reload burst, notifications"
else
    bad "stress suite" "the stress suite failed (see artifacts-stabilize/stress.log)"
fi
grep -E "OK \(|FAILED" "$ART/stress.log" | sed 's/^/  /'

# ---------------------------------------------------------------- done
pkill -f "Xvfb :9" 2>/dev/null
if [ "$FAILURES" -ne 0 ]; then
    echo ""
    echo "stabilize: FAILED ($FAILURES phase failure(s) — 100% NOT reached)"
    exit 1
fi
echo ""
echo "stabilize: OK (100% — real-applet popovers GTK-rendered with the"
echo "  configured theme, every tray item clicked, 5 logout/login cycles,"
echo "  tiling/animation stress, polkit hammer, 20 lock/unlock cycles)"
exit 0
