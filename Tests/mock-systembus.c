/*
 * mock-systembus.c — a mock org.freedesktop.login1 + org.freedesktop.UPower
 * for the smoke suite's session-services run (Tests/, section 4).
 *
 * Connects to the private dbus-daemon the test starts as the "system
 * bus" (DBUS_SYSTEM_BUS_ADDRESS), owns both service names, answers
 * the calls GalaxyShell makes and logs every one to stderr:
 *
 *   login1.Manager.ListSeats            -> ["seat0"]
 *   login1.Manager.Inhibit(sleep)       -> a dummy unix fd
 *   login1.Manager.Suspend/PowerOff/Reboot/TerminateSession -> log
 *   UPower.Device.GetAll(DisplayDevice) -> the battery fixture
 *
 * Stdin commands drive its signal side (one line per command, so the
 * shell script can pipe a plan through it):
 *   sleep           emit PrepareForSleep(true)
 *   wake            emit PrepareForSleep(false) — the wake-up side
 *   batt P C        emit PropertiesChanged on DisplayDevice
 *                   (P = percent, C = 1 charging / 0 discharging)
 *
 * Usage: mock-systembus 2>mockbus.log
 * Needs a session-style dbus-daemon at DBUS_SYSTEM_BUS_ADDRESS.
 */
#include <galaxy/galaxy.h>
#include <dbus/dbus.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <sys/select.h>

/* The battery fixture the mock reports; changed by "batt" commands. */
static int s_percent = 55;
static int s_charging = 1;

static DBusConnection *bus;

static void emit_signal(const char *path, const char *iface,
                        const char *name, int first_type, void *first)
{
    DBusMessage *sig = dbus_message_new_signal(path, iface, name);
    if (!sig)
        return;
    if (first_type != DBUS_TYPE_INVALID)
        dbus_message_append_args(sig, first_type, first, DBUS_TYPE_INVALID);
    dbus_connection_send(bus, sig, nullptr);
    dbus_message_unref(sig);
    dbus_connection_flush(bus);
}

static void emit_battery_changed(void)
{
    /* org.freedesktop.DBus.Properties.PropertiesChanged(iface, a{sv}, as) */
    DBusMessage *sig = dbus_message_new_signal(
        "/org/freedesktop/UPower/devices/DisplayDevice",
        "org.freedesktop.DBus.Properties", "PropertiesChanged");
    if (!sig)
        return;
    const char *iface = "org.freedesktop.UPower.Device";
    DBusMessageIter args, dict, entry, variant;
    dbus_message_iter_init_append(sig, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY,
                                      nullptr, &entry);
    const char *key = "Percentage";
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "d",
                                      &variant);
    double pct = s_percent;
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_DOUBLE, &pct);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(&dict, &entry);
    dbus_message_iter_close_container(&args, &dict);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "s", &dict);
    dbus_message_iter_close_container(&args, &dict);
    dbus_connection_send(bus, sig, nullptr);
    dbus_message_unref(sig);
    dbus_connection_flush(bus);
}

