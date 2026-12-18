#!/usr/bin/env bash
# smoke.sh — the GalaxyShell end-to-end test (Tests/).
#
# Runs the shell inside Xvfb, drives it with Tools/galaxy-test (sample
# clients, synthetic key presses, EWMH messages) and captures nine
# screenshots into Tests/artifacts/ as .ppm files:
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

HERE="$(cd "$(dirname "$0")" && pwd)"   # Tests/ directory         */
ART="$HERE/artifacts"                    # screenshots + logs land here
DISPLAY_ID=":95"                         # private Xvfb display
config_default() {
    awk -v key="$1" '
        $1 == "#define" && $2 == key {
            value = $3
            sub(/^"/, "", value)
            sub(/"$/, "", value)
            print value
            found = 1
            exit
        }
        END { if (!found) exit 1 }
    ' "$HERE/../Include/galaxy/default_config_value.h"
}
gtk_theme=$(config_default DEFAULT_CONFIG_GTK_THEME)
cursor_theme=$(config_default DEFAULT_CONFIG_CURSOR_THEME)

mkdir -p "$ART"
rm -f "$ART"/*.ppm                       # start from a clean slate

# Section 0 of Settings/TODO.md: panel surfaces draw through Cairo only.
if grep -rn --include='*.c' --include='*.h' -e 'Xft' -e 'XRender' \
        "$HERE/../Panel" "$HERE/../Applets" "$HERE/../Icons"; then
    echo "check-cairo: FAIL (panel-surface code references Xft/XRender)" >&2
    FAILURES=$((FAILURES+1))
fi

# start_xvfb — launch Xvfb (1280x800, 24-bit, no TCP) and wait until the
# display answers; xshot doubles as the probe so xdpyinfo is not needed.
start_xvfb() {
    Xvfb "$DISPLAY_ID" -screen 0 1280x800x24 -nolisten tcp \
        >"$ART/xvfb.log" 2>&1 &
    XVFB_PID=$!
    # wait until the display answers (xdpyinfo is not required)
    for _ in $(seq 1 50); do              # up to 5 seconds
        if DISPLAY="$DISPLAY_ID" timeout 2 "$HERE/../Tools/xshot" \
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
FAKE_SYSTEMCTL_STATE="$ART/.fake-systemctl-called"
cat >"$ART/fakebin/systemctl" <<'FAKE_SYSTEMCTL'
#!/usr/bin/env bash
printf '%s\n' "$*" >"$GALAXY_TEST_SYSTEMCTL_STATE"
exit 0
FAKE_SYSTEMCTL
chmod +x "$ART/fakebin/systemctl"
# ISOLATED CONFIG: Settings changes now AUTO-SAVE to the user config,
# so this run must not read (or write) the developer's real galaxy.conf
# — every click a test makes would otherwise persist into the next run
# (the wallpaper test's round trip leaked "nebula" exactly that way).
# The narrow-screen section below overrides this with its own dir.
export XDG_CONFIG_HOME="$ART/xdg-main"
rm -rf "$XDG_CONFIG_HOME"
mkdir -p "$XDG_CONFIG_HOME/galaxyshell"
: >"$XDG_CONFIG_HOME/galaxyshell/galaxy.conf"
DISPLAY="$DISPLAY_ID" PATH="$ART/fakebin:$PATH" \
    GALAXY_TEST_AUDIO_STATE="$FAKE_AUDIO_STATE" \
    GALAXY_TEST_SYSTEMCTL_STATE="$FAKE_SYSTEMCTL_STATE" \
    "$HERE/../galaxy" >"$ART/galaxy.log" 2>&1 &
GALAXY_PID=$!
sleep 1                                   # let the shell claim the WM role
if ! DISPLAY="$DISPLAY_ID" "$HERE/xsettings-test"; then
    fail "XSETTINGS theme and cursor: FAILED"
fi
if command -v gtk-query-settings >/dev/null 2>&1; then
    gtk_settings=$(DISPLAY="$DISPLAY_ID" gtk-query-settings)
    if ! grep -Fq "gtk-theme-name: \"$gtk_theme\"" \
            <<<"$gtk_settings" ||
            ! grep -Fq "gtk-cursor-theme-name: \"$cursor_theme\"" \
                <<<"$gtk_settings"; then
        fail "GTK theme/cursor: FAILED (GTK did not read XSETTINGS)"
    else
        echo "GTK theme/cursor: OK (read from XSETTINGS)"
    fi
fi

# Exercise the same session-bus notification protocol used by GTK/libnotify.
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
    if dbus-send --session --print-reply \
            --dest=org.galaxyshell.Control \
            /org/galaxyshell/Control \
            org.galaxyshell.Control.SwitchWorkspace >/dev/null 2>&1; then
        fail "IPC arguments:   FAILED (SwitchWorkspace accepted no arguments)"
    else
        echo "IPC arguments:   OK (invalid workspace call rejected)"
    fi

    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.notify-before.ppm"
    NOTIFY_REPLY=$(dbus-send --session --print-reply \
        --dest=org.freedesktop.Notifications \
        /org/freedesktop/Notifications \
        org.freedesktop.Notifications.Notify \
        string:"Smoke Test" uint32:0 string:'' string:"GTK notification" \
        string:"Notification body" array:string:'' dict:string:variant:'' int32:4000)
    GTK_NOTIFY_ID=$(printf '%s\n' "$NOTIFY_REPLY" |
        sed -n "s/^   uint32 \\([0-9][0-9]*\\)$/\\1/p")
    if printf '%s\n' "$NOTIFY_REPLY" | grep -q 'uint32'; then
        sleep 0.2
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.notify-after.ppm"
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

# --- notification features: actions, urgency, markup, icons, -------
# --- replace-id and the spec's close reasons                        -
# A critical notification carrying markup, an icon (image-path hint,
# a real PNG from the icon theme) and a Reply action must paint and
# report ActionInvoked + NotificationClosed(2) when its button is
# clicked; Notify with replaces_id must keep the id; CloseNotification
# must end it with reason 3.
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ] && command -v gdbus >/dev/null; then
    dbus-monitor --session \
        "type='signal',interface='org.freedesktop.Notifications'" \
        >"$ART/.notify-monitor.log" 2>&1 &
    NOTIFY_MONPID=$!

    # A no-deadline notification is suppressed in DND but must still
    # close immediately instead of remaining active forever.
    # galaxyctl history (Sec 9): the IPC must list the notification
    # the GTK-notifications check above just fired
    HISTORY=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxyctl" history)
    if printf '%s' "$HISTORY" | grep -q "GTK notification"; then
        echo "ipc history:     OK (galaxyctl listed the fired notification)"
    else
        fail "ipc history:     FAILED (history did not include the record)"
    fi
    gdbus call --session --dest=org.galaxyshell.Control \
        --object-path /org/galaxyshell/Control \
        --method org.galaxyshell.Control.SetDnd true >/dev/null
    DND_REPLY=$(dbus-send --session --print-reply \
        --dest=org.freedesktop.Notifications \
        /org/freedesktop/Notifications \
        org.freedesktop.Notifications.Notify \
        string:"DND Test" uint32:0 string:'' \
        string:"Suppressed notification" string:"body" \
        array:string:'' dict:string:variant:'' int32:-1)
    DND_ID=$(printf '%s\n' "$DND_REPLY" |
        sed -n "s/^   uint32 \\([0-9][0-9]*\\)$/\\1/p")
    sleep 0.2
    if [ -n "$DND_ID" ] && awk -v id="$DND_ID" '
        /member=NotificationClosed/ { in_signal=1; have_id=0; next }
        in_signal && /uint32/ {
            if (!have_id && $2 == id)
                have_id=1
            else if (have_id) {
                if ($2 == 1)
                    found=1
                in_signal=0
            }
        }
        END { exit !found }
    ' "$ART/.notify-monitor.log"; then
        echo "DND expiry:       OK (no-deadline notification closed)"
    else
        fail "DND expiry:       FAILED (suppressed critical notification stayed active)"
    fi
    gdbus call --session --dest=org.galaxyshell.Control \
        --object-path /org/galaxyshell/Control \
        --method org.galaxyshell.Control.SetDnd false >/dev/null

    # capabilities must advertise exactly what the server implements
    CAPS=$(DISPLAY="$DISPLAY_ID" dbus-send --session --print-reply=literal \
        --dest=org.freedesktop.Notifications \
        /org/freedesktop/Notifications \
        org.freedesktop.Notifications.GetCapabilities)
    for cap in actions body-markup icon-static; do
        if printf '%s' "$CAPS" | grep -qw "$cap"; then
            echo "notification caps: OK (reports $cap)"
        else
            fail "notification caps: FAILED (missing '$cap' in: $CAPS)"
        fi
    done

    NOTIFY_ID=$(gdbus call --session \
        --dest=org.freedesktop.Notifications \
        --object-path /org/freedesktop/Notifications \
        --method org.freedesktop.Notifications.Notify \
        "Feature Test" 0 '' 'Notification features' \
        '<b>bold</b> <i>italic</i> <u>underline</u> <a>link</a>' \
        "['reply', 'Reply']" \
        "{'urgency': <2>, 'image-path': <'/usr/share/icons/Adwaita/16x16/places/user-trash.png'>}" \
        60000 | sed -n "s/^(uint32 \\([0-9][0-9]*\\),)/\\1/p")
    sleep 0.7                            # bubble paints + fades in

    # Locate the featured bubble through the window tree (its action
    # row grows it to ~98 px); --osd-window prints "x y w h".
    BUBBLE=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --osd-window)
    if [ -n "$BUBBLE" ]; then
        echo "featured bubble:  OK (critical bubble with icon + buttons painted)"
    else
        fail "featured bubble:  FAILED (no bubble for the critical notification)"
    fi

    # Click the rightmost action button: its right edge sits 14 px
    # inside the bubble's right edge, its center 18 px above the bottom
    # (draw_osd records the rects; the click must land inside one).
    if [ -n "$BUBBLE" ]; then
        BTN_X=$(echo "$BUBBLE" | cut -d' ' -f1)
        BTN_Y=$(echo "$BUBBLE" | cut -d' ' -f2)
        BTN_W=$(echo "$BUBBLE" | cut -d' ' -f3)
        BTN_H=$(echo "$BUBBLE" | cut -d' ' -f4)
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            $((BTN_X + BTN_W - 20)) $((BTN_Y + BTN_H - 18))
        sleep 0.5
        if grep -q "ActionInvoked" "$ART/.notify-monitor.log" &&
                grep -q "reply" "$ART/.notify-monitor.log"; then
            echo "action invoked:  OK (Reply button reached the client)"
        else
            fail "action invoked:  FAILED (no ActionInvoked signal)"
        fi
        if grep -q "NotificationClosed" "$ART/.notify-monitor.log"; then
            echo "closed signal:   OK (NotificationClosed emitted)"
        else
            fail "closed signal:   FAILED (no NotificationClosed signal)"
        fi
    else
        fail "action invoked:  FAILED (bubble not found for the click)"
    fi

    # a second, plain notification carries the replace-id and
    # CloseNotification checks (the action click ended the critical one)
    PLAIN_ID=$(gdbus call --session \
        --dest=org.freedesktop.Notifications \
        --object-path /org/freedesktop/Notifications \
        --method org.freedesktop.Notifications.Notify \
        "Feature Test" 0 '' 'Replace test' 'second body' \
        "[]" "{}" 60000 | sed -n "s/^(uint32 \\([0-9][0-9]*\\),)/\\1/p")

    # replace-id: re-notifying with the returned id must keep it
    REPLACED_ID=$(gdbus call --session \
        --dest=org.freedesktop.Notifications \
        --object-path /org/freedesktop/Notifications \
        --method org.freedesktop.Notifications.Notify \
        "Feature Test" "uint32 $PLAIN_ID" '' 'Replaced title' 'new body' \
        "[]" "{}" 60000 | sed -n "s/^(uint32 \\([0-9][0-9]*\\),)/\\1/p")
    if [ -n "$PLAIN_ID" ] && [ "$REPLACED_ID" = "$PLAIN_ID" ]; then
        echo "replace id:       OK ($PLAIN_ID kept)"
    else
        fail "replace id:       FAILED ($PLAIN_ID -> $REPLACED_ID)"
    fi

    # CloseNotification ends it with reason 3
    gdbus call --session --dest=org.freedesktop.Notifications \
        --object-path /org/freedesktop/Notifications \
        --method org.freedesktop.Notifications.CloseNotification \
        "uint32 $PLAIN_ID" >/dev/null
    sleep 0.4
    if grep -A2 "NotificationClosed" "$ART/.notify-monitor.log" |
            grep -q "uint32 3"; then
        echo "close by call:   OK (reason 3)"
    else
        fail "close by call:   FAILED (no reason-3 close signal)"
    fi

    # close the initial GTK notification too: its 4 s bubble would
    # otherwise still occupy the corner slot where the audio test's
    # toast paints (identical glass rect -> no pixel diff for it)
    if [ -n "${GTK_NOTIFY_ID:-}" ]; then
        gdbus call --session --dest=org.freedesktop.Notifications \
            --object-path /org/freedesktop/Notifications \
            --method org.freedesktop.Notifications.CloseNotification \
            "uint32 $GTK_NOTIFY_ID" >/dev/null
    fi
    sleep 0.9                       # let the fade-outs finish (700 ms)

    kill "$NOTIFY_MONPID" 2>/dev/null; wait "$NOTIFY_MONPID" 2>/dev/null
    rm -f "$ART/.notify-monitor.log"
fi

# Exercise the speaker applet with an isolated fake PulseAudio backend.
# The toast must paint after the command succeeds and its state is read back.
# The speaker chip is located by its accent stripe (a 2 px wide solid
# aqua bar at the chip's left edge, unique on the bar), so the click does
# not depend on font metrics or the layout of the other applets.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.audio-before.ppm"
AUDIO_CLICK_X=$(python3 - "$ART/.audio-before.ppm" <<'PY' || true
import sys
from PIL import Image

# The audio module's accent bar: solid, 2 px wide, >= 11 px tall, the
# aqua of the dark theme (140, 192, 124).
im = Image.open(sys.argv[1]).convert("RGB")
W, H = im.size
strip = min(H, 40)
px = im.load()
targets = [(x, y) for y in range(strip) for x in range(W)
           if abs(px[x, y][0] - 140) < 30 and abs(px[x, y][1] - 192) < 30
           and abs(px[x, y][2] - 124) < 30]
seen, clusters = set(), []
for start in targets:
    if start in seen:
        continue
    stack, blob = [start], []
    seen.add(start)
    while stack:
        x, y = stack.pop()
        blob.append((x, y))
        for dx, dy in ((1,0),(-1,0),(0,1),(0,-1)):
            n = (x + dx, y + dy)
            if n in targets and n not in seen:
                seen.add(n)
                stack.append(n)
    if len(blob) >= 20:
        clusters.append(blob)
for blob in clusters:
    xs = [p[0] for p in blob]
    ys = [p[1] for p in blob]
    w = max(xs) - min(xs) + 1
    h = max(ys) - min(ys) + 1
    # the accent bar: a narrow, tall, SOLID stripe — text glyphs are
    # neither this tall nor this solid at panel sizes
    if h >= 9 and w <= 3 and len(blob) >= 18 and len(blob) >= w * h - 2:
        print((min(xs) + max(xs)) // 2 + 25)   # middle of the audio chip
        break
PY
)
if [ -z "$AUDIO_CLICK_X" ]; then
    fail "audio mute:       FAILED (audio chip not found on the bar)"
fi
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel "$AUDIO_CLICK_X" 18
# Let the toast finish its fade-in (animation.fade_ms, 200 ms by default) so
# the screenshot catches it fully opaque instead of half-faded.
sleep 0.5
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.audio-after.ppm"
if python3 - "$ART/.audio-before.ppm" "$ART/.audio-after.ppm" <<'PY'
import sys
from PIL import Image, ImageChops

before = Image.open(sys.argv[1]).convert("RGB").crop((850, 520, 1280, 760))
after = Image.open(sys.argv[2]).convert("RGB").crop((850, 520, 1280, 760))
changed = sum(ImageChops.difference(before, after).convert("L").point(
    lambda value: 255 if value > 25 else 0).histogram()[1:])
# The mute toast paints a small glass bubble whose above-noise diff
# measures ~1600 px in this crop with the default (no-blur) config —
# the earlier 2000 threshold was calibrated with the frosted blur on
# (material.blur, which is off by default) and failed without it.
raise SystemExit(0 if changed > 1200 else 1)
PY
then
    echo "audio mute toast: OK (state notification painted)"
else
    fail "audio mute toast: FAILED (no state notification was painted)"
fi
if [ -f "$FAKE_AUDIO_STATE" ]; then
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel "$AUDIO_CLICK_X" 18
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

# --- StatusNotifierItem tray ----------------------------------------
# Spawn a real SNI client (the protocol modern apps use — Electron,
# Qt6): it must register with the shell's watcher, its green IconPixmap
# must paint in the tray module, and clicking the icon must reach the
# client's Activate method (the client prints ACTIVATED).
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
    "$HERE/../Tools/sni-test" 12 >"$ART/sni-test.log" 2>&1 &
    SNI_TEST_PID=$!
    sleep 1.5                                # register + property round trip
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.sni-bar.ppm"
    SNI_CLICK_X=$(python3 - "$ART/.sni-bar.ppm" <<'PY' || true
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size
hits = []
for y in range(min(H, 40)):
    for x in range(W):
        r, g, b = px[x, y]
        if abs(r - 40) < 25 and abs(g - 230) < 25 and abs(b - 120) < 25:
            hits.append(x)
if hits:
    print((min(hits) + max(hits)) // 2)
PY
)
    if [ -n "$SNI_CLICK_X" ]; then
        echo "SNI icon:         OK (green tray icon painted at x=$SNI_CLICK_X)"
    else
        fail "SNI icon:         FAILED (no SNI tray icon on the bar)"
    fi
    if [ -n "$SNI_CLICK_X" ]; then
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            "$SNI_CLICK_X" 18
        sleep 0.5
        if grep -q ACTIVATED "$ART/sni-test.log"; then
            echo "SNI click:        OK (Activate reached the client)"
        else
            fail "SNI click:        FAILED (Activate never arrived)"
        fi
    fi
    kill "$SNI_TEST_PID" 2>/dev/null
    wait "$SNI_TEST_PID" 2>/dev/null
    rm -f "$ART/.sni-bar.ppm"
fi

# --- SNI item with both Activate and a DBusMenu ------------------------
# Left-click must preserve the application's Activate action. Right-click
# opens its DBusMenu through the native-GTK helper
# (Tools/galaxy-sni-menu, built whenever gtk+-3.0 is available, resolved
# next to the shell's own executable): the menu renders as a real
# GtkMenu under the session's GTK theme — what those applets would show
# themselves.  Without the helper the shell falls back to drawing the
# DBusMenu itself. A separate session test covers menu-only items whose
# unimplemented Activate falls back to this menu.
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
    : >"$FAKE_SYSTEMCTL_STATE"
    "$HERE/../Tools/sni-menu-test" 14 --activate \
        >"$ART/sni-menu-test.log" 2>&1 &
    SNI_MENU_PID=$!
    sleep 1.5                                # register + property round trip
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.menu-before.ppm"
    MENU_X=$(python3 - "$ART/.menu-before.ppm" <<'PY' || true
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
    if [ -n "$MENU_X" ]; then
        echo "SNI menu icon:    OK (blue tray icon painted at x=$MENU_X)"
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            "$MENU_X" 18
        sleep 0.3
        if grep -q '^ACTIVATED$' "$ART/sni-menu-test.log" &&
                ! grep -q '^LAYOUT$' "$ART/sni-menu-test.log"; then
            echo "SNI left click:   OK (Activate kept its normal behavior)"
        else
            fail "SNI left click:   FAILED (Activate was swallowed or a menu opened)"
        fi
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            "$MENU_X" 18 3
        sleep 1.0                             # helper start + GetLayout + popup
        if [ -x "$HERE/../Tools/galaxy-sni-menu" ] && \
                pgrep -f galaxy-sni-menu >/dev/null 2>&1; then
            echo "tray menu GTK:   OK (popover handed to the native-GTK helper)"
        elif [ -x "$HERE/../Tools/galaxy-sni-menu" ]; then
            fail "tray menu GTK:   FAILED (helper built but never spawned)"
        fi
        if grep -q '^EVENT opened 0$' "$ART/sni-menu-test.log"; then
            echo "tray menu:       OK (menu opened and reported its root page)"
        else
            fail "tray menu:       FAILED (the menu did not report opening)"
        fi
        if grep -q '^LAYOUT$' "$ART/sni-menu-test.log" &&
                grep -q '^ACTIVATED$' "$ART/sni-menu-test.log"; then
            echo "tray menu route: OK (left Activate and right-click menu both routed)"
        else
            fail "tray menu route: FAILED (Activate or GetLayout was not received)"
        fi
        # dismiss, then the double click: no row may fire, nothing may
        # reach the session manager, and the shell must still stand.
        # The shell's drawn menu dismisses on an outside click; the GTK
        # helper's menu is a client window with its own grabs, so the
        # helper is torn down instead (it exits on selection-done).
        pkill -f galaxy-sni-menu >/dev/null 2>&1 || true
        sleep 0.4
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at 640 700
        sleep 0.6
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            "$MENU_X" 18
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            "$MENU_X" 18
        sleep 0.8
        pkill -f galaxy-sni-menu >/dev/null 2>&1 || true
        sleep 0.4                             # its window unmaps, the scene repaints
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at 640 700
        sleep 0.3
        if ! kill -0 "$GALAXY_PID" 2>/dev/null; then
            fail "tray double click: FAILED (the shell died)"
        elif grep -q '^EVENT clicked' "$ART/sni-menu-test.log" ||
                [ -s "$FAKE_SYSTEMCTL_STATE" ]; then
            fail "tray double click: FAILED (a row was activated or a session command ran)"
        else
            echo "tray double click: OK (no row activated, no session command, shell alive)"
        fi
    else
        fail "SNI menu icon:   FAILED (no blue tray icon on the bar)"
    fi
    kill "$SNI_MENU_PID" 2>/dev/null
    wait "$SNI_MENU_PID" 2>/dev/null
    rm -f "$ART/.menu-before.ppm"
    sleep 0.5                                 # the item's slot closes

    : >"$ART/sni-menu-fallback-test.log"
    "$HERE/../Tools/sni-menu-test" 8 \
        >"$ART/sni-menu-fallback-test.log" 2>&1 &
    SNI_MENU_PID=$!
    sleep 1.5                                # register + property round trip
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
        "$MENU_X" 18
    sleep 1.0                                # UnknownMethod fallback + popup
    if grep -q '^UNKNOWN_METHOD Activate$' "$ART/sni-menu-fallback-test.log" &&
            grep -q '^EVENT opened 0$' "$ART/sni-menu-fallback-test.log"; then
        echo "menu-only fallback: OK (unimplemented Activate opened the DBusMenu)"
    else
        fail "menu-only fallback: FAILED (left-click did not open the DBusMenu)"
    fi
    pkill -f galaxy-sni-menu >/dev/null 2>&1 || true
    kill "$SNI_MENU_PID" 2>/dev/null
    wait "$SNI_MENU_PID" 2>/dev/null
    sleep 0.5

    : >"$ART/sni-item-is-menu-test.log"
    "$HERE/../Tools/sni-menu-test" 8 --item-is-menu \
        >"$ART/sni-item-is-menu-test.log" 2>&1 &
    SNI_MENU_PID=$!
    sleep 1.5                                # register + property round trip
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
        "$MENU_X" 18
    sleep 1.0                                # ItemIsMenu route + popup
    if ! grep -q '^UNKNOWN_METHOD Activate$' "$ART/sni-item-is-menu-test.log" &&
            grep -q '^EVENT opened 0$' "$ART/sni-item-is-menu-test.log"; then
        echo "ItemIsMenu route: OK (left-click opened the menu without Activate)"
    else
        fail "ItemIsMenu route: FAILED (did not open the DBusMenu directly)"
    fi
    pkill -f galaxy-sni-menu >/dev/null 2>&1 || true
    kill "$SNI_MENU_PID" 2>/dev/null
    wait "$SNI_MENU_PID" 2>/dev/null
    sleep 0.5
fi

DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" >>"$ART/galaxy.log" 2>&1 &
TEST_PID=$!
sleep 1.2                                 # let the clients map + fade in

DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/01-tiling.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --state >>"$ART/galaxy.log" 2>&1

# workspace switch (EWMH)
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 1
sleep 0.8                                 # hide + show settle
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/02-workspace2.ppm"

# --- left segment: EQUAL SPACING ---------------------------------------
# REGRESSION ("left panel segment spacing not equal"): the pills used
# a tighter 6 px inner gap than the 8 px the layout engine puts between
# the logo and the pills group, so the left segment read as two
# different rhythms.  The workspace indicator is also always pills now
# (the left-segment powerline option was removed).  At the pills'
# mid-height, panel-background runs between elements ARE the gaps:
# the gap after the logo must equal every gap between pills, and the
# count must be the workspace count (one per boundary: logo->pills
# plus pill->pill).  Inactive pill interiors show background too but
# are ~24 px wide - far outside the 5..11 px window a real gap sits
# in, as is the 14 px screen-edge margin before the logo.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.left-gap.ppm"
WS_TOTAL=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxyctl" state |
    sed -n 's/.*workspace [0-9][0-9]* of \([0-9][0-9]*\).*/\1/p' |
    head -n 1)
WS_TOTAL=${WS_TOTAL:-6}
if python3 - "$ART/.left-gap.ppm" "$WS_TOTAL" <<'PY'
import sys
from PIL import Image
from collections import Counter

im = Image.open(sys.argv[1]).convert("RGB")
strip = im.crop((0, 0, 640, 36))
px = strip.load()
# Scan row 12: above the inactive pills' number glyphs (they start
# ~y=15 and would fragment the interiors into fake short runs) and
# below the rounded corners' curvature (pill tops y=4, radius 7 ->
# straight edges from y=11).  Every gap reads a clean 8 px there.
y = 12
# the bar background colour is the strip's modal colour
mode = Counter(strip.getdata()).most_common(1)[0][0]

def is_bg(p):
    return abs(p[0]-mode[0]) <= 4 and abs(p[1]-mode[1]) <= 4 and            abs(p[2]-mode[2]) <= 4

runs = []                                 # (start, width) of bg runs
x = 0
while x < 640:
    if is_bg(px[x, y]):
        s = x
        while x < 640 and is_bg(px[x, y]):
            x += 1
        runs.append((s, x - s))
    else:
        x += 1

gaps = [w for _, w in runs if 5 <= w <= 11]
n_ws = int(sys.argv[2])                    # live workspace count
ok = len(gaps) >= 3 and len(gaps) == n_ws and max(gaps) - min(gaps) <= 1
sys.exit(0 if ok else 1)
PY
then
    echo "left spacing:   OK (equal 8 px gaps: logo->pills == pill->pill)"
else
    fail "left spacing:   FAILED (unequal gaps in the left segment)"
fi
rm -f "$ART/.left-gap.ppm"
# back to workspace 1 for the tests that follow (same state the
# removed powerline block used to leave behind)
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 0
sleep 0.5

# --- powerline STATUS style -------------------------------------------
# SIGHUP [panel] status_style = powerline: the right-segment status
# modules (sysmon, fps, clock here) must become full-height accent
# segments, and the tray's chevron must interlock with its neighbours.
# Assert (a) the sysmon orange reaches the panel's very top and bottom
# rows (module chips are 24 px tall with 6 px margins — powerline
# segments are full-height), (b) the tray icon is present, and (c) at
# the orange/aqua boundary the colours SHARE one chevron edge (orange's
# last pixel is aqua's first + 0..1 at every row, top to bottom).
SNI_POWERLINE=0
SNI_POWERLINE_PID=""
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
    "$HERE/../Tools/sni-test" 8 >"$ART/sni-powerline-test.log" 2>&1 &
    SNI_POWERLINE_PID=$!
    SNI_POWERLINE=1
    sleep 1.2
fi
cat >>"$XDG_CONFIG_HOME/galaxyshell/galaxy.conf" <<'ST_CONF'
[panel]
status_style = powerline
ST_CONF
kill -HUP "$GALAXY_PID"
sleep 1
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.st-style.ppm"
if python3 - "$ART/.st-style.ppm" "$SNI_POWERLINE" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, IH = im.size
H = 36                                # the bar: top of the screen
orange = (0xfe, 0x80, 0x19)
aqua   = (0x8e, 0xc0, 0x7c)
green  = (0x28, 0xe6, 0x78)
def near(p, t, tol=14):
    return (abs(p[0]-t[0]) < tol and abs(p[1]-t[1]) < tol and
            abs(p[2]-t[2]) < tol)
if sys.argv[2] == "1" and not any(
        near(px[x, y], green, 25) for x in range(W) for y in range(H)):
    sys.exit(1)                       # tray client did not reach the bar
# the sysmon segment: rightmost orange run on the bar
ox = [x for x in range(W-500, W) for y in (2, 18, 33)
      if near(px[x, y], orange)]
if not ox:
    sys.exit(1)                       # no orange segment at all
x0, x1 = min(ox), max(ox)
# (a) full height: orange at the bar's top and bottom rows
for y in (0, 1, H-2, H-3):
    if not any(near(px[x, y], orange) for x in range(x0, x1)):
        sys.exit(1)                   # not full-height
# (b) shared chevron at the orange -> next-segment boundary: the
# aqua (fps) segment starts right where orange's head tips end
ok = False
for y in range(0, H, 4):
    o = max((x for x in range(x0, x1 + 30) if near(px[x, y], orange)),
            default=None)
    a = min((x for x in range(x0, x1 + 30) if near(px[x, y], aqua)),
            default=None)
    if o is not None and a is not None and a <= o + 1:
        ok = True                     # shared edge at this row
if not ok:
    sys.exit(1)
# (c) the tray chevron INTERLOCKS with the following status segment:
# between the tray's SNI icon and the next accent run there may be NO
# bare panel background at any row.  (The pre-fix geometry placed the
# next segment flush at the tray window's edge: its tail notch met the
# tray's head tip only at mid-height, leaving a depth-wide wedge of
# panel background at the top AND bottom rows of the boundary — the
# "powerline is not aligned" report.  The layout now overlaps the two
# by exactly one chevron depth, one shared edge at every row.)
if sys.argv[2] == "1":
    gcol = [x for x in range(W-600, W) for y in (8, 18, 28)
            if near(px[x, y], green, 25)]
    if not gcol:
        sys.exit(1)                   # the tray client is not on the bar
    g_end = max(gcol)
    bg = (50, 48, 47)                 # the panel's own colour
    # scan only the boundary band: the icon's right edge to one chevron
    # depth past the tray window's right edge (g_end + 2*depth at the
    # 36 px bar).  Further right lies the next segment's CONTENT, whose
    # dark ink is the same colour as the panel background by design.
    for x in range(g_end + 1, min(g_end + 24, W)):
        for y in range(0, H):
            if near(px[x, y], bg, 8):
                sys.exit(1)           # a wedge of bare panel background
sys.exit(0)
PY
then
    echo "powerline status: OK (full-height segments and tray-chevron edge)"
else
    fail "powerline status: FAILED (segments or tray chevron geometry)"
fi
if [ -n "$SNI_POWERLINE_PID" ]; then
    kill "$SNI_POWERLINE_PID" 2>/dev/null
    wait "$SNI_POWERLINE_PID" 2>/dev/null
fi

# --- tray popover WHILE the powerline status style is active ------------
# REGRESSION ("systray does not work after the powerline feature; the
# popup does not show, or the shell draws it itself"): the powerline
# status round repacked the right segment around the tray chevron
# container, and no test ever exercised a tray popover with the style
# LIVE.  While status_style = powerline is still in force, a
# menu-bearing SNI item must hand its popover to the native-GTK helper
# and report its root page — exactly as it does in module mode.
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
    : >"$ART/sni-powerline-menu.log"
    "$HERE/../Tools/sni-menu-test" 14 --activate \
        >"$ART/sni-powerline-menu.log" 2>&1 &
    SNI_PL_MENU_PID=$!
    sleep 1.5                                # register + property round trip
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.pl-menu-bar.ppm"
    PL_MENU_X=$(python3 - "$ART/.pl-menu-bar.ppm" <<'PY' || true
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
    PL_POPUP_OK=no
    if [ -n "$PL_MENU_X" ]; then
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            "$PL_MENU_X" 18 3
        sleep 1.2                             # helper start + GetLayout + map
        if [ -x "$HERE/../Tools/galaxy-sni-menu" ] && \
                pgrep -f "galaxy-sni-menu [^-]" >/dev/null 2>&1 && \
                grep -q '^EVENT opened 0$' "$ART/sni-powerline-menu.log"; then
            PL_POPUP_OK=yes
        fi
        pkill -f galaxy-sni-menu >/dev/null 2>&1 || true
    fi
    kill "$SNI_PL_MENU_PID" 2>/dev/null
    wait "$SNI_PL_MENU_PID" 2>/dev/null
    if [ "$PL_POPUP_OK" = yes ]; then
        echo "powerline popup: OK (GTK helper popover with the style live)"
    elif [ -x "$HERE/../Tools/galaxy-sni-menu" ]; then
        fail "powerline popup: FAILED (no GTK popover while powerline active)"
    fi
    rm -f "$ART/.pl-menu-bar.ppm"
    sleep 0.5                                # the item's slot closes
fi

# back to module style for every test that follows
sed -i 's/^status_style = powerline$/status_style = module/' \
    "$XDG_CONFIG_HOME/galaxyshell/galaxy.conf" 2>/dev/null || true
kill -HUP "$GALAXY_PID"
sleep 0.6
rm -f "$ART/.st-style.ppm"

# launcher (synthetic Super+Space), then filter by typing
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --launch
sleep 0.6                                 # the overlay paints
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/03-launcher.ppm"

DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --type "libre"
sleep 0.5                                 # recompute + repaint the list
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/04-launcher-filtered.ppm"

DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --esc
sleep 0.3                                 # overlay unmaps

# --- real external app via the launcher's "Run:" row -------------------
# Type a command, hit Return, and the shell spawns it (/bin/sh -c); the
# app's window must then be managed and decorated like any other client.
# Switch back to workspace 1 first so the app tiles as the big master.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 0
sleep 0.8
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --launch
sleep 0.6
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --type "python3 -m tkinter"
sleep 0.3
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --enter
sleep 5                        # real app startup (python + Tk)
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/05-realapp.ppm"
# assert: 3 sample clients + the new app = 4 managed windows
CLIENTS=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --state \
         | sed -n 's/^clients: //p')
if [ "$CLIENTS" = "4" ]; then
    echo "real-app launch: OK ($CLIENTS clients managed + decorated)"
else
    fail "real-app launch: FAILED (expected 4 clients, got '$CLIENTS')"
fi

# close it with Super+Q (same WM_DELETE_WINDOW path as the title-bar button)
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --close
sleep 1
CLIENTS=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --state \
         | sed -n 's/^clients: //p')
