/*
 * ipc.c — the org.galaxyshell.Control D-Bus interface (Common/, Sec 9).
 *
 * A scriptable remote control on the session bus: opening the launcher
 * and Settings, switching workspaces, reading the shell state, the
 * do-not-disturb toggle and a config reload — everything Tools/
 * galaxyctl calls, so scripts and external bars drive the shell
 * without private X atoms (the _GALAXY_COMMAND protocol stays for
 * compatibility).  Same select()-loop integration as notifications.c
 * and sni.c (fill_fds / dispatch).  Config reload also happens on
 * SIGHUP (see main.c).
 */
#include "galaxy/galaxy.h"
#include "galaxy/wayland_internal.h"
#include <dbus/dbus.h>

static DBusConnection *bus;
static int bus_fd = -1;

static DBusMessage *reply_ok(DBusMessage *m)
{
    return dbus_message_new_method_return(m);
}

static DBusMessage *reply_invalid_args(DBusMessage *m, const char *expected)
{
    return dbus_message_new_error(m, DBUS_ERROR_INVALID_ARGS, expected);
}

static bool has_no_arguments(DBusMessage *m)
{
    DBusMessageIter it;
    return !dbus_message_iter_init(m, &it);
}

static void send_reply(DBusConnection *c, DBusMessage *m, DBusMessage *r)
{
    if (!r)
        return;
    dbus_connection_send(c, r, nullptr);
    dbus_message_unref(r);
}

/* The reload the SIGHUP handler and org.galaxyshell.Control share. */
extern bool g_reload_requested;

/* ------------------------------------------------------------------ */
/* Event signals (section 9)                                          */
/* ------------------------------------------------------------------ */

/*
 * ipc_emit_signal() — one named signal on the Control object, for
 * external bars and scripts subscribed through dbus-monitor or a
 * match rule: WorkspaceChanged(i), LockChanged(b) and the generic
 * ShellChanged(s) notification that fires on shell-life events.
 */
static void ipc_emit_signal(const char *name, int first_type, void *first)
{
    if (!bus)
        return;
    DBusMessage *sig = dbus_message_new_signal(
        "/org/galaxyshell/Control", "org.galaxyshell.Control", name);
    if (!sig)
        return;
    if (first_type != DBUS_TYPE_INVALID)
        dbus_message_append_args(sig, first_type, first, DBUS_TYPE_INVALID);
    dbus_connection_send(bus, sig, nullptr);
    dbus_message_unref(sig);
    dbus_connection_flush(bus);
}

void ipc_emit_workspace(int index)
{
    int32_t ws = index;
    ipc_emit_signal("WorkspaceChanged", DBUS_TYPE_INT32, &ws);
}

void ipc_emit_lock(bool locked)
{
    dbus_bool_t b = (dbus_bool_t)locked;
    ipc_emit_signal("LockChanged", DBUS_TYPE_BOOLEAN, &b);
}

void ipc_emit_event(const char *name)
{
    const char *text = name ? name : "";
    ipc_emit_signal("ShellChanged", DBUS_TYPE_STRING, &text);
}

/*
 * ipc_reload_config() — re-read galaxy.conf and re-apply everything
 * derived from it (palette, fonts, wallpaper, panel extent, dock).
 * Called from the main loop — never from a signal handler.
 */
static void ipc_reload_config(void)
{
    config_load();
    theme_reapply();
    wallpaper_reapply();
    panel_resize();
    panel_update();
    taskbar_update();
    frame_reconfigure_all();
    osd_message(GALAXY_NAME, "configuration reloaded");
}

/*
 * ipc_power_done() — the logind result of a Control power method:
 * keep the OSD error reporting the old systemctl path had, and mirror
 * the failure text to the log (the same line session_menu.c writes),
 * so a failed power action is greppable in the shell's stderr too.
 */
static void ipc_power_done(void *user, bool ok, const char *message)
{
    (void)user;
    if (!ok) {
        const char *text = (message && *message) ? message
                            : "The request did not succeed";
        fprintf(stderr, GALAXY_NAME ": session action failed: %s\n", text);
        osd_message("Session action failed", text);
    }
}

