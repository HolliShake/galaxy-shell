#!/usr/bin/env bash
set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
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
    ' "$ROOT/Include/galaxy/default_config_value.h"
}
gtk_theme=$(config_default DEFAULT_CONFIG_GTK_THEME)
icon_theme=$(config_default DEFAULT_CONFIG_ICONS_THEME)
cursor_theme=$(config_default DEFAULT_CONFIG_CURSOR_THEME)
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/bin"
mkdir -p "$TMP/config/galaxyshell"
icon_theme="Galaxy-Test-Icons"
cat >"$TMP/config/galaxyshell/galaxy.conf" <<'CONFIG'
[icons]
theme = Galaxy-Test-Icons
CONFIG
cat >"$TMP/bin/dbus-update-activation-environment" <<'MOCK_DBUS'
#!/usr/bin/env bash
printf '%s\n' "$*" >"$GALAXY_TEST_ACTIVATION_ARGS"
printf '%s\n' \
    "$GALAXY_SESSION" "$GTK_THEME" "$GTK_THEME_PATH" "$XCURSOR_THEME" \
    "$XCURSOR_PATH" \
    "$XDG_CURRENT_DESKTOP" "$XDG_SESSION_DESKTOP" \
    "$DESKTOP_SESSION" "$XDG_SESSION_TYPE" "$DISPLAY" \
    "$HOME" "$USER" "$LOGNAME" "$SHELL" "$PATH" \
    "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME" \
    >"$GALAXY_TEST_ACTIVATION_ENV"
MOCK_DBUS
cat >"$TMP/bin/xfconf-query" <<'MOCK_XFCONF'
#!/usr/bin/env bash
printf '%s\n' "$*" >>"$GALAXY_TEST_XFCONF_ARGS"
exit "${GALAXY_TEST_XFCONF_STATUS:-1}"
MOCK_XFCONF
cat >"$TMP/bin/gsettings" <<'MOCK_GSETTINGS'
#!/usr/bin/env bash
printf '%s\n' "$*" >>"$GALAXY_TEST_GSETTINGS_ARGS"
exit 0
MOCK_GSETTINGS
cat >"$TMP/bin/kwriteconfig6" <<'MOCK_KWRITE'
#!/usr/bin/env bash
printf '%s\n' "$*" >>"$GALAXY_TEST_KDE_ARGS"
MOCK_KWRITE
cat >"$TMP/bin/galaxy" <<'MOCK_GALAXY'
#!/usr/bin/env bash
printf '%s\n' \
    "$GALAXY_SESSION" "$GTK_THEME" "$GTK_THEME_PATH" "$XCURSOR_THEME" \
    "$XCURSOR_PATH" \
    "$XDG_CURRENT_DESKTOP" "$XDG_SESSION_DESKTOP" \
    "$DESKTOP_SESSION" "$XDG_SESSION_TYPE" \
    "$HOME" "$USER" "$LOGNAME" "$SHELL" "$PATH" \
    "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME" \
    >"$GALAXY_TEST_SHELL_ENV"
MOCK_GALAXY
chmod +x "$TMP/bin/"*

IFS=: read -r expected_user _ _ _ _ expected_home expected_shell \
    <<<"$(getent passwd "$(id -u)")"
mkdir -p "$TMP/config/gtk-4.0"
printf 'pre-existing GTK stylesheet target\n' >"$TMP/original-gtk.css"
ln -s "$TMP/original-gtk.css" "$TMP/config/gtk-4.0/gtk.css"
test_path="$TMP/bin:/usr/bin:/bin"
env -i \
    PATH="$test_path" \
    DISPLAY=":95" \
    XDG_CONFIG_HOME="$TMP/config" \
    XDG_CURRENT_DESKTOP="XFCE" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=$TMP/mock-bus" \
    GALAXY_TEST_XFCONF_ARGS="$TMP/xfconf-args" \
    GALAXY_TEST_XFCONF_STATUS=0 \
    GALAXY_TEST_GSETTINGS_ARGS="$TMP/gsettings-args" \
    GALAXY_TEST_KDE_ARGS="$TMP/kde-args" \
    GALAXY_TEST_ACTIVATION_ARGS="$TMP/activation-args" \
    GALAXY_TEST_ACTIVATION_ENV="$TMP/activation-env" \
    GALAXY_TEST_SHELL_ENV="$TMP/shell-env" \
    /bin/bash "$ROOT/Tools/galaxy-session"

grep -qx -- '--systemd --all' "$TMP/activation-args"
printf '%s\n' \
    1 \
    "$gtk_theme" \
    "/usr/local/share/themes:/usr/share/themes:/usr/local/share/themes:/usr/share/themes:$expected_home/.local/share/themes" \
    "$cursor_theme" \
    "$expected_home/.local/share/icons:/usr/local/share/icons:/usr/share/icons" \
    Galaxy:GNOME \
    galaxyshell \
    galaxyshell \
    x11 \
    :95 \
    "$expected_home" \
    "$expected_user" \
    "$expected_user" \
    "$expected_shell" \
    "$test_path" \
    "$TMP/config" \
    "$expected_home/.local/share" \
    "$expected_home/.cache" >"$TMP/expected-activation-env"
diff -u "$TMP/expected-activation-env" "$TMP/activation-env"
cp "$TMP/shell-env" "$TMP/actual-shell-env"
{
    head -n 9 "$TMP/expected-activation-env"
    tail -n 8 "$TMP/expected-activation-env"
} >"$TMP/expected-shell-env"
diff -u "$TMP/expected-shell-env" "$TMP/actual-shell-env"
grep -qx -- "-c xsettings -p /Net/ThemeName --create -t string -s $gtk_theme" \
    "$TMP/xfconf-args"
grep -qx -- "-c xsettings -p /Net/IconThemeName --create -t string -s $icon_theme" \
    "$TMP/xfconf-args"
grep -qx -- "-c xsettings -p /Gtk/CursorThemeName --create -t string -s $cursor_theme" \
    "$TMP/xfconf-args"
grep -qx -- "--file $TMP/config/kdeglobals --group Icons --key Theme $icon_theme" \
    "$TMP/kde-args"
test ! -s "$TMP/gsettings-args"

for gtk_version in gtk-3.0 gtk-4.0; do
    settings="$TMP/config/$gtk_version/settings.ini"
    grep -qx "gtk-theme-name=$gtk_theme" "$settings"
    grep -qx "gtk-icon-theme-name=$icon_theme" "$settings"
    grep -qx "gtk-cursor-theme-name=$cursor_theme" "$settings"
    grep -qx 'gtk-application-prefer-dark-theme=true' "$settings"
    test "$(stat -c '%a' "$settings")" = 644
done

override_source="$ROOT/Themes/gruvbox-theme-lite/gtk-4.0/adwaita-gtk4-override.css"
override_dest="$TMP/config/gtk-4.0/gtk.css"
cmp "$override_source" "$override_dest"
test ! -L "$override_dest"
test "$(stat -c '%a' "$override_dest")" = 644
grep -qx 'pre-existing GTK stylesheet target' "$TMP/original-gtk.css"
test -z "$(find "$TMP/config/gtk-4.0" -maxdepth 1 -type f \
    ! -name settings.ini ! -name gtk.css -print -quit)"

echo "session environment: OK"