if [ "$CLIENTS" = "3" ]; then
    echo "real-app close:  OK (back to $CLIENTS clients)"
else
    fail "real-app close:  FAILED (expected 3 clients, got '$CLIENTS')"
fi

# --- window snapping (section 7) ------------------------------------
# Super+Left must snap the focused window to the left half of the work
# area below the panel (x=8, y=panel+8, width ~= half) — asserted through
# the active client's frame geometry. Super+shift+left then snaps the
# bottom-left quarter; Super+Alt+Left nudge stays fine-grained.
GEO=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+left \
    && sleep 0.4 \
    && DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --active-geometry)
if [ -n "$GEO" ]; then
    SGX=$(echo "$GEO" | cut -d' ' -f1)
    SGY=$(echo "$GEO" | cut -d' ' -f2)
    SGW=$(echo "$GEO" | cut -d' ' -f3)
    if [ "$SGX" -le 16 ] && [ "$SGY" -ge 36 ] && [ "$SGY" -le 52 ] &&
       [ "$SGW" -ge 600 ] && [ "$SGW" -le 680 ]; then
        echo "snap left half:  OK (frame at ${GEO})"
    else
        fail "snap left half:  FAILED (frame at ${GEO}, expected x<=16 w~632)"
    fi

    QUARTER=$(DISPLAY="$DISPLAY_ID" \
        "$HERE/../Tools/galaxy-test" --key super+shift+left \
        && sleep 0.4 \
        && DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" \
            --active-geometry)
    QW=$(echo "$QUARTER" | cut -d' ' -f3)
    QH=$(echo "$QUARTER" | cut -d' ' -f4)
    if [ "$QW" -ge 600 ] && [ "$QW" -le 680 ] && [ "$QH" -ge 360 ] \
            && [ "$QH" -le 390 ]; then
        echo "snap quarter:    OK (${QUARTER})"
    else
        fail "snap quarter:    FAILED (${QUARTER}, expected ~632x374)"
    fi

    # The frame's visible lower-right border is itself a real resize hit
    # target.  Dragging it must grow the frame without needing Super.
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --resize-active 64 24
    sleep 0.4
    RESIZED=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" \
        --active-geometry)
    RW=$(echo "$RESIZED" | cut -d' ' -f3)
    RH=$(echo "$RESIZED" | cut -d' ' -f4)
    if [ "$RW" -ge $((QW + 55)) ] && [ "$RW" -le $((QW + 73)) ] \
            && [ "$RH" -ge $((QH + 15)) ] && [ "$RH" -le $((QH + 33)) ]; then
        echo "edge resize:      OK (${RESIZED})"
    else
        fail "edge resize:      FAILED (${RESIZED}, before ${QUARTER})"
    fi
else
    fail "snap left half:  FAILED (no active window geometry)"
fi

# --- fullscreen geometry (section 7) ---------------------------------
# Fullscreen bypasses size hints and fills the entire screen, rather than
# reserving panel/taskbar work areas and leaving rounded frame edges exposed.
FULL=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+f \
    && sleep 0.3 \
    && DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --active-geometry)