static DBusMessage *handle_call(DBusConnection *c, DBusMessage *m)
{
    const char *member = dbus_message_get_member(m);
    if (!member)
        return reply_ok(m);

    /* org.freedesktop.DBus.Introspectable — the D-Bus specification
     * expects services to expose their interface XML; tools like
     * D-Feet, gdbus introspect and language bindings rely on it. */
    if (strcmp(member, "Introspect") == 0) {
        const char *interface =
            dbus_message_get_interface(m);
        if (interface &&
                strcmp(interface, "org.freedesktop.DBus.Introspectable")
                    == 0) {
            static const char xml[] =
                "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object"
                " Introspection 1.0//EN\"\n"
                " \"http://www.freedesktop.org/standards/dbus/1.0/"
                "introspect.dtd\">\n"
                "<node>\n"
                "  <interface name='org.galaxyshell.Control'>\n"
                "    <method name='OpenLauncher'/>\n"
                "    <method name='OpenNotificationCenter'/>\n"
                "    <method name='OpenSettings'/>\n"
                "    <method name='ReloadConfig'/>\n"
                "    <method name='SwitchWorkspace'>"
                "<arg type='i' direction='in'/></method>\n"
                "    <method name='SetDnd'>"
                "<arg type='b' direction='in'/></method>\n"
                "    <method name='Lock'/>\n"
                "    <method name='Suspend'/>\n"
                "    <method name='PowerOff'/>\n"
                "    <method name='Reboot'/>\n"
                "    <method name='Logout'/>\n"
                "    <method name='GetState'>"
                "<arg type='s' direction='out'/></method>\n"
                "    <method name='GetNotificationHistory'>"
                "<arg type='s' direction='out'/></method>\n"
                "    <signal name='WorkspaceChanged'>"
                "<arg type='i'/></signal>\n"
                "    <signal name='LockChanged'>"
                "<arg type='b'/></signal>\n"
                "    <signal name='ShellChanged'>"
                "<arg type='s'/></signal>\n"
                "  </interface>\n"
                "</node>\n";
            DBusMessage *r = dbus_message_new_method_return(m);
            if (r) {
                const char *payload = xml;
                dbus_message_append_args(r, DBUS_TYPE_STRING, &payload,
                                        DBUS_TYPE_INVALID);
            }
            return r;
        }
    }

    if (strcmp(member, "OpenNotificationCenter") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m,
                    "OpenNotificationCenter takes no arguments");
        notify_popup_toggle();
        return reply_ok(m);
    }
    if (strcmp(member, "OpenLauncher") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "OpenLauncher takes no arguments");
        launcher_toggle();
        return reply_ok(m);
    }
    if (strcmp(member, "OpenSettings") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "OpenSettings takes no arguments");
        settings_toggle();
        return reply_ok(m);
    }
    if (strcmp(member, "ReloadConfig") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "ReloadConfig takes no arguments");
        ipc_reload_config();
        return reply_ok(m);
    }
    if (strcmp(member, "SwitchWorkspace") == 0) {
        DBusMessageIter it;
        int32_t ws;
        if (!dbus_message_iter_init(m, &it) ||
                dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_INT32)
            return reply_invalid_args(m,
                    "SwitchWorkspace expects one int32 argument");
        dbus_message_iter_get_basic(&it, &ws);
        if (dbus_message_iter_next(&it))
            return reply_invalid_args(m,
                    "SwitchWorkspace expects one int32 argument");
        backend->switch_workspace((int)ws);
        return reply_ok(m);
    }
    if (strcmp(member, "SetDnd") == 0) {
        DBusMessageIter it;
        dbus_bool_t on;
        if (!dbus_message_iter_init(m, &it) ||
                dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_BOOLEAN)
            return reply_invalid_args(m, "SetDnd expects one boolean argument");
        dbus_message_iter_get_basic(&it, &on);
        if (dbus_message_iter_next(&it))
            return reply_invalid_args(m, "SetDnd expects one boolean argument");
        notifications_set_dnd(on);
        return reply_ok(m);
    }
    if (strcmp(member, "Lock") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "Lock takes no arguments");
        lock_screen_show();
        return reply_ok(m);
    }
    if (strcmp(member, "Screenshot") == 0) {
        /* one argument: the file to write (the screenshot tool's
         * request); the compositor renders the scene to a PNG */
        DBusMessageIter it;
        const char *path = nullptr;
        if (!dbus_message_iter_init(m, &it) ||
                dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_STRING)
            return reply_invalid_args(m,
                    "Screenshot expects one file path argument");
        dbus_message_iter_get_basic(&it, &path);
        if (dbus_message_iter_next(&it))
            return reply_invalid_args(m,
                    "Screenshot expects one file path argument");
        if (!path || !*path)
            return reply_invalid_args(m, "Screenshot needs a file path");
        if (!galaxy_screenshot_to_png(path))
            return reply_invalid_args(m,
                                      "the screenshot could not be written");
        return reply_ok(m);
    }
    if (strcmp(member, "Suspend") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "Suspend takes no arguments");
        logind_suspend(ipc_power_done, nullptr);
        return reply_ok(m);
    }
    if (strcmp(member, "PowerOff") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "PowerOff takes no arguments");
        logind_poweroff(ipc_power_done, nullptr);
        return reply_ok(m);
    }
    if (strcmp(member, "Reboot") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "Reboot takes no arguments");
        logind_reboot(ipc_power_done, nullptr);
        return reply_ok(m);
    }
    if (strcmp(member, "Logout") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "Logout takes no arguments");
        logind_logout(ipc_power_done, nullptr);
        return reply_ok(m);
    }
    if (strcmp(member, "GetState") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "GetState takes no arguments");
        char state[320];
        char battery[96] = "battery none";
        int cap = 0;
        bool charging = false, full = false;
        long secs = 0;
        if (upower_battery(&cap, &charging, &full, &secs))
            snprintf(battery, sizeof battery, "battery %s %d%%",
                     charging ? "charging" : (full ? "full" : "discharging"),
                     cap);
        snprintf(state, sizeof state,
                 "workspace %d of %d, windows %d, dnd %s, locked %s, %s",
                 ws_current + 1, ws_count, backend->window_count(),
                 notifications_dnd() ? "on" : "off",
                 lock_screen_active() ? "yes" : "no", battery);
        DBusMessage *r = dbus_message_new_method_return(m);
        if (r) {
            /* append_args reads a char** for DBUS_TYPE_STRING: the
             * argument must be the address of a POINTER, never of an
             * array (derefing the array hands libdbus the string's
             * first eight bytes as the pointer — a segfault). */
            const char *reply = state;
            dbus_message_append_args(r, DBUS_TYPE_STRING, &reply,
                                    DBUS_TYPE_INVALID);
        }
        return r;
    }
    if (strcmp(member, "GetNotificationHistory") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m,
                    "GetNotificationHistory takes no arguments");
        /* the history ring, newest first, one line per record:
         * "HH:MM app — title" (the body and urgency stay in the
         * notification center; galaxyctl keeps to one screen line) */
        GalaxyNotificationHistoryEntry h[20];
        int n = notifications_history(h, 20);
        char text[20 * 200];
        size_t off = 0;
        if (n == 0)
            off += (size_t)snprintf(text + off, sizeof text - off,
                                    "notification history is empty");
        for (int i = 0; i < n && off < sizeof text; i++) {
            time_t at = (time_t)(h[i].at_ms / 1000);
            struct tm tmv;
            localtime_r(&at, &tmv);
            char when[16];
            strftime(when, sizeof when, "%H:%M", &tmv);
            off += (size_t)snprintf(text + off, sizeof text - off,
                    "%s%s %s — %s", i ? "\n" : "", when,
                    h[i].app_name, h[i].title);
        }
        DBusMessage *r = dbus_message_new_method_return(m);
        if (r) {
            const char *reply = text;
            dbus_message_append_args(r, DBUS_TYPE_STRING, &reply,
                                    DBUS_TYPE_INVALID);
        }
        return r;
    }
    return dbus_message_new_error(m, DBUS_ERROR_UNKNOWN_METHOD,
                                  "Unknown org.galaxyshell.Control method");
}

