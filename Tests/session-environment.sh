#!/usr/bin/env bash
set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/bin"
cat >"$TMP/bin/dbus-update-activation-environment" <<'MOCK_DBUS'
#!/usr/bin/env bash
printf '%s\n' "$*" >"$GALAXY_TEST_ACTIVATION_ARGS"
printf '%s\n' \
    "$GALAXY_SESSION" "$GTK_THEME" "$GTK_THEME_PATH" "$XCURSOR_THEME" \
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
cat >"$TMP/bin/galaxy" <<'MOCK_GALAXY'
#!/usr/bin/env bash
printf '%s\n' \
    "$GALAXY_SESSION" "$GTK_THEME" "$GTK_THEME_PATH" "$XCURSOR_THEME" \
    "$XDG_CURRENT_DESKTOP" "$XDG_SESSION_DESKTOP" \
    "$DESKTOP_SESSION" "$XDG_SESSION_TYPE" \
    "$HOME" "$USER" "$LOGNAME" "$SHELL" "$PATH" \
    "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME" \
    >"$GALAXY_TEST_SHELL_ENV"
MOCK_GALAXY
chmod +x "$TMP/bin/"*

IFS=: read -r expected_user _ _ _ _ expected_home expected_shell \
    <<<"$(getent passwd "$(id -u)")"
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
    GALAXY_TEST_ACTIVATION_ARGS="$TMP/activation-args" \
    GALAXY_TEST_ACTIVATION_ENV="$TMP/activation-env" \
    GALAXY_TEST_SHELL_ENV="$TMP/shell-env" \
    /bin/bash "$ROOT/Tools/galaxy-session"

grep -qx -- '--systemd --all' "$TMP/activation-args"
printf '%s\n' \
    1 \
    Gruvbox-Orange-Dark \
    "/usr/local/share/themes:/usr/share/themes:/usr/local/share/themes:/usr/share/themes:$expected_home/.local/share/themes" \
    Gruvbox-Charcoal \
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
    head -n 8 "$TMP/expected-activation-env"
    tail -n 8 "$TMP/expected-activation-env"
} >"$TMP/expected-shell-env"
diff -u "$TMP/expected-shell-env" "$TMP/actual-shell-env"
grep -qx -- '-c xsettings -p /Net/ThemeName --create -t string -s Gruvbox-Orange-Dark' \
    "$TMP/xfconf-args"
test ! -s "$TMP/gsettings-args"

for gtk_version in gtk-3.0 gtk-4.0; do
    settings="$TMP/config/$gtk_version/settings.ini"
    grep -qx 'gtk-theme-name=Gruvbox-Orange-Dark' "$settings"
    grep -qx 'gtk-application-prefer-dark-theme=true' "$settings"
done

echo "session environment: OK"