if [ "$FULL" = "0 0 1280 800" ]; then
    echo "fullscreen:      OK (frame at ${FULL})"
else
    fail "fullscreen:      FAILED (frame at '${FULL}', expected 0 0 1280 800)"
fi
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+f
sleep 0.3

# --- per-window opacity (section 7) ---------------------------------
# A transset-style 30% _NET_WM_WINDOW_OPACITY on the active client must
# visibly dim its tile in the next frame.  The sample clients are painted
# in near-wallpaper shades (the glass theme), where dimming moves too few
# pixels to count, so the target is a solid bright client of our own,
# tiled as the master right under the measured crop.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --solid 480 420 ff00ff 5000 &
SOLID_PID=$!
sleep 1.4                                 # map, manage, pop in
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+left
sleep 0.4                                 # the left-half tile, certainly
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.op-before.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --opacity 30
sleep 0.5
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.op-after.ppm"
if python3 - "$ART/.op-before.ppm" "$ART/.op-after.ppm" <<'PY'
import sys
from PIL import Image
before = Image.open(sys.argv[1]).convert("RGB").crop((10, 50, 620, 420))
after = Image.open(sys.argv[2]).convert("RGB").crop((10, 50, 620, 420))
darkened = sum(1 for pb, pa in zip(before.getdata(), after.getdata())
               if sum(pa) < sum(pb) - 45)
