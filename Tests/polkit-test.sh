#!/usr/bin/env bash
# polkit-test.sh — the section-4 polkit agent end-to-end wrapper (Tests/).
#
# One Xvfb display plus a private D-Bus daemon standing in for the
# SYSTEM bus, on which Tests/mock-polkit.c owns org.freedesktop.PolicyKit1
# and registers GalaxyShell's agent; the shell, and the galaxy-test key
# driver run inside dbus-run-session — the session bus comes from
# there, the "system" bus from the mock socket.
#
# The mock's stdin (fd 3 below) drives the authority side: "start <uid>"
# calls BeginAuthentication on the agent, "cancel" calls
# CancelAuthentication.  The GALAXY_POLKIT_HELPER script below stands in
# for the setuid root polkit-agent-helper-1 (stdin: the user/cookie line
# then the password line, exit 0 only for "sesame").
#
# Asserts, in order:
#   1. the shell's log shows the polkit agent registered (and the mock
#      saw the RegisterAuthenticationAgent call),
#   2. "start" makes the dialog paint — a center-crop screenshot diff,
#   3. a wrong password keeps the dialog up (the helper exits 1) and the
#      right password closes it — the mock sees the deferred method
#      return of the granted BeginAuthentication,
#   4. "cancel" (the authority withdrawing) and Escape both close it,
#      answered with the Cancelled error the mock logs as dismissed.
# stdout "FAILED" lines fail this script.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"   # Tests/ directory
ART="$HERE/artifacts-polkit"
DISPLAY_ID=":97"
MOCKSOCK="$ART/mock-bus.sock"

