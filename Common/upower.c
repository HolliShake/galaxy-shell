/*
 * upower.c — the org.freedesktop.UPower battery client (Common/, sec 4).
 *
 * Battery state through D-Bus instead of sysfs polling: the composite
 * "DisplayDevice" carries the aggregated battery (Percentage, State,
 * TimeToEmpty/TimeToFull), and its org.freedesktop.DBus.Properties
 * PropertiesChanged signal pushes every change.  The battery applet
 * prefers this feed when UPower answered at startup and silently
 * falls back to its sysfs scan otherwise — machines without UPower
 * (or without a system bus at all) keep exactly the old behavior.
 */
#include "galaxy/galaxy.h"
#include <dbus/dbus.h>

#define UPOWER_DEST  "org.freedesktop.UPower"
#define UPOWER_DEV   "/org/freedesktop/UPower/devices/DisplayDevice"
#define UPOWER_IFACE "org.freedesktop.UPower.Device"

/* The freshest known DisplayDevice state. */
static struct {
    bool present;                    /* a successful read happened   */
    bool online;                      /* logind said UPower lives     */
    bool refresh_pending;            /* PropertiesChanged: re-read   */
    int capacity;                     /* 0..100                       */
    bool charging, full;
    long seconds_left;                /* TimeToEmpty / TimeToFull     */
} s;

/* State enum values (UPowerDeviceState). */
enum { UPOWER_EMPTY = 4, UPOWER_FULLY_CHARGED = 5, UPOWER_CHARGING = 1 };

/*
 * get_number() — the numeric value out of a VARIANT iterator (the
 * value half of one a{sv} dict entry): double, int64, uint64 or
 * uint32, normalized to a double.  Booleans are handled separately.
 */
static bool get_number(DBusMessageIter *variant, double *out)
{
    if (dbus_message_iter_get_arg_type(variant) != DBUS_TYPE_VARIANT)
        return false;
    DBusMessageIter inner;
    dbus_message_iter_recurse(variant, &inner);
    switch (dbus_message_iter_get_arg_type(&inner)) {
    case DBUS_TYPE_DOUBLE: {
        double v;
        dbus_message_iter_get_basic(&inner, &v);
        *out = v;
        return true;
    }
    case DBUS_TYPE_INT64: {
        dbus_int64_t v;
        dbus_message_iter_get_basic(&inner, &v);
        *out = (double)v;
        return true;
    }
    case DBUS_TYPE_UINT64: {
        dbus_uint64_t v;
        dbus_message_iter_get_basic(&inner, &v);
        *out = (double)v;
        return true;
    }
    case DBUS_TYPE_UINT32: {
        dbus_uint32_t v;
        dbus_message_iter_get_basic(&inner, &v);
        *out = (double)v;
        return true;
    }
    default:
        return false;
    }
}

static bool read_all(DBusMessage *reply)
{
    if (!reply ||
            dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_ERROR)
        return false;
    DBusMessageIter array;
    if (!dbus_message_iter_init(reply, &array) ||
            dbus_message_iter_get_arg_type(&array) != DBUS_TYPE_ARRAY)
        return false;
    DBusMessageIter dict_entry;
    dbus_message_iter_recurse(&array, &dict_entry);   /* a{sv} */
    bool have_any = false;
    while (dbus_message_iter_get_arg_type(&dict_entry) ==
           DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter fields;
        dbus_message_iter_recurse(&dict_entry, &fields);
        const char *key = nullptr;
        if (dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_STRING) {
            dbus_message_iter_next(&dict_entry);
            continue;                      /* malformed entry */
        }
        dbus_message_iter_get_basic(&fields, &key);
        if (!key || !dbus_message_iter_next(&fields)) {
            dbus_message_iter_next(&dict_entry);
            continue;                      /* no value half */
        }

        double value = 0.0;
        dbus_bool_t flag = FALSE;
        if (strcmp(key, "IsPresent") == 0 &&
                dbus_message_iter_get_arg_type(&fields) ==
                    DBUS_TYPE_VARIANT) {
            DBusMessageIter variant;
            dbus_message_iter_recurse(&fields, &variant);
            if (dbus_message_iter_get_arg_type(&variant) ==
                    DBUS_TYPE_BOOLEAN) {
                dbus_message_iter_get_basic(&variant, &flag);
                s.present = flag;
                have_any = true;
            }
        } else if (get_number(&fields, &value)) {
            if (strcmp(key, "Percentage") == 0) {
                s.capacity = (int)(value + 0.5);
                have_any = true;
            } else if (strcmp(key, "State") == 0) {
                s.charging = ((int)value == UPOWER_CHARGING);
                s.full = ((int)value == UPOWER_FULLY_CHARGED);
                have_any = true;
            } else if (strcmp(key, "TimeToEmpty") == 0) {
                if (!s.charging)
                    s.seconds_left = (long)value;
                have_any = true;
            } else if (strcmp(key, "TimeToFull") == 0) {
                if (s.charging)
                    s.seconds_left = (long)value;
                have_any = true;
            }
        }
        dbus_message_iter_next(&dict_entry);
    }
    return have_any;
}