raise SystemExit(0 if darkened > 3000 else 1)
PY
then
    echo "window opacity:  OK (30% dimmed the client tile)"
else
    fail "window opacity:  FAILED (no visible dimming)"
fi
rm -f "$ART/.op-before.ppm" "$ART/.op-after.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --opacity 100
wait "$SOLID_PID" 2>/dev/null
sleep 0.6                                 # its close fade-out settles

# --- translucent selection box (section 7) ---------------------------
# A 32-bit ARGB client and a plain 24-bit one, each painted with a 50%
# blue "rubber band" (the shape a file manager draws when selecting
# multiple files): the band must still composite as a 50% blend through
# the shell's frame decoration and compositor — (127,127,255)-ish, not
# opaque blue.  Locks the translucency against a regression that would
# turn client alpha opaque.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/selbox-test" >/dev/null 2>&1 &
SELBOX_PID=$!
sleep 1.6                                 # map + band fill window
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.selbox.ppm"
if python3 - "$ART/.selbox.ppm" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()

# Geometry-independent: the rubber bands blend 50% blue over white —
# (127,127,255)-ish, r == g — wherever the WM tiled the two client
# windows.  A band gone opaque would paint pure blue (r,g very low);
# the sample clients' own blue tint (r != g) is not in either class.
blended = 0
opaque = 0
for y in range(0, im.size[1], 3):
    for x in range(0, im.size[0], 3):
        r, g, b = px[x, y]
        if b < 230:
            continue                # not blue enough to be the band
        if 105 <= r <= 150 and 105 <= g <= 150 and abs(r - g) <= 10:
            blended += 1            # the translucent band
        elif r <= 70 and g <= 70:
            opaque += 1             # an OPAQUE band pixel: regression
