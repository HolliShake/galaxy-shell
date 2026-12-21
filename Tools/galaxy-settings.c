/*
 * galaxy-settings.c — standalone opener for the shell's Settings GUI
 * (Tools/).
 *
 * A freedesktop.org menu entry (Data/galaxyshell-settings.desktop)
 * points at this binary.  It talks to the running shell over the
 * org.galaxyshell.Control D-Bus interface — the same guaranteed
 * delivery channel galaxyctl uses.  The shell reacts by toggling its
 * in-shell Settings GUI — the same window Super+S opens.
 *
 * Why not fake a Super+S keypress?  Synthetic key events never
 * trigger the compositor's key bindings, and input routing on real
 * desktops (focus, other grab owners) can swallow them, so the
 * dialog simply never appeared.  A method call on the session bus
 * has none of those failure modes.
 *
 * Diagnostics: exits 1 with a human-readable reason when the session
 * bus is unreachable or the shell is not running (the Settings GUI
 * lives inside the GalaxyShell process, so the shell must be up).
 */
#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEST "org.galaxyshell.Control"
#define PATH "/org/galaxyshell/Control"

/* command ids — keep in sync with the IPC members */
#define GALAXY_CMD_SETTINGS "OpenSettings"
#define GALAXY_CMD_LAUNCHER "OpenLauncher"

static int call(const char *method)
{
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *bus = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (!bus) {
        fprintf(stderr,
                "galaxy-settings: no session bus: %s\n",
                err.message ? err.message : "?");
        return 1;
    }
    DBusMessage *m = dbus_message_new_method_call(DEST, PATH, DEST, method);
    if (!m) {
        fprintf(stderr, "galaxy-settings: out of memory\n");
        return 1;
    }
    DBusMessage *r = dbus_connection_send_with_reply_and_block(bus, m,
                                                              3000, &err);
    dbus_message_unref(m);
    if (!r) {
        fprintf(stderr, "galaxy-settings: %s failed: %s\n", method,
                err.message ? err.message : "is GalaxyShell running?");
        return 1;
    }
    dbus_message_unref(r);
    dbus_connection_unref(bus);
    return 0;
}

int main(int argc, char **argv)
{
    const char *method = GALAXY_CMD_SETTINGS;
    if (argc > 1 && strcmp(argv[1], "--launcher") == 0)
        method = GALAXY_CMD_LAUNCHER;
    else if (argc > 1) {
        fprintf(stderr, "usage: galaxy-settings [--launcher]\n");
        return 1;
    }
    return call(method);
}
