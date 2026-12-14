#!/usr/bin/env bash
# session-test.sh — the section-4 end-to-end wrapper (Tests/).
#
# One Xvfb display plus a private D-Bus daemon standing in for the
# SYSTEM bus (Tests/mock-systembus.c owns org.freedesktop.login1 and
# org.freedesktop.UPower there), with the shell, galaxyctl and the
# galaxy-test driver running inside dbus-run-session — the session bus
# comes from there, the "system" bus from the mock socket.
#
# The harness itself is Tests/session-run.sh: it drives logind and
# UPower through the mock, locks the screen (the GALAXY_LOCK_HELPER
# script below stands in for PAM's unix_chkpwd), asserts the
# Control.Lock / Control.Suspend methods and the WorkspaceChanged /
# LockChanged event signals, and asserts the battery feed in the
# GetState string.  stdout "FAILED" lines fail this script.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"   # Tests/ directory
ART="$HERE/artifacts-session"
DISPLAY_ID=":96"
MOCKSOCK="$ART/mock-bus.sock"

mkdir -p "$ART"
rm -rf "$ART"/*
: >"$ART/mockbus.log"

# The lock password checker the harness runs instead of unix_chkpwd:
# pam_unix's exact byte stream — password bytes, then ONE NUL, no
# newline (unix_chkpwd's pam_read_passwords splits stdin on the '\0';
# a stub that read a LINE passed while real machines failed with
# "always incorrect password").  Read it the way pam_unix does:
# IFS= read -r -d '' until the NUL.  Exit 0 only for "sesame".
cat >"$ART/lock-check" <<'LOCKCHECK'
#!/usr/bin/env bash
IFS= read -r -d '' pass
[ "$pass" = "sesame" ] || exit 1
LOCKCHECK
chmod +x "$ART/lock-check"

fail() { echo "session-test: $1" >&2; }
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

# The mock reads its commands ("sleep", "batt P C") from stdin; fd 3 of
# the harness below is the write end of that pipe (opened read-write so
# neither side blocks on a bare fifo, and kept open here so it survives
# the harness exiting).
rm -f "$ART/mock.in"
mkfifo "$ART/mock.in"
exec 3<>"$ART/mock.in"
DBUS_SYSTEM_BUS_ADDRESS="unix:path=$MOCKSOCK" \
    "$HERE/../Tools/mock-systembus" \
    <"$ART/mock.in" >"$ART/mockbus.log" 2>&1 &
MOCK_PID=$!

# --- the harness, inside dbus-run-session ----------------------------
export ART HERE MOCKSOCK
export SESS_ID="$DISPLAY_ID"
OUT="$ART/session-run.log"
GALAXY_ALLOW_SOFTWARE_GL=1 \
    dbus-run-session -- bash "$HERE/session-run.sh" >"$OUT" 2>&1
HARNESS_EXIT=$?
cat "$OUT"

if grep -q "FAILED" "$OUT"; then
    FAILURES=$((FAILURES + 1))
fi
if [ "$HARNESS_EXIT" -ne 0 ]; then
    FAILURES=$((FAILURES + 1))
    fail "session-run.sh exited $HARNESS_EXIT"
fi

# --- teardown ---------------------------------------------------------
exec 3>&-
kill "$MOCK_PID" "$DAEMON_PID" "$XVFB_PID" 2>/dev/null
wait "$MOCK_PID" 2>/dev/null
wait "$DAEMON_PID" 2>/dev/null
wait "$XVFB_PID" 2>/dev/null
rm -f "$ART/mock.in" "$MOCKSOCK"

if [ "$FAILURES" -ne 0 ]; then
    echo "session-test: FAILED ($FAILURES failure(s))"
    exit 1
fi
echo "session-test: OK (logind, UPower, lock, idle, events, GTK popover asserted)"
exit 0
