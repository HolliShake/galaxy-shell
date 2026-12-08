#!/usr/bin/env bash
# smoke.sh — the GalaxyShell end-to-end test (tests/).
#
# Runs the shell inside Xvfb, drives it with tools/galaxy-test (sample
# clients, synthetic key presses, EWMH messages) and captures nine
# screenshots into tests/artifacts/ as .ppm files:
#
#   01-tiling              master/stack layout with sample clients
#   02-workspace2          workspace 2 after an EWMH desktop switch
#   03-launcher            the run dialog, unfiltered
#   04-launcher-filtered   the dialog filtered by typing "libre"
#   05-realapp             a real external app (Tk) launched through the
#                          launcher's "Run:" row — asserted, see below
#   06-osd                 an OSD bubble after a panel clock click
#   08-taskbar             the XFCE-style dock with icon buttons
#   09-minimize            the minimize genie caught mid-warp — the
#                          iconic count is asserted after it lands
#   10-settings            the Settings GUI opened by galaxy-settings
#                          (the standalone .desktop-launched opener) —
#                          asserted: the dialog must actually paint
#   07-fallback            the whole shell in software (no-compositor)
#                          mode
#
# The real-app step is asserted: _NET_CLIENT_LIST must grow from 3 to 4
# clients after launching the app and shrink back after Super+Q,
# proving external apps open, are managed + decorated, and close cleanly.
set -u
FAILURES=0
fail() { echo "$1"; FAILURES=$((FAILURES+1)); }

HERE="$(cd "$(dirname "$0")" && pwd)"   # tests/ directory         */
ART="$HERE/artifacts"                    # screenshots + logs land here
DISPLAY_ID=":95"                         # private Xvfb display

