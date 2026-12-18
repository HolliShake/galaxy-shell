#!/usr/bin/env bash
# session-run.sh — runs INSIDE dbus-run-session (env: ART, HERE,
# SESS_ID, MOCKSOCK).  Drives the mock logind/UPower services and the
# shell, asserting the section-4 behaviors end to end.
set -u
export DISPLAY="$SESS_ID"
GALAXY="$HERE/../galaxy"
CTL="$HERE/../Tools/galaxyctl"
TEST="$HERE/../Tools/galaxy-test"

dbus-monitor --session \
    "type='signal',interface='org.galaxyshell.Control'" \
    >"$ART/.control-monitor.log" 2>&1 &
MONITOR_PID=$!

# The native-GTK popover helper stand-in: records the argv the shell
# hands it (bus name, DBusMenu path, popup x/y), writes the readiness
# byte on fd 3 (the real Tools/galaxy-sni-menu contract: one byte once
# its GtkMenu is mapped; the shell falls back to its own drawn menu
# when the byte never comes) and exits — the stub for
# Tools/galaxy-sni-menu, which a pasystray/nm-applet menu is
# delegated to when it is installed (see Applets/sni_gtk.c).
cat >"$ART/fake-gtk-menu" <<'FAKE_GTK_MENU'
#!/usr/bin/env bash
if [[ "$GDK_BACKEND" != x11 || -n "${WAYLAND_DISPLAY:-}" ]]; then
    exit 91
fi
printf '%s\n' "$*" >"$GALAXY_TEST_GTK_MENU_ARGS"
if [[ -e "$GALAXY_TEST_GTK_MENU_FAIL_FILE" ]]; then
    printf 'GetLayout failed: controlled test failure\n' >&2
    exit 1
fi
printf 'R' >&3
exit 0
FAKE_GTK_MENU
chmod +x "$ART/fake-gtk-menu"
rm -f "$ART/.gtk-menu-args"

GALAXY_ALLOW_SOFTWARE_GL=1 \
DBUS_SYSTEM_BUS_ADDRESS="unix:path=$MOCKSOCK" \
GALAXY_LOCK_HELPER="$ART/lock-check" \
GALAXY_SNI_GTK_HELPER="$ART/fake-gtk-menu" \
GALAXY_TEST_GTK_MENU_ARGS="$ART/.gtk-menu-args" \
GALAXY_TEST_GTK_MENU_FAIL_FILE="$ART/.gtk-menu-fail" \
GDK_BACKEND=wayland \
WAYLAND_DISPLAY=wayland-test \
XDG_SESSION_ID="c1" \
    "$GALAXY" >"$ART/galaxy-session.log" 2>&1 &
GALAXY_PID=$!
sleep 4

ok() { echo "$1: OK ($2)"; }
bad() { echo "$1: FAILED ($2)"; }

# logind + UPower connected?
if grep -q "logind session control enabled" "$ART/galaxy-session.log" &&
        grep -q "UPower battery feed enabled" "$ART/galaxy-session.log"; then
    ok "logind+upower" "system-bus services connected"
else
    bad "logind+upower" "no connection to the mock services"
fi

# UPower battery state in the shell state string
STATE=$("$CTL" state 2>/dev/null)
if printf '%s' "$STATE" | grep -q "battery charging 55%"; then
    ok "upower state" "55% charging through D-Bus"
else
    bad "upower state" "got: $STATE"
fi

# a PropertiesChanged push updates the applet's numbers
printf 'batt 80 0\n' >&3
sleep 0.8
STATE=$("$CTL" state 2>/dev/null)
if printf '%s' "$STATE" | grep -q "battery discharging 80%"; then
    ok "upower push" "PropertiesChanged -> 80% discharging"
else
    bad "upower push" "got: $STATE"
fi

# lock through Control.Lock; a wrong password must stay locked
"$CTL" lock >/dev/null 2>&1
sleep 0.5
STATE=$("$CTL" state 2>/dev/null)
if printf '%s' "$STATE" | grep -q "locked yes"; then
    :
else
    bad "lock" "Control.Lock did not lock ($STATE)"