raise SystemExit(0 if blended >= 60 and opaque == 0 else 1)
PY
then
    echo "selection box:    OK (50% rubber band stays translucent)"
else
    fail "selection box:    FAILED (band rendered opaque)"
fi
wait "$SELBOX_PID" 2>/dev/null
rm -f "$ART/.selbox.ppm"

# back to workspace 1; clear the screen (the earlier fullscreen test
# client may still cover the bar in captures) with show-desktop, then
# the calendar popup via the panel clock click
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 0
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+d
sleep 0.8
# locate the clock's orange time text: the rightmost orange run on
# the now-unobstructed bar
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.clock-bar.ppm"
CLOCK_X=$(python3 - "$ART/.clock-bar.ppm" <<'PY' || true
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size
cols = {}
for y in range(min(H, 36)):
    for x in range(W - 1, 1000, -1):
        r, g, b = px[x, y]
        if r > 200 and 90 < g < 180 and b < 90:
            cols[x] = cols.get(x, 0) + 1
xs = sorted(cols)
runs = []
for x in xs:
    if runs and x - runs[-1][1] <= 2:
        runs[-1] = (runs[-1][0], x)
    else:
        runs.append((x, x))
wide = [r for r in runs if r[1] - r[0] >= 4]
print((wide[-1][0] + wide[-1][1]) // 2 if wide else "")
PY
)
if [ -z "$CLOCK_X" ]; then
    fail "calendar popup:  FAILED (clock time text not found on the bar)"
else
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel "$CLOCK_X" 18
    sleep 0.5                                 # the card maps below the bar
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/06-osd.ppm"
    if python3 - "$ART/06-osd.ppm" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
W, H = im.size
region = im.crop((W - 340, 40, W, 340))
ink = sum(1 for r, g, b in region.getdata()
          if r > 200 and 90 < g < 180 and b < 90)
raise SystemExit(0 if ink > 15 else 1)
PY
    then
        echo "calendar popup:  OK (card + today highlight painted)"
    else
        fail "calendar popup:  FAILED (the month card did not paint)"
    fi
    # a press outside the card (the empty middle of the bar)
    # closes it through the popup's pointer grab
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel 640 18
    sleep 0.3
fi

# --- notification center (Sec 6): the bell chip's popup ---------------
# the pinned bell chip sits immediately LEFT of the clock chip
if [ -n "$CLOCK_X" ]; then
    # Locate both chips by their module-box surfaces on row y=9 —
    # above the bell glyph and the accent rails (y >= 10) and below
    # the boxes' rounded top corners' strongest blend, so the runs are
    # pure box fill.  The run containing CLOCK_X is the clock chip;
    # the run left of it is the bell chip.  Regression guard (the
    # "notification and time/calendar collided" bug): the bell chip
    # must paint exactly the 36 px slot its width() hook reported
    # (~30 after edge antialiasing).  The old hardcoded 56 px box
    # overhung its slot, its right part was clipped by the clock box,
    # and it read ~41 px wide with the chips touching.
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.nc-bar.ppm"
    NC_GEO=$(python3 - "$ART/.nc-bar.ppm" "$CLOCK_X" <<'PY' || true
import sys
from PIL import Image

im = Image.open(sys.argv[1]).convert("RGB")
clock_x = int(sys.argv[2])
W, H = im.size
strip = im.crop((0, 0, W, min(H, 36)))
px = strip.load()
def is_box(p):                       # the module raised surface
    return abs(p[0]-59) <= 3 and abs(p[1]-54) <= 3 and abs(p[2]-52) <= 3
y = 9
runs, x = [], 0
while x < W:
    if is_box(px[x, y]):
        s = x
        while x < W and is_box(px[x, y]):
            x += 1
        if x - s >= 8:
            runs.append((s, x))
    else:
        x += 1
clock_run = next(((s, e) for s, e in runs if s <= clock_x < e), None)
if not clock_run:
    print("")
    raise SystemExit
prev = [(s, e) for s, e in runs if e <= clock_run[0]]
if not prev:
    print("")
    raise SystemExit
bell_run = prev[-1]
gap = clock_run[0] - bell_run[1]
bell_w = bell_run[1] - bell_run[0]
clock_w = clock_run[1] - clock_run[0]
ok = 24 <= bell_w <= 34 and 5 <= gap <= 20 and clock_w <= 115
print(f"{(bell_run[0]+bell_run[1])//2} {gap} {bell_w} {clock_w} {1 if ok else 0}")
PY
)
    NC_CENTER=$(echo "$NC_GEO" | cut -d' ' -f1)
    NC_GAP=$(echo "$NC_GEO" | cut -d' ' -f2)
    NC_BELLW=$(echo "$NC_GEO" | cut -d' ' -f3)
    NC_CLKW=$(echo "$NC_GEO" | cut -d' ' -f4)
    NC_OK=$(echo "$NC_GEO" | cut -d' ' -f5)
    if [ "$NC_OK" = "1" ]; then
        echo "bell-clock gap:   OK (bell ${NC_BELLW}px, gap ${NC_GAP}px, clock ${NC_CLKW}px)"
    else
        fail "bell-clock gap:   FAILED (bell ${NC_BELLW}px, gap ${NC_GAP}px, clock ${NC_CLKW}px — chips collide)"
    fi
    if [ -n "$NC_CENTER" ]; then
        BELL_X="$NC_CENTER"
    else
        BELL_X=$((CLOCK_X - 95))
    fi
    rm -f "$ART/.nc-bar.ppm"
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.nc-before.ppm"
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel "$BELL_X" 18
    sleep 0.9                    # the slide-in animation must finish too
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.nc-after.ppm"
    if python3 - "$ART/.nc-before.ppm" "$ART/.nc-after.ppm" <<'PY'
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert("L")
b = Image.open(sys.argv[2]).convert("L")
diff = ImageChops.difference(a, b).point(lambda v: 255 if v > 25 else 0)
W, H = a.size
region = diff.crop((W - 400, 36, W, H))
ink = sum(1 for v in region.getdata() if v)
raise SystemExit(0 if ink > 3000 else 1)
PY
    then
        echo "notification ctr: OK (history popup painted below the bar)"
    else
        fail "notification ctr: FAILED (the bell popup did not paint)"
    fi
    # dismiss the center the same way (press outside the card)
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel 640 18
    sleep 0.3
fi
# bring the windows back: exactly ONE toggle, closing the ONE that
# cleared the screen before the calendar test
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+d
sleep 0.8

# --- show desktop (Sec 7): Super+D minimizes everything, and back -----
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+d
sleep 0.8                                  # the genie warps must land
SHOW_STATE=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --state)
SHOW_MIN=$(printf '%s\n' "$SHOW_STATE" | sed -n 's/^minimized: //p')
SHOW_CLI=$(printf '%s\n' "$SHOW_STATE" | sed -n 's/^clients: //p')
if [ -n "$SHOW_MIN" ] && [ -n "$SHOW_CLI" ] && [ "$SHOW_MIN" = "$SHOW_CLI" ] && [ "$SHOW_CLI" -gt 0 ]; then
    echo "show desktop:    OK (all $SHOW_CLI windows minimized)"