mkdir -p "$ART"
rm -f "$ART"/*.ppm                       # start from a clean slate

# start_xvfb — launch Xvfb (1280x800, 24-bit, no TCP) and wait until the
# display answers; xshot doubles as the probe so xdpyinfo is not needed.
start_xvfb() {
    Xvfb "$DISPLAY_ID" -screen 0 1280x800x24 -nolisten tcp \
        >"$ART/xvfb.log" 2>&1 &
    XVFB_PID=$!
    # wait until the display answers (xdpyinfo is not required)
    for _ in $(seq 1 50); do              # up to 5 seconds
        if DISPLAY="$DISPLAY_ID" timeout 2 "$HERE/../tools/xshot" \
                "$ART/.probe.ppm" >/dev/null 2>&1; then
            rm -f "$ART/.probe.ppm"
            return 0                      # the display is up
        fi
        sleep 0.1
    done
    echo "Xvfb failed to start" >&2
    exit 1
}

# stop_xvfb — tear the display down at the end of the run.
stop_xvfb() {
    [ -n "${XVFB_PID:-}" ] && kill "$XVFB_PID" 2>/dev/null
    wait "${XVFB_PID:-}" 2>/dev/null
}

start_xvfb

# --- composited mode ---------------------------------------------------
# Start the shell, then the three sample clients, then walk the features.
FAKE_AUDIO_STATE="$ART/.fake-audio-muted"
rm -f "$FAKE_AUDIO_STATE"
mkdir -p "$ART/fakebin"
cat >"$ART/fakebin/pactl" <<'FAKE_PACTL'
#!/usr/bin/env bash
case "$*" in
    "get-sink-volume @DEFAULT_SINK@")
        printf 'Volume: 0: 64%%\n'
        ;;
    "get-sink-mute @DEFAULT_SINK@")
        if [ -f "$GALAXY_TEST_AUDIO_STATE" ]; then
            printf 'Mute: yes\n'
        else
            printf 'Mute: no\n'
        fi
        ;;
    "set-sink-mute @DEFAULT_SINK@ toggle")
        if [ -f "$GALAXY_TEST_AUDIO_STATE" ]; then
            rm -f "$GALAXY_TEST_AUDIO_STATE"
        else
            : >"$GALAXY_TEST_AUDIO_STATE"
        fi
        ;;
    info)
        printf 'Description: Smoke Test Sink\n'
        ;;
    *)
        printf 'Unexpected pactl arguments: %s\n' "$*" >&2
        exit 1
        ;;
esac
FAKE_PACTL
chmod +x "$ART/fakebin/pactl"
DISPLAY="$DISPLAY_ID" PATH="$ART/fakebin:$PATH" \
    GALAXY_TEST_AUDIO_STATE="$FAKE_AUDIO_STATE" \
    "$HERE/../galaxy" >"$ART/galaxy.log" 2>&1 &
GALAXY_PID=$!
sleep 1                                   # let the shell claim the WM role

# Exercise the same session-bus notification protocol used by GTK/libnotify.
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
    DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/.notify-before.ppm"
    NOTIFY_REPLY=$(dbus-send --session --print-reply \
        --dest=org.freedesktop.Notifications \
        /org/freedesktop/Notifications \
        org.freedesktop.Notifications.Notify \
        string:"Smoke Test" uint32:0 string:'' string:"GTK notification" \
        string:"Notification body" array:string:'' dict:string:variant:'' int32:4000)
    if printf '%s\n' "$NOTIFY_REPLY" | grep -q 'uint32'; then
        sleep 0.2
        DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/.notify-after.ppm"
        if python3 - "$ART/.notify-before.ppm" "$ART/.notify-after.ppm" <<'PY'
import sys
from PIL import Image, ImageChops

before = Image.open(sys.argv[1]).convert("RGB").crop((900, 560, 1280, 740))
after = Image.open(sys.argv[2]).convert("RGB").crop((900, 560, 1280, 740))
diff = ImageChops.difference(before, after)
changed = sum(diff.convert("L").point(
    lambda value: 255 if value > 25 else 0).histogram()[1:])
raise SystemExit(0 if changed > 2000 else 1)
PY
        then
            echo "GTK notifications: OK (bubble painted in the shell)"
        else
            fail "GTK notifications: FAILED (no notification bubble was painted)"
        fi
    else
        fail "GTK notifications: FAILED (unexpected response: $NOTIFY_REPLY)"
    fi
    rm -f "$ART/.notify-before.ppm" "$ART/.notify-after.ppm"
fi

# Exercise the speaker applet with an isolated fake PulseAudio backend.
# The toast must paint after the command succeeds and its state is read back.
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/.audio-before.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --click-panel 895 18
sleep 0.3
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/.audio-after.ppm"
if python3 - "$ART/.audio-before.ppm" "$ART/.audio-after.ppm" <<'PY'
import sys
from PIL import Image, ImageChops

before = Image.open(sys.argv[1]).convert("RGB").crop((850, 520, 1280, 760))
after = Image.open(sys.argv[2]).convert("RGB").crop((850, 520, 1280, 760))
changed = sum(ImageChops.difference(before, after).convert("L").point(
    lambda value: 255 if value > 25 else 0).histogram()[1:])
raise SystemExit(0 if changed > 2000 else 1)
PY
then
    echo "audio mute toast: OK (state notification painted)"
else
    fail "audio mute toast: FAILED (no state notification was painted)"
fi
if [ -f "$FAKE_AUDIO_STATE" ]; then
    DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --click-panel 895 18
    sleep 0.3
    if [ ! -f "$FAKE_AUDIO_STATE" ]; then
        echo "audio unmute:     OK (state changed back)"
    else
        fail "audio unmute:     FAILED (mute state did not clear)"
    fi
else
    fail "audio mute:       FAILED (fake backend did not enter muted state)"
fi
rm -f "$ART/.audio-before.ppm" "$ART/.audio-after.ppm" \
    "$FAKE_AUDIO_STATE"

DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" >>"$ART/galaxy.log" 2>&1 &
TEST_PID=$!
sleep 1.2                                 # let the clients map + fade in

DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/01-tiling.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --state >>"$ART/galaxy.log" 2>&1

# workspace switch (EWMH)
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --ws 1
sleep 0.8                                 # hide + show settle
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/02-workspace2.ppm"

# launcher (synthetic Super+Space), then filter by typing
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --launch
sleep 0.6                                 # the overlay paints
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/03-launcher.ppm"

DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --type "libre"
sleep 0.5                                 # recompute + repaint the list
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/04-launcher-filtered.ppm"

DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --esc
sleep 0.3                                 # overlay unmaps

# --- real external app via the launcher's "Run:" row -------------------
# Type a command, hit Return, and the shell spawns it (/bin/sh -c); the
# app's window must then be managed and decorated like any other client.
# Switch back to workspace 1 first so the app tiles as the big master.
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --ws 0
sleep 0.8
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --launch
sleep 0.6
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --type "python3 -m tkinter"
sleep 0.3
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --enter
sleep 5                        # real app startup (python + Tk)
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/05-realapp.ppm"
# assert: 3 sample clients + the new app = 4 managed windows
CLIENTS=$(DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --state \
         | sed -n 's/^clients: //p')
if [ "$CLIENTS" = "4" ]; then
    echo "real-app launch: OK ($CLIENTS clients managed + decorated)"
else
    fail "real-app launch: FAILED (expected 4 clients, got '$CLIENTS')"
fi

# close it with Super+Q (same WM_DELETE_WINDOW path as the title-bar button)
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --close
sleep 1
CLIENTS=$(DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --state \
         | sed -n 's/^clients: //p')
if [ "$CLIENTS" = "3" ]; then
    echo "real-app close:  OK (back to $CLIENTS clients)"
else
    fail "real-app close:  FAILED (expected 3 clients, got '$CLIENTS')"
fi

# back to workspace 1 and an OSD bubble via the panel clock click
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --ws 0
sleep 0.5
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --click-panel 1200 18
sleep 0.5                                 # the bubble fades in
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/06-osd.ppm"

# The pinned rightmost session applet opens its native dropdown; assert
# that the menu actually paints, then toggle it closed again.
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/.session-before.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --click-panel 1250 18
sleep 0.2
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/14-session-menu.ppm"
if python3 - "$ART/.session-before.ppm" "$ART/14-session-menu.ppm" <<'PY'
import sys
from PIL import Image, ImageChops

before = Image.open(sys.argv[1]).convert("RGB").crop((1000, 36, 1280, 220))
after = Image.open(sys.argv[2]).convert("RGB").crop((1000, 36, 1280, 220))
changed = sum(ImageChops.difference(before, after).convert("L").point(
    lambda value: 255 if value > 25 else 0).histogram()[1:])
raise SystemExit(0 if changed > 2000 else 1)
PY
then
    echo "session menu:    OK (dropdown painted)"
else
    fail "session menu:    FAILED (dropdown not visible)"
fi
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --click-panel 1250 18
rm -f "$ART/.session-before.ppm"

# --- settings GUI (opened by the standalone galaxy-settings app) -------
# The .desktop entry runs tools/galaxy-settings, which asks the shell
# over the _GALAXY_COMMAND root ClientMessage to open the dialog (the
# same window Super+S toggles).  Asserted: the frame with the dialog
# must differ substantially from the frame without it; Esc closes it.
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/.set-before.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-settings"
rc=$?
sleep 0.6                                 # the dialog paints
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/10-settings.ppm"
if [ "$rc" = "0" ] && python3 - "$ART/.set-before.ppm" "$ART/10-settings.ppm" <<'PY'
import sys
from PIL import Image
a = Image.open(sys.argv[1]).convert("RGB")
b = Image.open(sys.argv[2]).convert("RGB")
w, h = a.size
box = (w // 4, h // 4, 3 * w // 4, 3 * h // 4)   # center: dialog region
pa = a.crop(box).tobytes()
pb = b.crop(box).tobytes()
diff = sum(abs(x - y) for x, y in zip(pa, pb)) / len(pa)
sys.exit(0 if diff > 3.0 else 1)          # >3/255 mean abs change = dialog
PY
then
    echo "settings GUI:     OK (galaxy-settings opened the dialog)"
else
    fail "settings GUI:     FAILED (galaxy-settings rc=$rc, dialog not visible)"
fi
rm -f "$ART/.set-before.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --esc
sleep 0.3

# --- taskbar + the Compiz-style minimize genie ------------------------
# 08: the dock at the bottom — one icon button per window of the
# current workspace (the sample clients publish _NET_WM_ICON).
# Let the OSD bubble run out its 4 s lifetime + 700 ms fade-out first,
# so this frame shows the taskbar alone instead of the bubble again.
sleep 5
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/08-taskbar.ppm"

# 09: Super+I funnels the focused master into its taskbar button;
# the screenshot catches the genie mid-flight (~0.42 s warp) and the
# state is asserted after it lands: one window iconic, still managed.
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --minimize
sleep 0.25                                 # mid-genie
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/09-minimize.ppm"
sleep 0.6                                  # the genie lands + retile
MINI=$(DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" --state \
       | sed -n 's/^minimized: //p')
if [ "$MINI" = "1" ]; then
    echo "minimize genie: OK (1 window iconic in its taskbar button)"
else
    fail "minimize genie: FAILED (expected 1 minimized, got '$MINI')"
fi

kill "$TEST_PID" 2>/dev/null              # end of the composited run
kill "$GALAXY_PID" 2>/dev/null
wait "$TEST_PID" 2>/dev/null
wait "$GALAXY_PID" 2>/dev/null
sleep 0.3                                 # give Xvfb a moment to settle

# --- software fallback (no compositor) ---------------------------------
# Same shell with GALAXY_NO_COMPOSITE=1: the wallpaper becomes the root
# background and windows render server-side.  Proves the fallback path.
DISPLAY="$DISPLAY_ID" GALAXY_NO_COMPOSITE=1 "$HERE/../galaxy" >"$ART/galaxy-fallback.log" 2>&1 &
GALAXY_PID=$!
sleep 1
DISPLAY="$DISPLAY_ID" "$HERE/../tools/galaxy-test" >>"$ART/galaxy-fallback.log" 2>&1 &
TEST_PID=$!
sleep 1
DISPLAY="$DISPLAY_ID" "$HERE/../tools/xshot" "$ART/07-fallback.ppm"

kill "$TEST_PID" 2>/dev/null              # end of the fallback run
kill "$GALAXY_PID" 2>/dev/null
wait "$TEST_PID" 2>/dev/null
wait "$GALAXY_PID" 2>/dev/null

# --- narrow screen: 3-segment layout + overflow popover ---------------
# A 640 px bar cannot fit both side segments, so the layout engine
# sheds the innermost right-segment applet (sysmon) into the popover
# and shows a chevron.  Asserted: the chevron chip is really painted
# (a PRIMARY_CONTAINER-colored chip left of the status group), the
# popover opens on click (pixel diff below the bar), and the chevron
# toggles it closed again.
NARROW_ID=":94"
Xvfb "$NARROW_ID" -screen 0 640x480x24 -nolisten tcp \
    >"$ART/xvfb-narrow.log" 2>&1 &
XVFB_PID=$!
for _ in $(seq 1 50); do
    if DISPLAY="$NARROW_ID" timeout 2 "$HERE/../tools/xshot" \
            "$ART/.probe.ppm" >/dev/null 2>&1; then
        rm -f "$ART/.probe.ppm"
        break
    fi
    sleep 0.1
done
DISPLAY="$NARROW_ID" "$HERE/../galaxy" >"$ART/galaxy-narrow.log" 2>&1 &
GALAXY_PID=$!
sleep 1
DISPLAY="$NARROW_ID" "$HERE/../tools/galaxy-test" >>"$ART/galaxy-narrow.log" 2>&1 &
TEST_PID=$!
sleep 1.2
DISPLAY="$NARROW_ID" "$HERE/../tools/xshot" "$ART/11-narrow-bar.ppm"

CHEVX=$(python3 - "$ART/11-narrow-bar.ppm" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size

# The overflow chevron is the only solid PRIMARY (Gruvbox orange
# #fe8019) chip on the bar; find its 18-34 px wide run.
def primary(x, y):
    r, g, b = px[x, y]
    return r > 200 and 90 < g < 175 and b < 90

best = None
for y in range(6, min(30, H)):
    start = None
    for x in range(W // 3, W):
        if primary(x, y) and start is None:
            start = x
        elif not primary(x, y) and start is not None:
            if 18 <= x - start <= 34:
                best = (start + x) // 2
                break
            start = None
    if best:
        break
print(best if best else -1)
PY
)
if [ "$CHEVX" -ge 0 ] 2>/dev/null; then
    echo "panel overflow:   OK (chevron chip at x=$CHEVX on the 640px bar)"
else
    fail "panel overflow:   FAILED (no chevron chip found on the narrow bar)"
fi

# open the popover, assert a strip painted below the bar, then close
DISPLAY="$NARROW_ID" "$HERE/../tools/galaxy-test" --click-panel "$CHEVX" 18
sleep 0.5                                 # the strip slides out
DISPLAY="$NARROW_ID" "$HERE/../tools/xshot" "$ART/12-popover.ppm"
if python3 - "$ART/11-narrow-bar.ppm" "$ART/12-popover.ppm" <<'PY'
import sys
from PIL import Image
a = Image.open(sys.argv[1]).convert("RGB")
b = Image.open(sys.argv[2]).convert("RGB")
W, H = a.size
box = (W // 4, 36, 3 * W // 4, 100)        # just below the 36px bar
pa = a.crop(box).tobytes()
pb = b.crop(box).tobytes()
diff = sum(abs(x - y) for x, y in zip(pa, pb)) / len(pa)
sys.exit(0 if diff > 3.0 else 1)          # the popover strip painted
PY
then
    echo "overflow popover: OK (strip opened below the bar)"
else
    fail "overflow popover: FAILED (nothing appeared below the bar)"
fi

# toggle closed again
DISPLAY="$NARROW_ID" "$HERE/../tools/galaxy-test" --click-panel "$CHEVX" 18
sleep 0.7                                 # slide home + unmap
DISPLAY="$NARROW_ID" "$HERE/../tools/xshot" "$ART/13-popover-closed.ppm"
if python3 - "$ART/12-popover.ppm" "$ART/13-popover-closed.ppm" <<'PY'
import sys
from PIL import Image
a = Image.open(sys.argv[1]).convert("RGB")
b = Image.open(sys.argv[2]).convert("RGB")
W, H = a.size
box = (W // 4, 36, 3 * W // 4, 100)        # just below the 36px bar
pa = a.crop(box).tobytes()
pb = b.crop(box).tobytes()
diff = sum(abs(x - y) for x, y in zip(pa, pb)) / len(pa)
sys.exit(0 if diff > 3.0 else 1)          # the strip slid away again
PY
then
    echo "popover close:   OK (chevron toggled the strip closed)"
else
    fail "popover close:   FAILED (strip still open below the bar)"
fi

kill "$TEST_PID" 2>/dev/null              # end of the narrow run
kill "$GALAXY_PID" 2>/dev/null
wait "$TEST_PID" 2>/dev/null
wait "$GALAXY_PID" 2>/dev/null
kill "$XVFB_PID" 2>/dev/null
wait "$XVFB_PID" 2>/dev/null

stop_xvfb

echo "artifacts:"
ls -la "$ART"

exit $FAILURES
