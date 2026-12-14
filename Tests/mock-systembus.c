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
 *   strict          toggle strict argument checking: every power call
 *                   (Suspend/PowerOff/Reboot) is answered with the
 *                   polkit-style "Interactive authentication required"
 *                   error — the reply the shell must surface
 *
 * Strict mode is also on from the start when
 * MOCK_LOGIN1_REQUIRE_INTERACTIVE=1 is set in the mock's environment.
 *
 * Argument checking (always on, matching the REAL logind API):
 *   Manager.TerminateSession answers org.freedesktop.DBus.Error.
 *   InvalidArgs unless its single argument is a STRING — the old shell
 *   sent an object path and a real logind rejected the logout with
 *   exactly this error, which the old mock (accepting anything) hid.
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

/* Strict mode (the "strict" stdin command): while on, the power calls
 * are answered with the error a real logind + polkit give a caller
 * that passed interactive = FALSE and is not authorized — the exact
 * failure mode the shell's session menu used to hit silently. */
static bool s_strict = false;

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

static void reply_error(DBusMessage *m, const char *name,
                        const char *text)
{
    DBusMessage *r = dbus_message_new_error(m, name, text);
    if (r) {
        dbus_connection_send(bus, r, nullptr);
        dbus_message_unref(r);
    }
}

/* The first argument's D-Bus type, or 0 when the call has none. */
static int first_arg_type(DBusMessage *m)
{
    DBusMessageIter it;
    if (!dbus_message_iter_init(m, &it))
        return 0;
    return dbus_message_iter_get_arg_type(&it);
}

/* The boolean "interactive" argument of the power calls (or -1 when
 * the call has none). */
static int interactive_flag(DBusMessage *m)
{
    DBusMessageIter it;
    if (!dbus_message_iter_init(m, &it))
        return -1;
    if (dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_BOOLEAN)
        return -1;
    dbus_bool_t on = FALSE;
    dbus_message_iter_get_basic(&it, &on);
    return on ? 1 : 0;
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
             strcmp(member, "Reboot") == 0 ||
             strcmp(member, "Hibernate") == 0)) {
        int interactive = interactive_flag(m);
        fprintf(stderr, "login1: %s called interactive=%d\n",
                member, interactive);
        if (s_strict) {
            /* the "not authorized / agent dismissed" outcome: the error
             * reply a real logind sends back, which the shell's reply
             * callback must surface (the old pop_message() drain
             * discarded it — nothing ever happened) */
            reply_error(m, DBUS_ERROR_ACCESS_DENIED,
                        "Interactive authentication required.");
        } else {
            DBusMessage *r = dbus_message_new_method_return(m);
            dbus_connection_send(bus, r, nullptr);
            dbus_message_unref(r);
        }
    } else if (strcmp(iface, "org.freedesktop.login1.Manager") == 0 &&
            strcmp(member, "TerminateSession") == 0) {
        int type = first_arg_type(m);
        if (type != DBUS_TYPE_STRING) {
            /* a real logind takes the session id as a string (s); the
             * object path the old shell sent lands here */
            fprintf(stderr, "login1: TerminateSession rejected: "
                    "argument type %d is not a string\n", type);
            reply_error(m, DBUS_ERROR_INVALID_ARGS,
                        "Manager.TerminateSession takes the session id "
                        "as a string, not an object path.");
        } else {
            const char *id = nullptr;
            DBusMessageIter it;
            if (dbus_message_iter_init(m, &it))
                dbus_message_iter_get_basic(&it, &id);
            fprintf(stderr, "login1: TerminateSession called with '%s'\n",
                    id ? id : "?");
            DBusMessage *r = dbus_message_new_method_return(m);
            dbus_connection_send(bus, r, nullptr);
            dbus_message_unref(r);
        }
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
    if (getenv("MOCK_LOGIN1_REQUIRE_INTERACTIVE"))
        s_strict = true;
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
                    if (strncmp(line, "strict", 6) == 0) {
                        s_strict = !s_strict;
                        fprintf(stderr,
                                "mock: strict mode %s\n",
                                s_strict ? "on" : "off");
                    } else if (strncmp(line, "sleep", 5) == 0) {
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
