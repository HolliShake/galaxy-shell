/*
 * galaxyctl.c — the org.galaxyshell.Control CLI (Tools/, Sec 9).
 *
 *   galaxyctl launcher          open/close the run dialog
 *   galaxyctl notify-center    open/close the notification center
 *   galaxyctl settings          open/close the Settings GUI
 *   galaxyctl ws N              switch to workspace N (1-based)
 *   galaxyctl dnd on|off        toggle do-not-disturb
 *   galaxyctl lock              lock the screen now
 *   galaxyctl suspend            suspend through logind
 *   galaxyctl poweroff | reboot  power off / reboot through logind
 *   galaxyctl logout             terminate the login session
 *   galaxyctl state             print the shell state
 *   galaxyctl reload            reload galaxy.conf (same as SIGHUP)
 *   galaxyctl screenshot FILE   capture the screen through the
 *                               shell's own readback compositor
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <dbus/dbus.h>

#define DEST "org.galaxyshell.Control"
#define PATH "/org/galaxyshell/Control"

static void call(const char *method, int int_arg, const char *str_arg)
{
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *bus = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (!bus) {
        fprintf(stderr, "galaxyctl: no session bus: %s\n",
                err.message ? err.message : "?");
        exit(1);
    }
    DBusMessage *m = dbus_message_new_method_call(DEST, PATH, DEST, method);
    if (!m) {
        fprintf(stderr, "galaxyctl: out of memory\n");
        exit(1);
    }
    dbus_bool_t b;
    int32_t i;
    if (str_arg && strcmp(method, "SetDnd") == 0) {
        b = (dbus_bool_t)(strcmp(str_arg, "on") == 0);
        dbus_message_append_args(m, DBUS_TYPE_BOOLEAN, &b,
                                 DBUS_TYPE_INVALID);
    } else if (str_arg && strcmp(method, "Screenshot") == 0) {
        const char *s = str_arg;
        dbus_message_append_args(m, DBUS_TYPE_STRING, &s,
                                 DBUS_TYPE_INVALID);
    } else if (int_arg > 0) {
        i = int_arg - 1;                      /* the API is 0-based */
        dbus_message_append_args(m, DBUS_TYPE_INT32, &i,
                                 DBUS_TYPE_INVALID);
    }
    DBusMessage *r = dbus_connection_send_with_reply_and_block(
        bus, m, 3000, &err);
    dbus_message_unref(m);
    if (!r) {
        fprintf(stderr, "galaxyctl: %s failed: %s\n", method,
                err.message ? err.message : "no reply");
        exit(1);
    }
    const char *text = nullptr;
    if (dbus_message_get_args(r, nullptr, DBUS_TYPE_STRING, &text,
                              DBUS_TYPE_INVALID))
        printf("%s\n", text);
    dbus_message_unref(r);
    dbus_connection_unref(bus);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr,
                "usage: galaxyctl launcher|notify-center|settings|ws N|dnd on|off|"
                "lock|suspend|poweroff|reboot|logout|state|history|reload\n");
        return 1;
    }
    if (strcmp(argv[1], "launcher") == 0)        call("OpenLauncher", 0, nullptr);
    else if (strcmp(argv[1], "notify-center") == 0) call("OpenNotificationCenter", 0, nullptr);
    else if (strcmp(argv[1], "settings") == 0)   call("OpenSettings", 0, nullptr);
    else if (strcmp(argv[1], "reload") == 0)     call("ReloadConfig", 0, nullptr);
    else if (strcmp(argv[1], "state") == 0)      call("GetState", 0, nullptr);
    else if (strcmp(argv[1], "lock") == 0)       call("Lock", 0, nullptr);
    else if (strcmp(argv[1], "suspend") == 0)    call("Suspend", 0, nullptr);
    else if (strcmp(argv[1], "poweroff") == 0)   call("PowerOff", 0, nullptr);
    else if (strcmp(argv[1], "reboot") == 0)     call("Reboot", 0, nullptr);
    else if (strcmp(argv[1], "logout") == 0)     call("Logout", 0, nullptr);
    else if (strcmp(argv[1], "ws") == 0 && argc > 2)
        call("SwitchWorkspace", atoi(argv[2]), nullptr);
    else if (strcmp(argv[1], "dnd") == 0 && argc > 2)
        call("SetDnd", 0, argv[2]);
    else if (strcmp(argv[1], "screenshot") == 0 && argc > 2)
        call("Screenshot", 0, argv[2]);
    else if (strcmp(argv[1], "history") == 0)
        call("GetNotificationHistory", 0, nullptr);
    else {
        fprintf(stderr, "galaxyctl: unknown command '%s'\n", argv[1]);
        return 1;
    }
    return 0;
}