else
    fail "show desktop:    FAILED (minimized=$SHOW_MIN clients=$SHOW_CLI)"
fi
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+d
sleep 0.8
BACK_STATE=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --state)
BACK_MIN=$(printf '%s\n' "$BACK_STATE" | sed -n 's/^minimized: //p')
if [ "$BACK_MIN" = "0" ]; then
    echo "show desktop off: OK (every window restored)"
else
    fail "show desktop off: FAILED (minimized=$BACK_MIN after toggle back)"
fi

# The pinned rightmost session applet opens its native dropdown; assert
# that the menu actually paints, then toggle it closed again.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.session-before.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel 1250 18
sleep 0.2
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/14-session-menu.ppm"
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
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel 1250 18
rm -f "$ART/.session-before.ppm"

# Sleep runs immediately; a fake systemctl records the request, proving
# the async poller accepted the action rather than reporting a start failure.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel 1250 18
sleep 0.2
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at 1200 85
sleep 0.5
if [ -s "$FAKE_SYSTEMCTL_STATE" ] &&
        grep -q '^suspend$' "$FAKE_SYSTEMCTL_STATE"; then
    echo "session action:   OK (async systemctl request started)"
else
    fail "session action:   FAILED (request did not start)"
fi

# Restart requires confirmation and runs systemctl reboot.
: >"$FAKE_SYSTEMCTL_STATE"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel 1250 18
sleep 0.2
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at 1200 200
sleep 0.2
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at 1200 130
sleep 0.5
if [ -s "$FAKE_SYSTEMCTL_STATE" ] &&
        grep -q '^reboot$' "$FAKE_SYSTEMCTL_STATE"; then
    echo "session restart:  OK (confirmed systemctl reboot request)"
else
    fail "session restart:  FAILED (request did not start)"
fi

# --- settings GUI (opened by the standalone galaxy-settings app) -------
# The .desktop entry runs Tools/galaxy-settings, which asks the shell
# over the _GALAXY_COMMAND root ClientMessage to open the dialog (the
# same window Super+S toggles).  Asserted: the frame with the dialog
# must differ substantially from the frame without it; Esc closes it.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.set-before.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-settings"
rc=$?
sleep 0.6                                 # the dialog paints
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/10-settings.ppm"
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

