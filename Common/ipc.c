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

static DBusMessage *handle_call(DBusConnection *c, DBusMessage *m)
{
    const char *member = dbus_message_get_member(m);
    if (!member)
        return reply_ok(m);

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
    if (strcmp(member, "GetState") == 0) {
        if (!has_no_arguments(m))
            return reply_invalid_args(m, "GetState takes no arguments");
        char state[256];
        snprintf(state, sizeof state,
                 "workspace %d of %d, windows %d, dnd %s",
                 ws_current + 1, ws_count, backend->window_count(),
                 notifications_dnd() ? "on" : "off");
        DBusMessage *r = dbus_message_new_method_return(m);
        if (r)
            dbus_message_append_args(r, DBUS_TYPE_STRING, &state,
                                    DBUS_TYPE_INVALID);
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