/*
 * upower_handler() — PropertiesChanged on the DisplayDevice.  Only
 * latches a flag: the re-read itself is a BLOCKING call, and libdbus
 * is not reentrant — running it from inside the dispatch handler
 * re-enters the connection and crashes.  upower_tick() performs the
 * refresh from the main loop.
 */
static bool upower_handler(DBusMessage *message, void *user)
{
    (void)user;
    if (!dbus_message_is_signal(message,
                                "org.freedesktop.DBus.Properties",
                                "PropertiesChanged"))
        return false;
    const char *path = dbus_message_get_path(message);
    if (!path || strcmp(path, UPOWER_DEV) != 0)
        return false;
    s.refresh_pending = true;               /* re-read on the next tick */
    return true;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

bool upower_available(void)
{
    return s.online;
}

/*
 * upower_battery() — the freshest UPower state; false when UPower
 * has not answered (the applet then uses its sysfs scan).
 */
bool upower_battery(int *capacity, bool *charging, bool *full,
                    long *seconds_left)
{
    if (!s.online || !s.present)
        return false;
    if (capacity)
        *capacity = s.capacity;
    if (charging)
        *charging = s.charging;
    if (full)
        *full = s.full;
    if (seconds_left)
        *seconds_left = s.seconds_left;
    return true;
}

void upower_refresh(void)
{
    DBusConnection *bus = sbus_connection();
    if (!bus)
        return;
    DBusMessage *call = dbus_message_new_method_call(
        UPOWER_DEST, UPOWER_DEV, "org.freedesktop.DBus.Properties",
        "GetAll");
    if (!call)
        return;
    const char *iface = UPOWER_IFACE;
    dbus_message_append_args(call, DBUS_TYPE_STRING, &iface,
                             DBUS_TYPE_INVALID);
    DBusPendingCall *pending = nullptr;
    if (dbus_connection_send_with_reply(bus, call, &pending, 2000) &&
            pending) {
        dbus_pending_call_block(pending);
        DBusMessage *reply = dbus_pending_call_steal_reply(pending);
        if (read_all(reply)) {
            s.online = true;
            panel_applet_touch("battery");
            panel_update();
        }
        if (reply)
            dbus_message_unref(reply);
        dbus_pending_call_unref(pending);
    }
    dbus_message_unref(call);
}

void upower_init(void)
{
    if (!sbus_connected())
        return;
    sbus_add_handler(upower_handler, nullptr);
    DBusError error;
    dbus_error_init(&error);
    dbus_bus_add_match(sbus_connection(),
        "type='signal',interface='org.freedesktop.DBus.Properties',"
        "member='PropertiesChanged',path='" UPOWER_DEV "'", &error);
    dbus_error_free(&error);
    upower_refresh();
    if (s.online)
        fprintf(stderr, GALAXY_NAME ": UPower battery feed enabled\n");
}

/*
 * upower_tick() — once per main-loop pass: perform a PropertiesChanged-
 * triggered re-read OUTSIDE the dispatch handler (libdbus is not
 * reentrant; the blocking GetAll belongs on the main loop).
 */
void upower_tick(void)
{
    if (s.refresh_pending) {
        s.refresh_pending = false;
        upower_refresh();
    }
}

void upower_shutdown(void)
{
    /* the shared system bus owns the connection; nothing to free */
}
