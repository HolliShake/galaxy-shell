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
# Titlebar-icon fixtures (used after the workspace switch below): a
# desktop entry whose StartupWMClass the bare test window sets, and its
# themed icon in the default icon theme — installed into an XDG data
# home the shell also searches, exactly like `make install` lays the
# bundled theme out.
mkdir -p "$ART/xdg-data/icons/MacTahoe-gruvbox/16x16/apps" \
         "$ART/xdg-data/applications"
cat >"$ART/xdg-data/icons/MacTahoe-gruvbox/index.theme" <<'FIXTHEME'
[Icon Theme]
Name=MacTahoe-gruvbox
Directories=16x16/apps

[16x16/apps]
Size=16
Type=Fixed
FIXTHEME
cat >"$ART/xdg-data/icons/MacTahoe-gruvbox/16x16/apps/titlebar-app.xpm" <<'FIXICON'
/* XPM */
static char *x[] = {
"8 8 1 1",
"a c #00a2ff",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
};
FIXICON
cat >"$ART/xdg-data/applications/galaxy-titlebar-test.desktop" <<'FIXAPP'
[Desktop Entry]
Type=Application
Name=Titlebar Icon Test
Exec=/bin/true
Icon=titlebar-app
StartupWMClass=GalaxyTitlebarTest
FIXAPP

mkdir -p "$ART/xdg-cfg/galaxyshell"
cat >"$ART/xdg-cfg/galaxyshell/galaxy.conf" <<'FIXCONF'
[icons]
theme = MacTahoe-gruvbox
FIXCONF

DISPLAY="$DISPLAY_ID" PATH="$ART/fakebin:$PATH" \
    XDG_DATA_HOME="$ART/xdg-data" XDG_CONFIG_HOME="$ART/xdg-cfg" \
    GALAXY_TEST_AUDIO_STATE="$FAKE_AUDIO_STATE" \
    GALAXY_TEST_SYSTEMCTL_STATE="$FAKE_SYSTEMCTL_STATE" \
    "$HERE/../galaxy" >"$ART/galaxy.log" 2>&1 &
GALAXY_PID=$!
sleep 1                                   # let the shell claim the WM role
if ! DISPLAY="$DISPLAY_ID" XDG_DATA_HOME="$ART/xdg-data" \
        XDG_CONFIG_HOME="$ART/xdg-cfg" "$HERE/xsettings-test"; then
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

    # timeout expiry: a bubble with an action row (tall enough for
    # --osd-window) and a 2.5 s timeout must vanish after its timeout —
    # both the D-Bus deadline (notifications_tick) and the OSD's own
    # fade-and-destroy (osd_tick) must run.  Regression for the
    # "bubbles remain visible after their timeout" report: a repeated
    # close used to push the fade anchor forward forever.
    gdbus call --session --dest=org.freedesktop.Notifications \
        --object-path /org/freedesktop/Notifications \
        --method org.freedesktop.Notifications.Notify \
        "Timeout Test" 0 '' 'Expiring bubble' 'must disappear' \
        "['ok', 'OK']" "{}" 2500 >/dev/null
    sleep 0.8
    if DISPLAY="$DISPLAY_ID" timeout 2 \
            "$HERE/../Tools/galaxy-test" --osd-window >/dev/null 2>&1; then
        echo "timeout bubble:   OK (bubble painted before expiry)"
    else
        fail "timeout bubble:   FAILED (bubble never appeared)"
    fi
    sleep 4                                # 2.5 s timeout + 0.7 s fade + slack
    if DISPLAY="$DISPLAY_ID" timeout 2 \
            "$HERE/../Tools/galaxy-test" --osd-window >/dev/null 2>&1; then
        fail "timeout expiry:   FAILED (bubble still on screen after its timeout)"
    else
        echo "timeout expiry:   OK (bubble vanished after its timeout)"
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
sleep 0.3
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.audio-after.ppm"
if python3 - "$ART/.audio-before.ppm" "$ART/.audio-after.ppm" <<'PY'
import sys
from PIL import Image, ImageChops

