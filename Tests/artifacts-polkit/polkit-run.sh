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
