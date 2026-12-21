/*
 * mock-networkmanager.c — a mock org.freedesktop.NetworkManager for the
 * stabilization suite (Tests/).
 *
 * Connects to the private dbus-daemon the test starts as the "system"
 * bus (DBUS_SYSTEM_BUS_ADDRESS, the same trick as mock-systembus.c),
 * owns org.freedesktop.NetworkManager and answers the surface the REAL
 * nm-applet needs to start and dock its tray icon:
 *
 *   Properties.GetAll(/org/freedesktop/NetworkManager)
 *       -> NetworkingEnabled, State (connected), Version, Wwan*,
 *          Connectivity
 *   NetworkManager.GetDevices / GetAllDevices -> (ao) {}
 *   NetworkManager.GetPermissions -> a{ss} all-yes
 *   NetworkManager.CheckPermissions -> empty return
 *   Settings.ListConnections -> (ao) {}
 *   AgentManager.Register(agent) -> empty return
 *
 * Every call is logged to stderr ("nm: <interface>.<member>") so the
 * harness artifacts show what the applet asked for; unknown methods
 * get an empty method return (and a log line), which keeps libnm's
 * startup path going.
 *
 * Usage: mock-networkmanager 2>mocknm.log
 * Needs a session-style dbus-daemon at DBUS_SYSTEM_BUS_ADDRESS.
 */
#include <dbus/dbus.h>
#include <stdio.h>
#include <string.h>

static DBusConnection *bus;

static void reply_empty(DBusMessage *m)
{
    DBusMessage *r = dbus_message_new_method_return(m);
    if (r) {
        dbus_connection_send(bus, r, nullptr);
        dbus_message_unref(r);
    }
}

/* one a{sv} entry: a string key + a variant of the given type/value */
static void dict_put(DBusMessageIter *dict, const char *key, int type,
                     void *value)
{
    DBusMessageIter entry, variant;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                      &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    const char *sig = type == DBUS_TYPE_BOOLEAN ? "b"
                    : type == DBUS_TYPE_UINT32 ? "u" : "s";
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, sig,
                                      &variant);
    dbus_message_iter_append_basic(&variant, type, value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

/* GetAll for the NM manager object: the properties nm-applet reads */
static void reply_manager_props(DBusMessage *m)
{
    DBusMessage *r = dbus_message_new_method_return(m);
    if (!r)
        return;
    DBusMessageIter args, dict;
    dbus_message_iter_init_append(r, &args);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &dict);

    dbus_bool_t yes = TRUE, no = FALSE;
    dbus_uint32_t state = 70;     /* NM_STATE_CONNECTED_GLOBAL */
    dbus_uint32_t connectivity = 4; /* FULL */
    const char *version = "1.36.0";
    dict_put(&dict, "NetworkingEnabled", DBUS_TYPE_BOOLEAN, &yes);
    dict_put(&dict, "State", DBUS_TYPE_UINT32, &state);
    dict_put(&dict, "Connectivity", DBUS_TYPE_UINT32, &connectivity);
    dict_put(&dict, "Version", DBUS_TYPE_STRING, &version);
    dict_put(&dict, "WwanHardwareEnabled", DBUS_TYPE_BOOLEAN, &no);
    dict_put(&dict, "WwanEnabled", DBUS_TYPE_BOOLEAN, &no);
    dict_put(&dict, "WimaxHardwareEnabled", DBUS_TYPE_BOOLEAN, &no);
    dict_put(&dict, "WimaxEnabled", DBUS_TYPE_BOOLEAN, &no);
    dict_put(&dict, "WiredEnabled", DBUS_TYPE_BOOLEAN, &yes);
    dict_put(&dict, "WirelessEnabled", DBUS_TYPE_BOOLEAN, &yes);
    dict_put(&dict, "WirelessHardwareEnabled", DBUS_TYPE_BOOLEAN, &yes);

    dbus_message_iter_close_container(&args, &dict);
    dbus_connection_send(bus, r, nullptr);
    dbus_message_unref(r);
}