mkdir -p "$ART"
rm -rf "$ART"/*
: >"$ART/mockbus.log"

# The helper the harness runs instead of the setuid root
# polkit-agent-helper-1: stdin protocol "user\npassword\n", exit 0 only
# for the password "sesame".
cat >"$ART/polkit-check" <<'HELPER'
#!/usr/bin/env bash
read -r user
read -r pass
[ "$pass" = "sesame" ] || exit 1
HELPER
chmod +x "$ART/polkit-check"

fail() { echo "polkit-test: $1" >&2; }
FAILURES=0

# --- Xvfb ------------------------------------------------------------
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

# --- the mock system bus ---------------------------------------------
rm -f "$MOCKSOCK"
python3 - "$MOCKSOCK" >"$ART/mock-bus.conf" <<'PYCONF'
import sys
sock = sys.argv[1]
print("""<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/bus/spec/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <auth>EXTERNAL</auth>
  <listen>unix:path=%s</listen>
  <policy context="default">
    <allow send_destination="*"/>
    <allow receive_sender="*"/>
    <allow own="*"/>
    <allow send_requested_reply="true"/>
    <allow receive_requested_reply="true"/>
  </policy>
</busconfig>""" % sock)
PYCONF
dbus-daemon --config-file="$ART/mock-bus.conf" --nopidfile --nofork \
    >"$ART/dbus-daemon.log" 2>&1 &
DAEMON_PID=$!
for _ in $(seq 1 50); do
    [ -S "$MOCKSOCK" ] && break
    sleep 0.1
done
if [ ! -S "$MOCKSOCK" ]; then
    fail "the mock bus daemon did not listen on $MOCKSOCK"
    kill "$XVFB_PID" 2>/dev/null
    exit 1
fi

# The mock reads its commands ("start <uid>", "cancel") from stdin; fd 3
# of the harness below is the write end of that pipe (opened read-write
# BEFORE the mock starts so its stdin open never blocks, and kept open
# here so it survives the harness exiting).
rm -f "$ART/mock.in"
mkfifo "$ART/mock.in"
exec 3<>"$ART/mock.in"
DBUS_SYSTEM_BUS_ADDRESS="unix:path=$MOCKSOCK" \
    "$HERE/../Tools/mock-polkit" \
    <"$ART/mock.in" >"$ART/mockbus.log" 2>&1 &
MOCK_PID=$!
for _ in $(seq 1 50); do
    grep -q "mock: ready" "$ART/mockbus.log" 2>/dev/null && break
    sleep 0.1
done

# --- the harness, inside dbus-run-session ----------------------------
# The harness script is generated into the artifacts dir (it only exists
# to run inside the dbus-run-session environment below; env: ART, HERE,
# SESS_ID, MOCKSOCK — plus fd 3, the mock's command pipe).
cat >"$ART/polkit-run.sh" <<'RUNSH'
#!/usr/bin/env bash
# polkit-run.sh (generated) — runs INSIDE dbus-run-session (env: ART,
# HERE, SESS_ID, MOCKSOCK; fd 3 is the mock's stdin).  Drives the mock
# polkit authority and the shell, asserting the section-4 agent flow.
set -u
export DISPLAY="$SESS_ID"
GALAXY="$HERE/../galaxy"
TEST="$HERE/../Tools/galaxy-test"
MOCKLOG="$ART/mockbus.log"
SHELLLOG="$ART/galaxy-polkit.log"
CROP="410,250,870,550"          # screen center where the card paints

ok() { echo "polkit $1: OK ($2)"; }
bad() { echo "polkit $1: FAILED ($2)"; }

GALAXY_ALLOW_SOFTWARE_GL=1 \
DBUS_SYSTEM_BUS_ADDRESS="unix:path=$MOCKSOCK" \
GALAXY_POLKIT_HELPER="$ART/polkit-check" \
    "$GALAXY" >"$SHELLLOG" 2>&1 &
GALAXY_PID=$!
sleep 5                          # let the welcome toast fade first

shot() { DISPLAY="$SESS_ID" "$HERE/../Tools/xshot" "$1" >/dev/null 2>&1; }

# changed_pixels A B — center-crop diff, >0..255 threshold like smoke.sh
changed_pixels() {
    python3 - "$1" "$2" "$CROP" <<'PY'
import sys
from PIL import Image, ImageChops

box = tuple(int(v) for v in sys.argv[3].split(","))
before = Image.open(sys.argv[1]).convert("RGB").crop(box)
after = Image.open(sys.argv[2]).convert("RGB").crop(box)
diff = ImageChops.difference(before, after)
changed = sum(diff.convert("L").point(
    lambda value: 255 if value > 25 else 0).histogram()[1:])
print(changed)
PY
}

# --- 1. the agent registered with the authority ----------------------
if grep -q "polkit authentication agent registered" "$SHELLLOG" &&
        grep -q "RegisterAuthenticationAgent" "$MOCKLOG"; then
    ok "registration" "agent registered on the mock system bus"
else
    bad "registration" "no registration in the shell or mock log"
fi

shot "$ART/.base.ppm"

# --- 2. BeginAuthentication paints the dialog ------------------------
printf 'start 1000\n' >&3
sleep 1.0
shot "$ART/.open.ppm"
N=$(changed_pixels "$ART/.base.ppm" "$ART/.open.ppm")
if [ "${N:-0}" -gt 1500 ]; then
    ok "dialog" "BeginAuthentication painted the card ($N px changed)"
else
    bad "dialog" "no dialog in the center crop ($N px changed)"
fi

# --- 3. wrong password keeps the dialog, right one closes it ---------
"$TEST" --type wrongpass >/dev/null 2>&1
"$TEST" --enter >/dev/null 2>&1
sleep 1.2
shot "$ART/.wrong.ppm"
N=$(changed_pixels "$ART/.base.ppm" "$ART/.wrong.ppm")
if [ "${N:-0}" -gt 1500 ]; then
    ok "reject" "wrong password rejected, dialog stays ($N px changed)"
else
    bad "reject" "dialog vanished after a wrong password ($N px changed)"
fi

"$TEST" --type sesame >/dev/null 2>&1
"$TEST" --enter >/dev/null 2>&1
sleep 1.2
shot "$ART/.granted.ppm"
N=$(changed_pixels "$ART/.base.ppm" "$ART/.granted.ppm")
if [ "${N:-0}" -lt 300 ]; then
    ok "grant" "the helper accepted the password, dialog closed ($N px)"
else
    bad "grant" "dialog still up after the right password ($N px changed)"
fi
if grep -q "agent answered BeginAuthentication (granted)" "$MOCKLOG"; then
    ok "grant reply" "deferred BeginAuthentication answered (granted)"
else
    bad "grant reply" "no deferred reply in the mock log"
fi

# --- 4. CancelAuthentication (the authority) closes it ---------------
printf 'start 1000\n' >&3
sleep 1.0
printf 'cancel\n' >&3
sleep 1.2
shot "$ART/.cancelled.ppm"
N=$(changed_pixels "$ART/.base.ppm" "$ART/.cancelled.ppm")
if [ "${N:-0}" -lt 300 ]; then
    ok "cancel" "CancelAuthentication closed the dialog ($N px)"
else
    bad "cancel" "dialog still up after the authority cancelled ($N px)"
fi

# --- 5. Escape closes it and answers dismissed -----------------------
printf 'start 1000\n' >&3
sleep 1.0
"$TEST" --esc >/dev/null 2>&1
sleep 1.0
shot "$ART/.escaped.ppm"
N=$(changed_pixels "$ART/.base.ppm" "$ART/.escaped.ppm")
if [ "${N:-0}" -lt 300 ]; then
    ok "escape" "Escape dismissed the dialog ($N px)"
else
    bad "escape" "dialog still up after Escape ($N px changed)"
fi
if grep -q "agent dismissed BeginAuthentication" "$MOCKLOG"; then
    ok "dismiss reply" "deferred BeginAuthentication answered (dismissed)"
else
    bad "dismiss reply" "no dismissed reply in the mock log"
fi

rm -f "$ART/.base.ppm" "$ART/.open.ppm" "$ART/.wrong.ppm" \
    "$ART/.granted.ppm" "$ART/.cancelled.ppm" "$ART/.escaped.ppm"
kill "$GALAXY_PID" >/dev/null 2>&1
wait "$GALAXY_PID" >/dev/null 2>&1
exit 0
RUNSH

export ART HERE MOCKSOCK
export SESS_ID="$DISPLAY_ID"
OUT="$ART/polkit-run.log"
GALAXY_ALLOW_SOFTWARE_GL=1 \
    dbus-run-session -- bash "$ART/polkit-run.sh" >"$OUT" 2>&1
HARNESS_EXIT=$?
cat "$OUT"

if grep -q "FAILED" "$OUT"; then
    FAILURES=$((FAILURES + 1))
fi
if [ "$HARNESS_EXIT" -ne 0 ]; then
    FAILURES=$((FAILURES + 1))
    fail "polkit-run.sh exited $HARNESS_EXIT"
fi

# --- teardown ---------------------------------------------------------
exec 3>&-
kill "$MOCK_PID" "$DAEMON_PID" "$XVFB_PID" 2>/dev/null
wait "$MOCK_PID" 2>/dev/null
wait "$DAEMON_PID" 2>/dev/null
wait "$XVFB_PID" 2>/dev/null
rm -f "$ART/mock.in" "$MOCKSOCK"

if [ "$FAILURES" -ne 0 ]; then
    echo "polkit-test: FAILED ($FAILURES failure(s))"
    exit 1
fi
echo "polkit-test: OK (registration, dialog, retry, grant, cancel, escape asserted)"
exit 0