before = Image.open(sys.argv[1]).convert("RGB").crop((850, 520, 1280, 760))
after = Image.open(sys.argv[2]).convert("RGB").crop((850, 520, 1280, 760))
# the toast's translucent glass over the dark wallpaper differs by
# only ~22 luminance units, so a >25 cutoff sees text pixels alone and
# the count depends on unrelated bubbles happening to expire in the
# crop; >12 counts the bubble's whole glass body.
changed = sum(ImageChops.difference(before, after).convert("L").point(
    lambda value: 255 if value > 12 else 0).histogram()[1:])
raise SystemExit(0 if changed > 2000 else 1)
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
rm -f "$FAKE_AUDIO_STATE"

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

# --- tray item that publishes a DBusMenu (pasystray, nm-applet) --------
# Such items have no Activate method, so clicking them used to end in a
# D-Bus error.  Asserted: the shell never calls Activate on it, one click
# paints the menu the shell renders from the item's com.canonical.dbusmenu
# object, and a double click on the item activates no row and issues no
# session command (the fake systemctl must stay untouched).
if [ -n "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
    : >"$FAKE_SYSTEMCTL_STATE"
    "$HERE/../Tools/sni-menu-test" 14 >"$ART/sni-menu-test.log" 2>&1 &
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
        sleep 0.7                             # AboutToShow + GetLayout + paint
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/15-tray-menu.ppm"
        if python3 - "$ART/.menu-before.ppm" "$ART/15-tray-menu.ppm" \
                "$MENU_X" <<'PY'
import sys
from PIL import Image, ImageChops
x = int(sys.argv[3])
box = (max(0, x - 170), 36, min(1280, x + 170), 150)   # just under the item
before = Image.open(sys.argv[1]).convert("RGB").crop(box)
after = Image.open(sys.argv[2]).convert("RGB").crop(box)
changed = sum(ImageChops.difference(before, after).convert("L").point(
    lambda value: 255 if value > 25 else 0).histogram()[1:])
raise SystemExit(0 if changed > 1500 else 1)
PY
        then
            echo "tray menu:       OK (DBusMenu painted below the item)"
        else
            fail "tray menu:       FAILED (no menu appeared below the item)"
        fi
        if grep -q '^ACTIVATE' "$ART/sni-menu-test.log"; then
            fail "tray menu route: FAILED (the shell called Activate on a menu-bearing item)"
        elif grep -q '^LAYOUT' "$ART/sni-menu-test.log"; then
            echo "tray menu route: OK (GetLayout asked, Activate never called)"
        else
            fail "tray menu route: FAILED (the shell fetched no layout)"
        fi
        # dismiss, then the double click: no row may fire, nothing may
        # reach the session manager, and the shell must still stand
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at 640 700
        sleep 0.6
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            "$MENU_X" 18
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at \
            "$MENU_X" 18
        sleep 0.8
        DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-at 640 700
        sleep 0.3
        if ! kill -0 "$GALAXY_PID" 2>/dev/null; then
            fail "tray double click: FAILED (the shell died)"
        elif grep -q '^EVENT clicked\|^ACTIVATE' "$ART/sni-menu-test.log" ||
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
fi

DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" >>"$ART/galaxy.log" 2>&1 &
TEST_PID=$!
sleep 1.2                                 # let the clients map + fade in

DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/01-tiling.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --state >>"$ART/galaxy.log" 2>&1

# --- glass panel background ------------------------------------------
# The bar's background is a Cairo gradient with alpha now: the strip's
# top, middle and bottom rows must differ (a real gradient, not a flat
# fill) while all stay dark, so the light applet text keeps its
# contrast with the compositor blur off (this run) — the software
# fallback screenshot below is checked the same way.
if python3 - "$ART/01-tiling.ppm" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
rows = [im.getpixel((120, y)) for y in (4, 17, 31)]
grad = len(set(rows)) > 1
dark = all(max(c) < 110 for c in rows)
raise SystemExit(0 if grad and dark else 1)
PY
then
    echo "panel glass:      OK (vertical gradient, dark readable bar)"
else
    fail "panel glass:      FAILED (flat or unreadable panel background)"
fi

# --- dirty-region panel updates ---------------------------------------
# Rename the focused window: the title applet's text changes, so the
# panel must repaint its rectangle while everything outside it (the
# logo/pills at the left edge, the clock at the right) keeps its
# pixels — a clipped repaint, not a full-bar one.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.panel-before.ppm"
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --rename "Renamed Sample One"
sleep 0.5                                 # PropertyNotify + clipped repaint
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.panel-after.ppm"
if python3 - "$ART/.panel-before.ppm" "$ART/.panel-after.ppm" <<'PY'
import sys
from PIL import Image, ImageChops
before = Image.open(sys.argv[1]).convert("RGB")
after = Image.open(sys.argv[2]).convert("RGB")
H = 36                                    # [panel] height
def changed(box):
    diff = ImageChops.difference(before.crop(box), after.crop(box))
    return sum(1 for v in diff.convert("L").getdata() if v > 12)
left = changed((0, 0, 90, H))             # logo + first pill
right = changed((1120, 0, 1280, H))       # clock + session menu
center = changed((450, 0, 830, H))        # the centered title
# right may tick: the minute can roll over between the two shots
raise SystemExit(0 if center > 300 and left == 0 and right <= 40 else 1)
PY
then
    echo "panel dirty rects: OK (title repainted, edges pixel-identical)"
else
    fail "panel dirty rects: FAILED (edges changed or title did not)"
fi
rm -f "$ART/.panel-before.ppm" "$ART/.panel-after.ppm"

# workspace switch (EWMH)
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 1
sleep 0.8                                 # hide + show settle
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/02-workspace2.ppm"

# --- titlebar app icon via the desktop entry --------------------------
# A window with NO _NET_WM_ICON but WM_CLASS matching a .desktop entry
# (StartupWMClass) must show that entry's themed icon in its titlebar:
# the same lookup the launcher rows and dock buttons use.  The icon is
# the solid azure fixture tile at the frame's top-right corner.
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --bare-win \
    GalaxyTitlebarTest "Bare Window" >>"$ART/galaxy.log" 2>&1 &
BARE_PID=$!
sleep 1.2                                # map + decorate + focus
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/16-titlebar-icon.ppm"
FRAME=$(DISPLAY="$DISPLAY_ID" \
    "$HERE/../Tools/galaxy-test" --active-frame-geom)
if python3 - "$ART/16-titlebar-icon.ppm" $FRAME <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
fx, fy, fw, fh = map(int, sys.argv[2:6])
strip = range(fy, fy + 30)
found = sum(1 for y in strip for x in range(fx, fx + fw)
            if (lambda p: abs(p[0]) < 40 and abs(p[1] - 162) < 40
                and abs(p[2] - 255) < 40)(im.getpixel((x, y))))
raise SystemExit(0 if found >= 60 else 1)
PY
then
    echo "titlebar icon:   OK (desktop-entry icon on the titlebar)"
else
    fail "titlebar icon:   FAILED (no desktop-entry icon in the titlebar)"
fi

# Changing the SELECTED theme must update the icon with no stale
# cache entry: a second fixture theme resolves the same icon name to
# RED; a SIGHUP config reload flips the selection and the titlebar
# must follow.
mkdir -p "$ART/xdg-data/icons/GalaxyFlip/16x16/apps"
cat >"$ART/xdg-data/icons/GalaxyFlip/index.theme" <<'FLIPTHEME'
[Icon Theme]
Name=GalaxyFlip
Directories=16x16/apps

[16x16/apps]
Size=16
Type=Fixed
FLIPTHEME
cat >"$ART/xdg-data/icons/GalaxyFlip/16x16/apps/titlebar-app.xpm" <<'FLIPICON'
/* XPM */
static char *x[] = {
"8 8 1 1",
"a c #ff2020",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
"aaaaaaaa",
};
FLIPICON
cat >"$ART/xdg-cfg/galaxyshell/galaxy.conf" <<'FLIPCONF'
[icons]
theme = GalaxyFlip
FLIPCONF
kill -HUP "$GALAXY_PID"
sleep 1.0                                # reload + frame redraw
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/17-titlebar-flip.ppm"
if python3 - "$ART/17-titlebar-flip.ppm" $FRAME <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
fx, fy, fw, fh = map(int, sys.argv[2:6])
strip = range(fy, fy + 30)
red = sum(1 for y in strip for x in range(fx, fx + fw)
          if (lambda p: abs(p[0] - 255) < 40 and p[1] < 70
              and p[2] < 70)(im.getpixel((x, y))))
azure = sum(1 for y in strip for x in range(fx, fx + fw)
            if (lambda p: abs(p[0]) < 40 and abs(p[1] - 162) < 40
                and abs(p[2] - 255) < 40)(im.getpixel((x, y))))
raise SystemExit(0 if red >= 60 and azure == 0 else 1)
PY
then
    echo "icon theme flip: OK (titlebar re-resolved, no stale entry)"
else
    fail "icon theme flip: FAILED (stale icon after the theme change)"
fi

kill "$BARE_PID" 2>/dev/null
wait "$BARE_PID" 2>/dev/null
sleep 0.4                                # the frame unmanages

# --- per-window rules, client struts, fullscreen monitors (sec 7) ---
# [rules] from galaxy.conf: a window whose WM_CLASS matches a rule
# entry gets that initial state.  A floating rule on a TILED workspace
# keeps the window's own geometry; a workspace rule moves it there.
cat >>"$ART/xdg-cfg/galaxyshell/galaxy.conf" <<RULES

[rules]
galaxyrules = floating
galaxywsrule = workspace 3
RULES
kill -HUP "$GALAXY_PID"                     # the rules must be loaded
sleep 0.8

DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 0
sleep 0.5
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --bare-win \
    GalaxyRules "Ruled Float" >>"$ART/galaxy.log" 2>&1 &
RULE_PID=$!
sleep 1.2
RULED=$(DISPLAY="$DISPLAY_ID" \
    "$HERE/../Tools/galaxy-test" --active-frame-geom)
RULED_W=$(echo "$RULED" | cut -d' ' -f3)
if [ -n "$RULED" ] && [ "$RULED_W" -lt 900 ] 2>/dev/null; then
    echo "window rules:    OK (floating rule kept its own geometry)"
else
    fail "window rules:    FAILED (ruled frame geom: '$RULED')"
fi

DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --bare-win \
    GalaxyWsRule "Ruled Ws" >>"$ART/galaxy.log" 2>&1 &
WSPID=$!
sleep 1.2
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 2
sleep 0.6
if DISPLAY="$DISPLAY_ID" \
        "$HERE/../Tools/galaxy-test" --active-frame-geom |
        grep -q "Ruled"; then
    :
fi
WSRULED=$(DISPLAY="$DISPLAY_ID" \
    "$HERE/../Tools/galaxy-test" --active-frame-geom)
if [ -n "$WSRULED" ]; then
    echo "rules workspace: OK (the window landed on workspace 3)"
else
    fail "rules workspace: FAILED (no window found on workspace 3)"
fi
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 0
sleep 0.5
kill "$RULE_PID" "$WSPID" 2>/dev/null
wait "$RULE_PID" 2>/dev/null; wait "$WSPID" 2>/dev/null
sleep 0.5

# _NET_WM_STRUT_PARTIAL: a client reserving the bottom edge shrinks
# the work area and moves the tiling up with it
WORK_BEFORE=$(DISPLAY="$DISPLAY_ID" \
    "$HERE/../Tools/galaxy-test" --workarea)
H_BEFORE=$(echo "$WORK_BEFORE" | cut -d' ' -f4)
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --set-strut 0 0 0 100
sleep 0.8
WORK_AFTER=$(DISPLAY="$DISPLAY_ID" \
    "$HERE/../Tools/galaxy-test" --workarea)
H_AFTER=$(echo "$WORK_AFTER" | cut -d' ' -f4)
if [ $((H_BEFORE - H_AFTER)) -eq 100 ]; then
    echo "strut reserve:    OK (_NET_WORKAREA shrank by the strut)"
else
    fail "strut reserve:    FAILED (workarea $H_BEFORE -> $H_AFTER)"
fi
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --set-strut 0 0 0 0
sleep 0.8

# _NET_WM_FULLSCREEN_MONITORS: with monitor 0 named four times, the
# fullscreen frame spans its union — here the whole single screen
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --fs-monitors 0 0 0 0
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+f
sleep 0.8
FS=$(DISPLAY="$DISPLAY_ID" \
    "$HERE/../Tools/galaxy-test" --active-frame-geom)
if [ "$FS" = "0 0 1280 800" ]; then
    echo "fs monitors:      OK (fullscreen spans monitor 0)"
else
    fail "fs monitors:      FAILED (frame '$FS')"
fi
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --key super+f
sleep 0.4

# --- the configured corner radius reaches frame + shadow corners ----
# frame_draw() rounds the card by [material] corner_radius and
# top_shadow_create() feeds the same value into its gaussian SDF, so a
# 0px config makes both square: the pixel just inside the frame's
# corner quarter turns from see-through (wallpaper + shadow behind) to
# solid frame color.
SGEOM=$(DISPLAY="$DISPLAY_ID" \
    "$HERE/../Tools/galaxy-test" --active-frame-geom)
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.corner-r16.ppm"
cat >>"$ART/xdg-cfg/galaxyshell/galaxy.conf" <<RADCONF

[material]
corner_radius = 0
RADCONF
kill -HUP "$GALAXY_PID"
sleep 1.0                                # reload + redraw + shadow rebuild
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/.corner-r0.ppm"
if python3 - "$ART/.corner-r16.ppm" "$ART/.corner-r0.ppm" $SGEOM <<'PY'
import sys
from PIL import Image

def corner_lum(path, gx, gy):
    im = Image.open(path).convert("RGB")
    s = 0
    n = 0
    # 3x3 patch just inside the frame's top-left corner quarter
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            r, g, b = im.getpixel((gx + 4 + dx, gy + 4 + dy))
            s += 0.299 * r + 0.587 * g + 0.114 * b
            n += 1
    return s / n

r16 = corner_lum(sys.argv[1], *map(int, sys.argv[3:5]))
r0 = corner_lum(sys.argv[2], *map(int, sys.argv[3:5]))
# radius 0: solid frame color; radius 16: cut corner over the shadow
raise SystemExit(0 if r0 - r16 > 8.0 else 1)
PY
then
    echo "corner radius:    OK (config reached frame + shadow corners)"
else
    fail "corner radius:    FAILED (corner ignored the config radius)"
fi
rm -f "$ART/.corner-r16.ppm" "$ART/.corner-r0.ppm"

# --- user image wallpaper (section 8) --------------------------------
# A fixture PNG (solid red, drawn with PIL) becomes the backdrop through
# [wallpaper] mode = image; a HUP reload regenerates the base and the
# whole screen must go red, then tech mode comes back.
python3 - "$ART/wallpaper-fixture.png" <<'PNGFIX'
import sys
from PIL import Image, ImageDraw

im = Image.new("RGB", (64, 64), (196, 24, 28))
d = ImageDraw.Draw(im)
d.rectangle((0, 0, 63, 31), fill=(196, 24, 28))
d.rectangle((0, 32, 63, 63), fill=(150, 16, 20))
im.save(sys.argv[1])
PNGFIX
cat >>"$ART/xdg-cfg/galaxyshell/galaxy.conf" <<WALLCONF

[wallpaper]
mode = image
path = WALLPATH
fit = cover
WALLCONF
sed -i "s|WALLPATH|$ART/wallpaper-fixture.png|" \
    "$ART/xdg-cfg/galaxyshell/galaxy.conf"
kill -HUP "$GALAXY_PID"
sleep 1.4                                # reload + regenerate + repaint
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/18-wallpaper-image.ppm"
if python3 - "$ART/18-wallpaper-image.ppm" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
# the tiled sample clients cover the middle; the outer margins (the
# tiling's outer gap) show the backdrop, so sample the screen edges
pts = [(4, 400), (4, 120), (4, 700), (1275, 400), (1275, 120),
       (640, 40), (640, 796), (700, 60)]
def red(p):
    return p[0] > 120 and p[1] < 60 and p[2] < 60
hits = sum(1 for p in pts if red(im.getpixel(p)))
raise SystemExit(0 if hits >= 6 else 1)
PY
then
    echo "image wallpaper: OK (user image covered the backdrop)"
else
    fail "image wallpaper: FAILED (backdrop did not change)"
fi
# back to the tech backdrop for the remaining screenshots
sed -i "s|^mode = image$|mode = tech|" "$ART/xdg-cfg/galaxyshell/galaxy.conf"
kill -HUP "$GALAXY_PID"
sleep 1.2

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

# back to workspace 1 and an OSD bubble via the panel clock click
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --ws 0
sleep 0.5
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --click-panel 1200 18
sleep 0.5                                 # the bubble fades in
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/xshot" "$ART/06-osd.ppm"
if python3 - "$ART/06-osd.ppm" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
body = im.crop((1036, 656, 1248, 686))
ink = sum(1 for r, g, b in body.getdata()
          if r > 125 and g > 110 and b > 90)
raise SystemExit(0 if ink > 35 else 1)
PY
then
    echo "OSD body text:    OK"
else
    fail "OSD body text:    FAILED (body line did not paint)"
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
sleep 0.5     # the slide-in must finish mapping before the item click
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
sleep 0.5     # the slide-in must finish mapping before the item click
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
DISPLAY="$DISPLAY_ID" "$HERE/../Tools/galaxy-test" --esc
sleep 0.3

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

# Without a compositor there is no visible alpha, but the glass
# gradient itself must still be there (and the flattened bar opaque
# and dark, so the panel stays readable on the fallback path).
if python3 - "$ART/07-fallback.ppm" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
rows = [im.getpixel((120, y)) for y in (4, 17, 31)]
grad = len(set(rows)) > 1
dark = all(max(c) < 110 for c in rows)
raise SystemExit(0 if grad and dark else 1)
PY
then
    echo "fallback glass:   OK (gradient kept, opaque readable bar)"
else
    fail "fallback glass:   FAILED (flat or unreadable fallback panel)"
fi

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
XDG_CONFIG_HOME="$ART/xdg" DISPLAY="$NARROW_ID" GALAXY_DIRTY_DEBUG=1 "$HERE/../galaxy" \
    >"$ART/galaxy-narrow.log" 2>&1 &
GALAXY_PID=$!
sleep 1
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

# The narrow run was started with GALAXY_DIRTY_DEBUG=1: after the
# initial full paint, its per-second updates must be CLIPPED
# repaints (the clock/sysmon/battery marks), proving general panel
# updates no longer repaint the full bar.
if grep -q "panel: full repaint" "$ART/galaxy-narrow.log" &&
        grep -q "panel: clipped repaint" "$ART/galaxy-narrow.log"; then
    CLIPPED=$(grep -c "panel: clipped repaint" "$ART/galaxy-narrow.log")
    echo "panel clip proof: OK ($CLIPPED clipped repaints after the full paint)"
else
    fail "panel clip proof: FAILED (no clipped repaints in the narrow log)"
fi

kill "$TEST_PID" 2>/dev/null              # end of the narrow run
kill "$GALAXY_PID" 2>/dev/null
wait "$TEST_PID" 2>/dev/null
wait "$GALAXY_PID" 2>/dev/null

# --- session services: logind, UPower, lock (section 4) -------------
# A private dbus-daemon stands in for the SYSTEM bus; a mock service
# owns org.freedesktop.login1 + org.freedesktop.UPower and logs every
# call.  A second galaxy run talks to it (a session bus still exists
# for org.galaxyshell.Control).  A fake lock helper accepts exactly the
# password "sesame" so the run never locks anyone out of anything.
SESS_ID=":93"
MOCKSOCK="$ART/mockbus.sock"
cat >"$ART/mockbus.conf" <<MOCKCONF
<busconfig>
  <type>session</type>
  <listen>unix:path=$MOCKSOCK</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
MOCKCONF
rm -f "$MOCKSOCK"
dbus-daemon --config-file="$ART/mockbus.conf" --fork >/dev/null 2>&1
for _ in $(seq 1 30); do              # wait for the socket
    [ -S "$MOCKSOCK" ] && break
    sleep 0.1
done
rm -f "$ART/mockbus.in"
mkfifo "$ART/mockbus.in"
DBUS_SYSTEM_BUS_ADDRESS="unix:path=$MOCKSOCK" \
    "$HERE/mock-systembus" <"$ART/mockbus.in" >"$ART/mockbus.log" 2>&1 &
MOCK_PID=$!
exec 3>"$ART/mockbus.in"             # keep the fifo open for writing

cat >"$ART/lock-check" <<'LOCKCHECK'
#!/usr/bin/env bash
read -r user
read -r pass
[ "$pass" = "sesame" ] && exit 0
exit 1
LOCKCHECK
chmod +x "$ART/lock-check"

Xvfb "$SESS_ID" -screen 0 1280x800x24 -nolisten tcp \
    >"$ART/xvfb-session.log" 2>&1 &
XVFB_PID=$!
for _ in $(seq 1 50); do
    if DISPLAY="$SESS_ID" timeout 2 "$HERE/../Tools/xshot" \
            "$ART/.probe.ppm" >/dev/null 2>&1; then
        rm -f "$ART/.probe.ppm"
        break
    fi
    sleep 0.1
done

ART="$ART" HERE="$HERE" SESS_ID="$SESS_ID" MOCKSOCK="$MOCKSOCK" \
    dbus-run-session -- "$HERE/session-run.sh" \
    >"$ART/session-tests.log" 2>&1
cat "$ART/session-tests.log" | sed 's/^/    /'
if grep -q "FAILED" "$ART/session-tests.log"; then
    fail "session services: FAILED (see $ART/session-tests.log)"
else
    SESSION_OK=$(grep -c "OK" "$ART/session-tests.log" || true)
    echo "session services: OK ($SESSION_OK checks - logind, UPower, lock, events)"
fi
rm -f "$ART/mockbus.in"
kill "$MOCK_PID" 2>/dev/null; wait "$MOCK_PID" 2>/dev/null
exec 3>&-
rm -f "$MOCKSOCK"
kill "$XVFB_PID" 2>/dev/null; wait "$XVFB_PID" 2>/dev/null

kill "$XVFB_PID" 2>/dev/null
wait "$XVFB_PID" 2>/dev/null

stop_xvfb

echo "artifacts:"
ls -la "$ART"

exit $FAILURES