static DBusHandlerResult vtable(DBusConnection *c, DBusMessage *m, void *u)
{
    (void)u;
    if (dbus_message_get_type(m) == DBUS_MESSAGE_TYPE_METHOD_CALL)
        send_reply(c, m, handle_call(c, m));
    return DBUS_HANDLER_RESULT_HANDLED;
}

void ipc_init(void)
{
    if (!getenv("DBUS_SESSION_BUS_ADDRESS") ||
            !*getenv("DBUS_SESSION_BUS_ADDRESS"))
        return;                       /* no session bus, no remote control */

    DBusError err;
    dbus_error_init(&err);
    bus = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!bus) {
        dbus_error_free(&err);
        return;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    if (dbus_bus_request_name(bus, "org.galaxyshell.Control",
                              DBUS_NAME_FLAG_DO_NOT_QUEUE, &err) !=
            DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER ||
            dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = nullptr;
        return;
    }
    static const DBusObjectPathVTable vt = { .message_function = vtable };
    if (!dbus_connection_register_object_path(bus,
                "/org/galaxyshell/Control", &vt, nullptr)) {
        fprintf(stderr, GALAXY_NAME ": cannot register control object path\n");
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = nullptr;
        return;
    }
    if (!dbus_connection_get_unix_fd(bus, &bus_fd) || bus_fd < 0) {
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = nullptr;
        bus_fd = -1;
        return;
    }
    fprintf(stderr, GALAXY_NAME ": org.galaxyshell.Control enabled "
            "(galaxyctl, SIGHUP reload)\n");
}

int ipc_fill_fds(fd_set *set)
{
    if (!bus || bus_fd < 0)
        return -1;
    FD_SET(bus_fd, set);
    return bus_fd;
}

void ipc_dispatch(fd_set *readable)
{
    if (!bus)
        return;
    if (readable && bus_fd >= 0 && !FD_ISSET(bus_fd, readable))
        return;
    if (!dbus_connection_read_write(bus, 0)) {
        ipc_shutdown();
        return;
    }
    while (dbus_connection_dispatch(bus) == DBUS_DISPATCH_DATA_REMAINS) {}
}

void ipc_shutdown(void)
{
    if (!bus)
        return;
    dbus_connection_close(bus);
    dbus_connection_unref(bus);
    bus = nullptr;
    bus_fd = -1;
}
