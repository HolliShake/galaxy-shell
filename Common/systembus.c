/*
 * systembus.c — the shared SYSTEM bus connection (Common/, section 4).
 *
 * One private connection to the system bus, shared by the logind and
 * UPower clients (Common/logind.c, Common/upower.c): both register a
 * message handler here and the main select() loop watches a single
 * descriptor (sbus_fill_fds / sbus_dispatch), the same integration
 * pattern the session-bus modules (notifications.c, ipc.c, sni.c)
 * use.
 *
 * The connection is deliberately OPTIONAL: on systems without a
 * system bus (containers, plain X sessions without D-Bus, the test
 * sandbox) sbus_init() simply reports absence and every caller falls
 * back to its legacy path (systemctl/sysfs).  Tests point
 * DBUS_SYSTEM_BUS_ADDRESS at a private dbus-daemon that mocks
 * org.freedesktop.login1 and org.freedesktop.UPower.
 */
#include "galaxy/galaxy.h"
#include <dbus/dbus.h>

#define SBUSSER_MAX 4

static DBusConnection *bus;
static int bus_fd = -1;

/* One registered message consumer (logind, upower). */
static struct {
    SystemBusHandler handler;
    void *user;
} s_users[SBUSSER_MAX];
static int s_users_n = 0;

/*
 * dispatch_message() — hand every incoming message to all registered
 * handlers; the first that claims it (returns true) consumes it.
 */
static void dispatch_message(DBusMessage *message)
{
    for (int i = 0; i < s_users_n; i++)
        if (s_users[i].handler &&
                s_users[i].handler(message, s_users[i].user)) {
            dbus_message_unref(message);
            return;
        }
    dbus_message_unref(message);
}

bool sbus_connected(void)
{
    return bus != nullptr;
}

DBusConnection *sbus_connection(void)
{
    return bus;
}

bool sbus_add_handler(SystemBusHandler handler, void *user)
{
    if (!handler || s_users_n >= SBUSSER_MAX)
        return false;
    s_users[s_users_n].handler = handler;
    s_users[s_users_n].user = user;
    s_users_n++;
    return true;
}

void sbus_init(void)
{
    if (bus)
        return;
    /* A default system bus address that does not exist should fail
     * fast (it does); an unset one means "no system bus, use the
     * compiled default" — same policy as libdbus itself. */
    DBusError error;
    dbus_error_init(&error);
    bus = dbus_bus_get_private(DBUS_BUS_SYSTEM, &error);
    if (!bus) {
        fprintf(stderr, GALAXY_NAME ": system bus unavailable: %s\n",
                error.message ? error.message : "unknown");
        dbus_error_free(&error);
        bus = nullptr;
        return;                     /* no system bus: callers fall back */
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    if (!dbus_connection_get_unix_fd(bus, &bus_fd) ||
            bus_fd < 0 || bus_fd >= FD_SETSIZE) {
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = nullptr;
        bus_fd = -1;
        return;
    }
}

int sbus_fill_fds(fd_set *set)
{
    if (!bus || bus_fd < 0)
        return -1;
    FD_SET(bus_fd, set);
    return bus_fd;
}

void sbus_dispatch(fd_set *readable)
{
    if (!bus)
        return;
    if (readable && bus_fd >= 0 && !FD_ISSET(bus_fd, readable))
        return;
    if (!dbus_connection_read_write(bus, 0)) {
        sbus_shutdown();
        return;
    }
    DBusMessage *message;
    while ((message = dbus_connection_pop_message(bus)) != nullptr)
        dispatch_message(message);
}

void sbus_shutdown(void)
{
    if (!bus)
        return;
    dbus_connection_close(bus);
    dbus_connection_unref(bus);
    bus = nullptr;
    bus_fd = -1;
}
