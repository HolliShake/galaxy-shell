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
 *
 * Delivery note: incoming traffic MUST be drained with
 * dbus_connection_dispatch(), never with dbus_connection_pop_message().
 * libdbus only completes pending calls (the
 * dbus_pending_call_set_notify() replies the logind power actions
 * wait on, the inhibitor handshake, ...) inside dispatch(); a
 * pop_message() loop steals queued messages out of the internal
 * queue without ever completing the pending calls, so every reply
 * and every error of a Manager.Suspend/PowerOff/TerminateSession used
 * to be silently discarded — "the session action did nothing", no OSD
 * error, and the PowerCall context leaked on every click.  The filter
 * below (registered once in sbus_init) is what hands messages to the
 * consumers; sbus_dispatch() only pumps the connection.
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
 * sbus_filter() — the one libdbus filter that fans every incoming
 * message out to the registered handlers; the first that claims it
 * (returns true) consumes it.  The filter does NOT own the message
 * (libdbus keeps ownership), so nothing is unreffed here — that is
 * exactly why the old dispatch_message() path was replaced: it took
 * ownership of messages pop_message() had pulled out of the queue,
 * which skipped the pending-call completion dispatch() would have
 * done for them.
 */
static DBusHandlerResult sbus_filter(DBusConnection *connection,
                                      DBusMessage *message, void *user)
{
    (void)connection;
    (void)user;
    for (int i = 0; i < s_users_n; i++)
        if (s_users[i].handler &&
                s_users[i].handler(message, s_users[i].user))
            return DBUS_HANDLER_RESULT_HANDLED;
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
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
    /* Registered before anything else is sent: replies, errors and
     * signals all arrive through the filter from now on. */
    if (!dbus_connection_add_filter(bus, sbus_filter, nullptr, nullptr)) {
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = nullptr;
        return;
    }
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
    /* dispatch() (not pop_message(): see the delivery note at the top
     * of this file) — it pumps the connection until its queue is
     * empty, completing pending calls so the
     * dbus_pending_call_set_notify() callbacks actually fire. */
    while (dbus_connection_dispatch(bus) == DBUS_DISPATCH_DATA_REMAINS) {}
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