# --- Settings: Save, then Esc must still close the dialog --------------
# (regression: after clicking Save the dialog ignored Esc — its key
# routing depended on the input focus, which anything could reset; the
# dialog is modal now and holds the keyboard grab for its whole lifetime.)
# The Save button is the orange (primary) fill in the dialog's footer
# band of the open dialog frame (the only solid-primary chip down there).
SAVE_XY=$(python3 - "$ART/10-settings.ppm" <<'PY' || true
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size
hits = []
for y in range(H - 110, H - 25):        # the dialog's footer band
    for x in range(300, 1100):
        r, g, b = px[x, y]
        if abs(r - 0xfe) < 20 and abs(g - 0x80) < 20 and abs(b - 0x19) < 20:
            hits.append((x, y))
if hits:
    xs = [p[0] for p in hits]; ys = [p[1] for p in hits]
    print(f"{(min(xs) + max(xs)) // 2} {(min(ys) + max(ys)) // 2}")
PY
)
if [ -n "${SAVE_XY:-}" ]; then
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
        ${SAVE_XY% *} ${SAVE_XY#* }
    sleep 0.5                                # the "saved to galaxy.conf" OSD
    echo "settings save:  OK (Save clicked at ${SAVE_XY% *},${SAVE_XY#* })"
else
    fail "settings save:  FAILED (Save button not found on the frame)"
fi

# --- Settings persistence: a change must reach galaxy.conf ITSELF ------
# REGRESSION ("selecting powerline as the right panel style does not
# save to galaxy.conf; it resets every time I log out"): changes used
# to apply live but were persisted only by an explicit Save click — a
# session ended any other way reverted the pick on the next login.
# Now every change auto-saves.  The Status style row is the dialog's
# LAST row: its selected chip ("Modules", primary-container fill) is
# the lowest such band in the right column; click the chip to its
# right ("Powerline") and the file itself must say powerline — with no
# Save click in between.  Click back so the rest of the run stays in
# module mode.
# Simulate a first-run XDG config home: Settings must create the whole
# parent path itself before autosaving the style.
rm -rf "$XDG_CONFIG_HOME"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.set-chips.ppm"
ST_CHIP=$(python3 - "$ART/.set-chips.ppm" <<'PY' || true
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size
def is_fill(p):
    return (abs(p[0]-0x50) < 14 and abs(p[1]-0x49) < 14 and
            abs(p[2]-0x45) < 14)
best = None                     # (y, x0, x1) — the LOWEST wide band
for y in range(H - 140, 40, -1):
    x = 500
    while x < 1100:
        if is_fill(px[x, y]):
            x0 = x
            while x < 1100 and is_fill(px[x, y]):
                x += 1
            if x - x0 >= 30 and (best is None or y > best[0]):
                best = (y, x0, x)
        else:
            x += 1
    if best:
        break
if best:
    print(f"{best[1]} {best[2]} {best[0]}")
PY
)
ST_PERSIST_OK=no
if [ -n "${ST_CHIP:-}" ]; then
    ST_X0=${ST_CHIP% *}; ST_TMP=${ST_CHIP#* }
    ST_X1=${ST_TMP% *}
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
        $((ST_X1 + 35)) ${ST_CHIP##* }
    sleep 0.8                                # live apply + auto-save
    if grep -q '^status_style = powerline$' \
            "$XDG_CONFIG_HOME/galaxyshell/galaxy.conf" 2>/dev/null; then
        ST_PERSIST_OK=yes
    fi
    # Duplicate section/key entries must not let a later stale value win
    # at the next startup. Save again and require one canonical setting.
    printf '\n[panel]\nstatus_style = module\n' \
        >>"$XDG_CONFIG_HOME/galaxyshell/galaxy.conf"
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
        ${SAVE_XY% *} ${SAVE_XY#* }
    sleep 0.5
    if [ "$(grep -c '^status_style = powerline$' \
            "$XDG_CONFIG_HOME/galaxyshell/galaxy.conf" 2>/dev/null || true)" \
            -ne 1 ] ||
            grep -q '^status_style = module$' \
                "$XDG_CONFIG_HOME/galaxyshell/galaxy.conf"; then
        ST_PERSIST_OK=no
    fi
    # back to Modules for the rest of the run (this auto-saves too)
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.set-chips2.ppm"
    ST_CHIP2=$(python3 - "$ART/.set-chips2.ppm" <<'PY' || true
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size
def is_fill(p):
    return (abs(p[0]-0x50) < 14 and abs(p[1]-0x49) < 14 and
            abs(p[2]-0x45) < 14)
best = None
for y in range(H - 140, 40, -1):
    x = 500
    while x < 1100:
        if is_fill(px[x, y]):
            x0 = x
            while x < 1100 and is_fill(px[x, y]):
                x += 1
            if x - x0 >= 30 and (best is None or y > best[0]):
                best = (y, x0, x)
        else:
            x += 1
    if best:
        break
if best:
    print(f"{best[1]} {best[2]} {best[0]}")
PY
)
    if [ -n "${ST_CHIP2:-}" ]; then
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            $(( ${ST_CHIP2%% *} - 35 )) ${ST_CHIP2##* }
        sleep 0.8
    fi
    rm -f "$ART/.set-chips.ppm" "$ART/.set-chips2.ppm"
fi
if [ "$ST_PERSIST_OK" = yes ]; then
    echo "settings persist: OK (Status style auto-saved to galaxy.conf)"
else
    fail "settings persist: FAILED (powerline pick never reached galaxy.conf)"
fi

# --- Settings wallpaper choice (the Backdrop row) ----------------------
# REGRESSION (the wallpaper was stuck on Tech): the four Backdrop chips
# are wider than the label gutter, so the gutter guard DROPPED the whole
# choice group — the row painted a label and nothing clickable.  The row
# now stacks (label line, chips line below, left-anchored), and one click
# on "Nebula" must switch the backdrop live.  Switch to the empty
# workspace first so the backdrop is actually visible (tiled clients
# cover it on workspace 1), then compare the margin beside the dialog.
# The Backdrop chips are LOCATED, not hardcoded: the selected chip
# ("Tech") is the accent-filled (primary-container) rounded block in
# the dialog's left column; "Nebula" is the chip that follows it.
# Hardcoded y broke when a new settings row changed the dialog's
# column split.  Click "Tech" again afterwards so the rest of the run
# keeps the default backdrop.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 1
sleep 0.4
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.wp-before.ppm"
WP_CHIP=$(python3 - "$ART/.wp-before.ppm" <<'WPPY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.load()
W, H = im.size
def is_accent(p):
    # selected-chip fill (default theme primary container #504945)
    # with a small tolerance for the dialog's translucent backdrop
    return (abs(p[0]-0x50) < 14 and abs(p[1]-0x49) < 14 and
            abs(p[2]-0x45) < 14)
# The Backdrop row STACKS: its chips render on their own line,
# left-anchored at the dialog column's left edge, so the selected
# "Tech" chip is the accent-filled run whose x0 sits in the LEFT part
# of a column (x < 450).  Other selected choice chips (titlebar
# "Top", time format, workspace style) sit after their label gutter
# (x >= 500), and toggles are tiny — neither matches.
best = None                     # (y, accent_x0, accent_x1)
for y in range(40, H - 80):
    x = 240
    while x < 450:
        if is_accent(px[x, y]):
            x0 = x
            while x < 450 and is_accent(px[x, y]):
                x += 1
            # min 24, not 40: the chips have rounded corners, and on
            # the group's TOP edge row the first chip ("Tech") reads a
            # couple of px narrower each side — a 40 floor made the
            # scan skip it and click relative to the SECOND chip.
            if 24 <= x - x0 <= 90:
                best = (y, x0, x)
                break
        else:
            x += 1
    if best:
        break
if not best:
    sys.exit(1)
y, x0, x1 = best
ymid = y + 11                  # the band's top row + half a chip
print(x1 + 42, ymid)           # "Nebula" centre (8 px gap + half)
WPPY
)
if [ -n "${WP_CHIP:-}" ]; then
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
        ${WP_CHIP% *} ${WP_CHIP#* }
else
    fail "wallpaper choice: FAILED (Backdrop chips not found in the dialog)"
fi
sleep 0.9                                 # regenerate + repaint the base
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/11-wallpaper-choice.ppm"
if python3 - "$ART/.wp-before.ppm" "$ART/11-wallpaper-choice.ppm" <<'PY'
import sys
from PIL import Image, ImageChops
before = Image.open(sys.argv[1]).convert("RGB")
after = Image.open(sys.argv[2]).convert("RGB")
box = (0, 100, 240, 700)       # left margin, clear of dialog and bars
diff = ImageChops.difference(before.crop(box), after.crop(box)).convert("L")
changed = sum(1 for v in diff.getdata() if v > 24)
sys.exit(0 if changed > 5000 else 1)
PY
then
    echo "wallpaper choice: OK (the Nebula chip switched the backdrop live)"
else
    fail "wallpaper choice: FAILED (the backdrop did not change)"
fi
rm -f "$ART/.wp-before.ppm"
if [ -n "${WP_CHIP:-}" ]; then
    DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
        $(( ${WP_CHIP% *} - 65 )) ${WP_CHIP#* }
fi
sleep 0.9                                 # back to Tech for the rest of the run
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 0
sleep 0.4                                 # back to the tiled clients
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --esc
sleep 0.3
# the dialog must be GONE after that Esc (the Save click happened before
# the wallpaper round trip — see the "Settings: Save" block above)
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/10b-settings-closed.ppm"
if python3 - "$ART/10-settings.ppm" "$ART/10b-settings-closed.ppm" <<'PY'
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert("RGB")
b = Image.open(sys.argv[2]).convert("RGB")
w, h = a.size
box = (w // 4, h // 4, 3 * w // 4, 3 * h // 4)   # the dialog region
diff = ImageChops.difference(a.crop(box), b.crop(box)).convert("L")
changed = sum(1 for v in diff.getdata() if v > 24)
sys.exit(0 if changed > 4000 else 1)      # the dialog left the screen
PY
then
    echo "settings close:  OK (Esc closed the dialog after Save)"
else
    fail "settings close:  FAILED (Esc left the dialog open after Save)"
fi

# --- taskbar + the Compiz-style minimize genie ------------------------
# 08: the dock at the bottom — one icon button per window of the
# current workspace (the sample clients publish _NET_WM_ICON).
# Let the OSD bubble run out its 4 s lifetime + 700 ms fade-out first,
# so this frame shows the taskbar alone instead of the bubble again.
sleep 5
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/08-taskbar.ppm"

# 09: Super+I funnels the focused master into its taskbar button;
# the screenshot catches the genie mid-flight (~0.42 s warp) and the
# state is asserted after it lands: one window iconic, still managed.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --minimize
sleep 0.25                                 # mid-genie
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/09-minimize.ppm"
sleep 0.6                                  # the genie lands + retile
MINI=$(DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --state \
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
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" >>"$ART/galaxy-fallback.log" 2>&1 &
TEST_PID=$!
sleep 1
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/07-fallback.ppm"

kill "$TEST_PID" 2>/dev/null              # end of the fallback run
kill "$GALAXY_PID" 2>/dev/null
wait "$TEST_PID" 2>/dev/null
wait "$GALAXY_PID" 2>/dev/null

# --- narrow screen: 3-segment layout + overflow popover ---------------
# A 640 px bar cannot fit both side segments, so the layout engine
# sheds the innermost right-segment applet (sysmon) into the popover
# and shows a chevron.  To keep the assertion deterministic across
# text engines (Xft and Pango measure slightly differently), the run
# gets its own XDG_CONFIG_HOME with a deliberately wide clock, so the
# right segment provably cannot fit.  Asserted: the chevron chip is
# really painted, the popover opens on click (pixel diff below the
# bar), and the chevron toggles it closed again.
NARROW_ID=":94"
mkdir -p "$ART/xdg/galaxyshell"
cat >"$ART/xdg/galaxyshell/galaxy.conf" <<'NARROW_CONF'
[clock]
date_format = %A %d %B
time_format = %H:%M:%S
[windows]
titlebar_position = left
[gtk]
theme = NarrowTest-Dark
follow_theme = false
NARROW_CONF
Xvfb "$NARROW_ID" -screen 0 640x480x24 -nolisten tcp \
    >"$ART/xvfb-narrow.log" 2>&1 &
XVFB_PID=$!
for _ in $(seq 1 50); do
    if DISPLAY="$NARROW_ID" timeout 2 "$HERE/../Tools/xshot" \
            "$ART/.probe.ppm" >/dev/null 2>&1; then
        rm -f "$ART/.probe.ppm"
        break
    fi
    sleep 0.1
done
XDG_CONFIG_HOME="$ART/xdg" DISPLAY="$NARROW_ID" "$HERE/../galaxy" \
    >"$ART/galaxy-narrow.log" 2>&1 &
GALAXY_PID=$!
sleep 1
# The XSETTINGS publication must follow the CONFIG, not the compiled
# default: this run's [gtk] theme is NarrowTest-Dark, so Net/ThemeName
# has to say exactly that (follow_theme=false keeps the shell's own
# palette Gruvbox — the chevron assertions below depend on it).
if DISPLAY="$NARROW_ID" "$HERE/xsettings-test" "NarrowTest-Dark"; then
    echo "XSETTINGS follows config: OK ([gtk] theme published)"
else
    fail "XSETTINGS follows config: FAILED (published theme != configured)"
fi
DISPLAY="$NARROW_ID" "$HERE/../Tools/galaxy-test" >>"$ART/galaxy-narrow.log" 2>&1 &
TEST_PID=$!
sleep 1.2
DISPLAY="$NARROW_ID" "$HERE/../Tools/xshot" "$ART/11-narrow-bar.ppm"
LEFT_OFFSET=$(DISPLAY="$NARROW_ID" "$HERE/../Tools/galaxy-test" \
    --active-client-offset)
LEFT_X=$(echo "$LEFT_OFFSET" | cut -d' ' -f1)
LEFT_Y=$(echo "$LEFT_OFFSET" | cut -d' ' -f2)
if [ "$LEFT_X" = "30" ] && [ "$LEFT_Y" = "8" ]; then
    echo "left titlebar:    OK (client inset $LEFT_OFFSET)"
else
    fail "left titlebar:    FAILED (client inset $LEFT_OFFSET)"
fi

# A client configuration request must not move the child inside its
# frame. Issue one through the test helper and verify the inset remains
# exactly the configured left-titlebar offset.
DISPLAY="$NARROW_ID" "$HERE/../Tools/galaxy-test" --move-active-client 73 91
sleep 0.3
ANCHOR_OFFSET=$(DISPLAY="$NARROW_ID" "$HERE/../Tools/galaxy-test" \
    --active-client-offset)
ANCHOR_X=$(echo "$ANCHOR_OFFSET" | cut -d' ' -f1)
ANCHOR_Y=$(echo "$ANCHOR_OFFSET" | cut -d' ' -f2)
if [ "$ANCHOR_X" = "30" ] && [ "$ANCHOR_Y" = "8" ]; then
    echo "client anchor:    OK (move request denied)"
else
    fail "client anchor:    FAILED (client inset $ANCHOR_OFFSET)"
fi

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
DISPLAY="$NARROW_ID" "$HERE/../Tools/galaxy-test" --click-panel "$CHEVX" 18
sleep 0.5                                 # the strip slides out
DISPLAY="$NARROW_ID" "$HERE/../Tools/xshot" "$ART/12-popover.ppm"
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
DISPLAY="$NARROW_ID" "$HERE/../Tools/galaxy-test" --click-panel "$CHEVX" 18
sleep 0.7                                 # slide home + unmap
DISPLAY="$NARROW_ID" "$HERE/../Tools/xshot" "$ART/13-popover-closed.ppm"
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

# A hidden popover retains its old hit regions until it is repainted.
# Clicking the pinned session applet must still route to that applet
# after the panel refreshes its hit-region table.
DISPLAY="$NARROW_ID" "$HERE/../Tools/galaxy-test" --click-panel 609 18
sleep 0.2
DISPLAY="$NARROW_ID" "$HERE/../Tools/xshot" "$ART/.session-after-popover.ppm"
if python3 - "$ART/13-popover-closed.ppm" "$ART/.session-after-popover.ppm" <<'PY'
import sys
from PIL import Image
a = Image.open(sys.argv[1]).convert("RGB")
b = Image.open(sys.argv[2]).convert("RGB")
box = (390, 36, 640, 205)
pa = a.crop(box).tobytes()
pb = b.crop(box).tobytes()
diff = sum(abs(x - y) for x, y in zip(pa, pb)) / len(pa)
sys.exit(0 if diff > 3.0 else 1)
PY
then
    echo "panel click route: OK (session applet survives hidden popover regions)"
else
    fail "panel click route: FAILED (session applet click was misrouted)"
fi
DISPLAY="$NARROW_ID" "$HERE/../Tools/galaxy-test" --click-panel 609 18
rm -f "$ART/.session-after-popover.ppm"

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
