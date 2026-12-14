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

GALAXY_ALLOW_SOFTWARE_GL=1 \
DBUS_SYSTEM_BUS_ADDRESS="unix:path=$MOCKSOCK" \
GALAXY_LOCK_HELPER="$ART/lock-check" \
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
"$TEST" --type sesame >/dev/null 2>&1
"$TEST" --enter >/dev/null 2>&1
sleep 0.5

# the suspend action goes through logind over D-Bus
"$CTL" suspend >/dev/null 2>&1
sleep 0.8
if grep -q "login1: Suspend called" "$ART/mockbus.log"; then
    ok "logind suspend" "the D-Bus Suspend call reached login1"
else
    bad "logind suspend" "no Suspend in the mock log"
fi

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

kill "$GALAXY_PID" "$MONITOR_PID" 2>/dev/null
wait "$GALAXY_PID" 2>/dev/null
exit 0
