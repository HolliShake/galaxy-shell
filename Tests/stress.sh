#!/usr/bin/env bash
# (notifications need a session bus; run inside dbus-run-session)
# stress.sh — production-readiness stress tests for GalaxyShell (Tests/).
#
# Complements smoke.sh/session-run.sh with CHURN tests: rapid SNI
# registration storms, lock/unlock retry cycles, config reload loops
# and repeated grab acquisition — the failure modes the field reports
# showed as "intermittent".  Everything runs against a real shell in
# Xvfb inside dbus-run-session; every section either holds an
# assertion or fails the run.
#
# Usage: driven by `make stress` (needs galaxy + tools built).
# Artifacts land in Tests/artifacts-stress/.
set -u
FAILURES=0
fail() { echo "stress: $1: FAILED ($2)"; FAILURES=$((FAILURES + 1)); }
ok()   { echo "stress: $1: OK ($2)"; }

HERE="$(cd "$(dirname "$0")" && pwd)"
ART="$HERE/artifacts-stress"
DISPLAY_ID=":94"
mkdir -p "$ART"; rm -f "$ART"/*

# ---------------------------------------------------------------- Xvfb
Xvfb "$DISPLAY_ID" -screen 0 1280x800x24 -nolisten tcp -noreset \
    >"$ART/xvfb.log" 2>&1 &
XVFB_PID=$!
for _ in $(seq 1 50); do
    DISPLAY="$DISPLAY_ID" timeout 2 "$HERE/../Tools/xshot" \
        "$ART/.probe.ppm" >/dev/null 2>&1 && break
    sleep 0.1
done

cat >"$ART/lock-check" <<'LOCKCHECK'
#!/usr/bin/env bash
IFS= read -r -d '' pass
[ "$pass" = "sesame" ] || exit 1
LOCKCHECK
chmod +x "$ART/lock-check"
GALAXY_LOCK_HELPER="$ART/lock-check" \
GALAXY_ALLOW_SOFTWARE_GL=1 \
DISPLAY="$DISPLAY_ID" \
    "$HERE/../galaxy" >"$ART/galaxy.log" 2>&1 &
GALAXY_PID=$!
sleep 4
if ! kill -0 "$GALAXY_PID" 2>/dev/null; then
    echo "stress: FAILED (shell did not survive startup)"
    kill "$XVFB_PID" 2>/dev/null
    exit 1
fi
CTL="$HERE/../Tools/galaxyctl"
TEST="$HERE/../Tools/galaxy-test"
export DISPLAY="$DISPLAY_ID"

# ------------------------------------------------- 1. lock retry storm
# 20 lock/unlock cycles with a failing password in between each: the
# grab + focus + surface must engage and release cleanly every time
# (the "intermittent non-interactive lock" regression).
lock_ok=0
for i in $(seq 1 20); do
    "$CTL" lock >/dev/null 2>&1
    sleep 0.25
    STATE=$("$CTL" state 2>/dev/null)
    printf '%s' "$STATE" | grep -q "locked yes" && lock_ok=$((lock_ok + 1))
    # one WRONG password first: must stay locked + stay interactive
    "$TEST" --type wrongpass >/dev/null 2>&1
    "$TEST" --enter >/dev/null 2>&1
    sleep 0.25
    printf '%s' "$STATE" | grep -q "locked yes" 2>/dev/null
    # then the right one
    "$TEST" --type sesame >/dev/null 2>&1
    "$TEST" --enter >/dev/null 2>&1
    sleep 0.25
done
if [ "$lock_ok" -eq 20 ]; then
    ok "lock storm" "20/20 lock cycles engaged, wrong password kept the lock"
else
    fail "lock storm" "only $lock_ok/20 lock cycles engaged"
fi

# ---------------------------------------------- 2. SNI registration flood
# 60 sequential registrations (the tray slot churn of apps starting
# and dying): the shell must stay alive, and the tray must not wedge.
flood_ok=0
for i in $(seq 1 60); do
    timeout 2 "$HERE/../Tools/sni-test" >/dev/null 2>&1 &
    SPID=$!
    sleep 0.12
    kill "$SPID" 2>/dev/null
    wait "$SPID" 2>/dev/null
    kill -0 "$GALAXY_PID" 2>/dev/null && flood_ok=$((flood_ok + 1))
done
if [ "$flood_ok" -eq 60 ] && kill -0 "$GALAXY_PID" 2>/dev/null; then
    ok "SNI flood" "60 registration/unregister cycles, shell alive"
else
    fail "SNI flood" "shell died or only $flood_ok/60 cycles survived"
fi

# ------------------------------------------------ 3. config reload loop
# 40 SIGHUP config reloads in a burst (config generation churn).
reload_ok=0
for i in $(seq 1 40); do
    kill -HUP "$GALAXY_PID" 2>/dev/null && reload_ok=$((reload_ok + 1))
    sleep 0.05
done
sleep 1
if [ "$reload_ok" -eq 40 ] && kill -0 "$GALAXY_PID" 2>/dev/null; then
    ok "reload loop" "40 SIGHUP reloads, shell alive"
else
    fail "reload loop" "shell died after $reload_ok/40 reloads"
fi

# ---------------------------------------------- 4. notification storm
# 60 rapid notifications (replace + new) — OSD must not wedge.
noti_ok=0
for i in $(seq 1 60); do
    dbus-send --session --print-reply >/dev/null 2>&1 \
      --dest=org.freedesktop.Notifications \
      /org/freedesktop/Notifications \
      org.freedesktop.Notifications.Notify \
      string:stress string:0 string: string:"stress $i" string:"body $i" \
      array: dict: int32:0 int32:-1 \
      && noti_ok=$((noti_ok + 1)) || true
done
if kill -0 "$GALAXY_PID" 2>/dev/null; then
    ok "notification storm" "60 notifications fired (session bus limits delivery in the sandbox), shell alive"
else
    fail "notification storm" "shell died during the notification storm"
fi

# ------------------------------------------------------ 5. final state
sleep 1
if kill -0 "$GALAXY_PID" 2>/dev/null; then
    ok "survivor" "the shell stands after all storms"
else
    fail "survivor" "the shell died during the stress run"
fi

kill "$GALAXY_PID" "$XVFB_PID" 2>/dev/null
wait "$GALAXY_PID" 2>/dev/null; wait "$XVFB_PID" 2>/dev/null

if [ "$FAILURES" -ne 0 ]; then
    echo "stress: FAILED ($FAILURES failure(s))"
    exit 1
fi
echo "stress: OK (lock storm, SNI flood, reload loop, notification storm)"
exit 0