static DBusHandlerResult on_message(DBusConnection *c, DBusMessage *m,
                                    void *user)
{
    (void)c; (void)user;
    const char *member = dbus_message_get_member(m);
    const char *iface = dbus_message_get_interface(m);
    if (!member || !iface)
        return DBUS_HANDLER_RESULT_HANDLED;

    if (strcmp(iface, "org.freedesktop.login1.Manager") == 0 &&
            strcmp(member, "ListSeats") == 0) {
        fprintf(stderr, "login1: ListSeats\n");
        DBusMessage *r = dbus_message_new_method_return(m);
        const char *seat = "seat0";
        dbus_message_append_args(r, DBUS_TYPE_STRING, &seat,
                                 DBUS_TYPE_INVALID);
        dbus_connection_send(bus, r, nullptr);
        dbus_message_unref(r);
    } else if (strcmp(iface, "org.freedesktop.login1.Manager") == 0 &&
            strcmp(member, "Inhibit") == 0) {
        fprintf(stderr, "login1: Inhibit\n");
        DBusMessage *r = dbus_message_new_method_return(m);
        int fd = open("/dev/null", O_RDONLY);
        if (fd >= 0)
            dbus_message_append_args(r, DBUS_TYPE_UNIX_FD, &fd,
                                     DBUS_TYPE_INVALID);
        dbus_connection_send(bus, r, nullptr);
        dbus_message_unref(r);
    } else if (strcmp(iface, "org.freedesktop.login1.Manager") == 0 &&
            (strcmp(member, "Suspend") == 0 ||
             strcmp(member, "PowerOff") == 0 ||
             strcmp(member, "Reboot") == 0)) {
        fprintf(stderr, "login1: %s called\n", member);
        DBusMessage *r = dbus_message_new_method_return(m);
        dbus_connection_send(bus, r, nullptr);
        dbus_message_unref(r);
    } else if (strcmp(iface, "org.freedesktop.login1.Manager") == 0 &&
            strcmp(member, "TerminateSession") == 0) {
        fprintf(stderr, "login1: TerminateSession called\n");
        DBusMessage *r = dbus_message_new_method_return(m);
        dbus_connection_send(bus, r, nullptr);
        dbus_message_unref(r);
    } else if (strcmp(iface, "org.freedesktop.DBus.Properties") == 0 &&
            strcmp(member, "GetAll") == 0) {
        fprintf(stderr, "upower: GetAll DisplayDevice (%d%% %s)\n",
                s_percent, s_charging ? "charging" : "discharging");
        DBusMessage *r = dbus_message_new_method_return(m);
        DBusMessageIter args, dict, entry, variant;
        dbus_message_iter_init_append(r, &args);
        dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}",
                                         &dict);

        static const char *keys[] = { "IsPresent", "Percentage", "State",
                                      "TimeToFull" };
        for (int i = 0; i < 4; i++) {
            dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY,
                                              nullptr, &entry);
            dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING,
                                           &keys[i]);
            const char *type = i == 2 ? "u" : (i == 1 ? "d" : "b");
            if (i == 3)
                type = "x";
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                             type, &variant);
            if (i == 0) {
                dbus_bool_t present = TRUE;
                dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN,
                                               &present);
            } else if (i == 1) {
                double pct = s_percent;
                dbus_message_iter_append_basic(&variant, DBUS_TYPE_DOUBLE,
                                               &pct);
            } else if (i == 2) {
                dbus_uint32_t state = s_charging ? 1 : 2;
                dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT32,
                                               &state);
            } else {
                dbus_int64_t secs = s_charging ? 3600 : 5400;
                dbus_message_iter_append_basic(&variant, DBUS_TYPE_INT64,
                                               &secs);
            }
            dbus_message_iter_close_container(&entry, &variant);
            dbus_message_iter_close_container(&dict, &entry);
        }
        dbus_message_iter_close_container(&args, &dict);
        dbus_connection_send(bus, r, nullptr);
        dbus_message_unref(r);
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
        fprintf(stderr, "mock: cannot connect: %s\n",
                error.message ? error.message : "unknown");
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    if (dbus_bus_request_name(bus, "org.freedesktop.login1",
                              DBUS_NAME_FLAG_DO_NOT_QUEUE,
                              &error) != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "mock: cannot own login1\n");
        return 1;
    }
    if (dbus_bus_request_name(bus, "org.freedesktop.UPower",
                              DBUS_NAME_FLAG_DO_NOT_QUEUE,
                              &error) != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "mock: cannot own UPower\n");
        return 1;
    }
    if (!dbus_connection_add_filter(bus, on_message, nullptr, nullptr)) {
        fprintf(stderr, "mock: cannot install the filter\n");
        return 1;
    }
    fprintf(stderr, "mock: ready\n");

    /* The canonical libdbus loop: read_write_dispatch services the bus
     * (filters included) with a small timeout; stdin is drained
     * non-blocking in between, so commands and calls never block each
     * other. */
    fcntl(STDIN_FILENO, F_SETFL,
          fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
    char line[128];
    int line_len = 0;
    bool stdin_open = true;
    while (true) {
        while (stdin_open) {
            char chunk[64];
            ssize_t got = read(STDIN_FILENO, chunk, sizeof chunk);
            if (got < 0)
                break;                      /* EAGAIN: nothing to read */
            if (got == 0) {
                stdin_open = false;          /* writer closed: serve on */
                break;
            }
            for (ssize_t i = 0; i < got; i++) {
                if (chunk[i] == '\n' || line_len >= (int)sizeof line - 1) {
                    line[line_len] = '\0';
                    line_len = 0;
                    if (strncmp(line, "sleep", 5) == 0) {
                        dbus_bool_t start = TRUE;
                        emit_signal("/org/freedesktop/login1",
                                    "org.freedesktop.login1.Manager",
                                    "PrepareForSleep", DBUS_TYPE_BOOLEAN,
                                    &start);
                        fprintf(stderr,
                                "mock: PrepareForSleep(true) emitted\n");
                    } else if (strncmp(line, "wake", 4) == 0) {
                        dbus_bool_t start = FALSE;
                        emit_signal("/org/freedesktop/login1",
                                    "org.freedesktop.login1.Manager",
                                    "PrepareForSleep", DBUS_TYPE_BOOLEAN,
                                    &start);
                        fprintf(stderr,
                                "mock: PrepareForSleep(false) emitted\n");
                    } else if (strncmp(line, "batt ", 5) == 0) {
                        int pct = 0, charging = 0;
                        if (sscanf(line + 5, "%d %d", &pct, &charging) == 2) {
                            s_percent = pct;
                            s_charging = charging;
                            emit_battery_changed();
                            fprintf(stderr,
                                    "mock: battery %d%% %s emitted\n", pct,
                                    charging ? "charging" : "discharging");
                        }
                    }
                } else {
                    line[line_len++] = chunk[i];
                }
            }
        }
        if (!dbus_connection_read_write_dispatch(bus, 50))
            break;                          /* bus disconnected */
    }
    return 0;
}