/* GetPermissions: the a{ss} nm-applet polls to decide what it may do */
static void reply_permissions(DBusMessage *m)
{
    static const char *keys[] = {
        "org.freedesktop.NetworkManager.enable-disable-network",
        "org.freedesktop.NetworkManager.enable-disable-wifi",
        "org.freedesktop.NetworkManager.enable-disable-wwan",
        "org.freedesktop.NetworkManager.wifi.scan",
        "org.freedesktop.NetworkManager.settings.modify.system",
        "org.freedesktop.NetworkManager.settings.modify.own",
        "org.freedesktop.NetworkManager.network-control",
        "org.freedesktop.NetworkManager.wifi.share.open",
        "org.freedesktop.NetworkManager.wifi.share.protected",
    };
    DBusMessage *r = dbus_message_new_method_return(m);
    if (!r)
        return;
    DBusMessageIter args, dict, entry;
    dbus_message_iter_init_append(r, &args);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{ss}", &dict);
    const char *yes = "yes";
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &keys[i]);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &yes);
        dbus_message_iter_close_container(&dict, &entry);
    }
    dbus_message_iter_close_container(&args, &dict);
    dbus_connection_send(bus, r, nullptr);
    dbus_message_unref(r);
}

/* (ao) {} — the empty device / connection lists */
static void reply_empty_object_array(DBusMessage *m)
{
    DBusMessage *r = dbus_message_new_method_return(m);
    if (!r)
        return;
    DBusMessageIter args, array;
    dbus_message_iter_init_append(r, &args);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "o", &array);
    dbus_message_iter_close_container(&args, &array);
    dbus_connection_send(bus, r, nullptr);
    dbus_message_unref(r);
}

static DBusHandlerResult on_message(DBusConnection *c, DBusMessage *m,
                                    void *user)
{
    (void)c; (void)user;
    const char *member = dbus_message_get_member(m);
    const char *iface = dbus_message_get_interface(m);
    if (!member || !iface)
        return DBUS_HANDLER_RESULT_HANDLED;
    fprintf(stderr, "nm: %s.%s\n", iface, member);

    if (strcmp(iface, "org.freedesktop.DBus.Properties") == 0) {
        /* which object was asked? the manager object gets the NM set,
         * everything else an empty dict */
        const char *path = dbus_message_get_path(m);
        if (strcmp(member, "Get") == 0) {
            /* per-property Get: give the manager's State when asked —
             * nm-applet mostly uses GetAll, but tolerate Get too */
            reply_empty(m);
        } else if (strcmp(member, "GetAll") == 0) {
            if (path &&
                    strcmp(path, "/org/freedesktop/NetworkManager") == 0)
                reply_manager_props(m);
            else
                reply_empty(m);   /* devices, settings, access points */
        } else {
            reply_empty(m);
        }
    } else if (strcmp(member, "GetDevices") == 0 ||
               strcmp(member, "GetAllDevices") == 0 ||
               strcmp(member, "ListConnections") == 0) {
        reply_empty_object_array(m);
    } else if (strcmp(member, "GetPermissions") == 0) {
        reply_permissions(m);
    } else {
        /* Register (agent), CheckPermissions, ActivateConnection that
         * a user may click in the applet's own menu, unknowns: an
         * empty return keeps the client going */
        reply_empty(m);
    }
    dbus_connection_flush(bus);
    return DBUS_HANDLER_RESULT_HANDLED;
}

int main(void)
{
    DBusError error;
    dbus_error_init(&error);
    bus = dbus_bus_get(DBUS_BUS_SYSTEM, &error);
    if (!bus) {
        fprintf(stderr, "mocknm: cannot connect: %s\n",
                error.message ? error.message : "unknown");
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    if (dbus_bus_request_name(bus, "org.freedesktop.NetworkManager",
                              DBUS_NAME_FLAG_DO_NOT_QUEUE,
                              &error) != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "mocknm: cannot own NetworkManager\n");
        return 1;
    }
    if (!dbus_connection_add_filter(bus, on_message, nullptr, nullptr)) {
        fprintf(stderr, "mocknm: cannot install the filter\n");
        return 1;
    }
    fprintf(stderr, "mocknm: ready\n");
    while (dbus_connection_read_write_dispatch(bus, 100))
        ;
    return 0;
}