fi
"$TEST" --type wrongpass >/dev/null 2>&1
"$TEST" --enter >/dev/null 2>&1
sleep 0.6
STATE=$("$CTL" state 2>/dev/null)
if printf '%s' "$STATE" | grep -q "locked yes"; then
    ok "lock + reject" "locked, wrong password rejected"
else
    bad "lock + reject" "wrong password unlocked ($STATE)"
fi

# the right password unlocks
"$TEST" --type sesame >/dev/null 2>&1
"$TEST" --enter >/dev/null 2>&1
sleep 0.6
STATE=$("$CTL" state 2>/dev/null)
if printf '%s' "$STATE" | grep -q "locked no"; then
    ok "lock + accept" "the helper accepted the password"
else
    bad "lock + accept" "still locked ($STATE)"
fi

# PrepareForSleep locks the screen (lock-on-suspend)
printf 'sleep\n' >&3
sleep 0.8
STATE=$("$CTL" state 2>/dev/null)
if printf '%s' "$STATE" | grep -q "locked yes"; then
    ok "lock on suspend" "PrepareForSleep locked the screen"
else
    bad "lock on suspend" "$STATE"
fi

# waking up must keep the session locked (PrepareForSleep(false)
# re-asserts the surface instead of unlocking it)
printf 'wake\n' >&3
sleep 0.8
STATE=$("$CTL" state 2>/dev/null)
if printf '%s' "$STATE" | grep -q "locked yes"; then
    ok "lock through wake" "still locked after PrepareForSleep(false)"
else
    bad "lock through wake" "the wake unlocked the session ($STATE)"
fi

# ... and the delay inhibitor is armed again for the next suspend:
# one Inhibit at startup plus one after the wake
INHIBITS=$(grep -c "login1: Inhibit" "$ART/mockbus.log")
if [ "$INHIBITS" -ge 2 ]; then
    ok "inhibitor re-armed" "Inhibit re-taken on the wake side"
else
    bad "inhibitor re-armed" "only $INHIBITS Inhibit call(s) in the log"
fi
"$TEST" --type sesame >/dev/null 2>&1
"$TEST" --enter >/dev/null 2>&1
sleep 0.5

# --- the native-GTK popover delegate ---------------------------------
# A menu-bearing SNI item (the same kind pasystray/nm-applet are)
# publishes a DBusMenu and has no Activate method.  With the GTK helper
# resolved (the stub above), one click on its tray icon must SPAWN the
# helper with the item's bus name and menu object path — and fetch no
# layout itself (that is the helper's job now, so the menu carries the
# GTK theme instead of the shell's own drawing).
"$HERE/../Tools/sni-menu-test" 12 >"$ART/sni-menu-gtk.log" 2>&1 &
SNI_GTK_PID=$!
sleep 1.5                                 # register + property round trip
MENU_X=""
if DISPLAY="$DISPLAY" "$HERE/../Tools/xshot" "$ART/.gtk-before.ppm"; then
    MENU_X=$(python3 - "$ART/.gtk-before.ppm" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size
hits = []
for y in range(min(H, 40)):
    for x in range(W // 2, W):
        r, g, b = px[x, y]
        if abs(r - 30) < 25 and abs(g - 60) < 25 and abs(b - 255) < 25:
            hits.append(x)
if hits:
    print((min(hits) + max(hits)) // 2)
PY
)
fi
if [ -n "${MENU_X:-}" ]; then
    DISPLAY="$DISPLAY" "$TEST" --click-at "$MENU_X" 18
    sleep 0.5
    GTK_ARGS="$(cat "$ART/.gtk-menu-args" 2>/dev/null || true)"
    if printf '%s' "$GTK_ARGS" | grep -q 'StatusNotifierItem-' &&
            printf '%s' "$GTK_ARGS" | grep -q '/MenuBar' &&
            printf '%s' "$GTK_ARGS" | grep -Eq '[0-9]+ [0-9]+ [13] [0-9]+$'; then
        ok "gtk popover" "helper spawned with the item's bus name and menu path"
    else
        bad "gtk popover" "the helper got: '$GTK_ARGS'"
    fi
    if grep -q '^LAYOUT\|^ABOUT' "$ART/sni-menu-gtk.log" 2>/dev/null; then
        bad "gtk popover route" "the shell fetched the layout itself"
    else
        ok "gtk popover route" "native menu not drawn while the helper owns it"
    fi

    touch "$ART/.gtk-menu-fail"
    DISPLAY="$DISPLAY" "$TEST" --click-at "$MENU_X" 18
    sleep 0.5
    if grep -Fq "helper exited before showing the menu: GetLayout failed: controlled test failure" \
            "$ART/galaxy-session.log"; then
        ok "gtk helper diagnostic" "startup failure reason reached stderr and fallback OSD"
    else
        bad "gtk helper diagnostic" "the startup failure reason was not surfaced"
    fi
    rm -f "$ART/.gtk-menu-fail"
    DISPLAY="$DISPLAY" "$TEST" --click-at 40 200 >/dev/null 2>&1
    sleep 0.2
else
    bad "gtk popover" "no blue tray icon found for the menu-bearing item"
fi
kill "$SNI_GTK_PID" 2>/dev/null
wait "$SNI_GTK_PID" 2>/dev/null
rm -f "$ART/.gtk-before.ppm"
sleep 0.5                                 # the item's slot closes

# the suspend action goes through logind over D-Bus — with the
# interactive flag TRUE (the fix: with FALSE a real logind answers
# "Interactive authentication required" and never even consults the
# shell's polkit agent)
"$CTL" suspend >/dev/null 2>&1
sleep 0.8
if grep -q "login1: Suspend called interactive=1" "$ART/mockbus.log"; then
    ok "logind suspend" "the D-Bus Suspend call reached login1, interactive=1"
else
    bad "logind suspend" "no Suspend(interactive=1) in the mock log"
fi

# --- dispatch through libdbus (the old pop_message bug) -------------
# strict mode: the mock answers every power call with the error a real
# logind+polkit give an unauthorized caller.  The shell's reply
# callback must ACTUALLY FIRE now (the old pop_message() drain
# discarded every reply, so the error never surfaced) — the failure
# text must reach the shell's log and the OSD error path.
printf 'strict\n' >&3
sleep 0.2
"$CTL" suspend >/dev/null 2>&1
sleep 0.8
if grep -q "login1: Suspend called interactive=1" "$ART/mockbus.log" && \
        grep -q "session action failed: Interactive authentication required" \
                "$ART/galaxy-session.log" && \
        grep -q "login1: Suspend called" "$ART/mockbus.log" && \
        grep -c "login1: Suspend called" "$ART/mockbus.log" | grep -q '^2$'; then
    ok "logind error surfaced" "the reply callback fired, failure text logged"
else
    bad "logind error surfaced" "no failure line in the galaxy log"
fi
printf 'strict\n' >&3                       # strict off for the rest
sleep 0.2

# event subscription: WorkspaceChanged + LockChanged signals
"$CTL" ws 2 >/dev/null 2>&1
sleep 0.8
if grep -q "WorkspaceChanged" "$ART/.control-monitor.log"; then
    ok "ipc events" "WorkspaceChanged signal emitted"
else
    bad "ipc events" "no WorkspaceChanged in the monitor"
fi
if grep -q "LockChanged" "$ART/.control-monitor.log"; then
    ok "ipc lock event" "LockChanged signal emitted"
else
    bad "ipc lock event" "no LockChanged in the monitor"
fi

# --- Logout: the orderly exit, plus a string TerminateSession -------
# The shell is the session leader, so Log out must END THE SHELL (an
# orderly main-loop exit, the same path Super+Shift+Escape uses) and,
# when an XDG_SESSION_ID is known, fire Manager.TerminateSession with
# the id AS A STRING (the old object-path call a real logind rejects
# with InvalidArgs).
"$CTL" logout >/dev/null 2>&1
sleep 1.2
if grep -q "login1: TerminateSession called with 'c1'" \
        "$ART/mockbus.log" 2>/dev/null; then
    ok "logind logout" "TerminateSession sent with the string session id"
else
    bad "logind logout" "no string TerminateSession in the mock log"
fi
if kill -0 "$GALAXY_PID" 2>/dev/null; then
    bad "logind logout exit" "the shell is still running after logout"
else
    ok "logind logout exit" "the shell left its main loop and exited"
fi

kill "$MONITOR_PID" 2>/dev/null
wait "$MONITOR_PID" 2>/dev/null
exit 0
