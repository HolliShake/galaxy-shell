/*
 * notifications.c — the Freedesktop Notifications service on the
 * session bus, forwarding GTK/libnotify messages to the shell OSD.
 */
#include "galaxy/galaxy.h"
#include <dbus/dbus.h>

#define NOTIFICATION_LIMIT 64
#define NOTIFICATION_DEFAULT_TIMEOUT 4000

typedef struct {
    uint32_t id;
    unsigned long expires_at;
    bool active;
} Notification;

static DBusConnection *bus;
static int bus_fd = -1;
static Notification notifications[NOTIFICATION_LIMIT];
static uint32_t next_id = 1;

static void notification_closed(uint32_t id, uint32_t reason);

static Notification *notification_find(uint32_t id)
{
    for (size_t i = 0; i < NOTIFICATION_LIMIT; i++)
        if (notifications[i].active && notifications[i].id == id)
            return &notifications[i];
    return nullptr;
}

static Notification *notification_slot(void)
{
    Notification *oldest = nullptr;
    for (size_t i = 0; i < NOTIFICATION_LIMIT; i++) {
        Notification *n = &notifications[i];
        if (!n->active)
            return n;
        if (!oldest || n->expires_at < oldest->expires_at)
            oldest = n;
    }
    if (oldest) {
        osd_notification_close(oldest->id);
        notification_closed(oldest->id, 3);
        oldest->active = false;
    }
    return oldest;
}

static void notification_closed(uint32_t id, uint32_t reason)
{
    if (!bus)
        return;
    DBusMessage *signal = dbus_message_new_signal(
            "/org/freedesktop/Notifications",
            "org.freedesktop.Notifications", "NotificationClosed");
    if (!signal) {
        fprintf(stderr, GALAXY_NAME ": could not allocate notification close signal\n");
        return;
    }
    if (!dbus_message_append_args(signal,
                DBUS_TYPE_UINT32, &id,
                DBUS_TYPE_UINT32, &reason,
                DBUS_TYPE_INVALID)) {
        dbus_message_unref(signal);
        return;
    }
    if (!dbus_connection_send(bus, signal, nullptr))
        fprintf(stderr, GALAXY_NAME ": could not queue notification close signal\n");
    dbus_message_unref(signal);
}

static DBusMessage *method_error(DBusMessage *message, const char *name,
                                 const char *text)
{
    return dbus_message_new_error(message, name, text);
}

static DBusMessage *method_return(DBusMessage *message)
{
    return dbus_message_new_method_return(message);
}

static void reply(DBusMessage *message, DBusMessage *response)
{
    if (!response) {
        fprintf(stderr, GALAXY_NAME ": could not allocate notification reply\n");
        return;
    }
    if (!dbus_connection_send(bus, response, nullptr))
        fprintf(stderr, GALAXY_NAME ": could not queue notification reply\n");
    dbus_message_unref(response);
}

static bool read_string(DBusMessageIter *iter, const char **value)
{
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_STRING)
        return false;
    dbus_message_iter_get_basic(iter, value);
    return dbus_message_iter_next(iter);
}

static DBusMessage *handle_notify(DBusMessage *message)
{
    DBusMessageIter iter;
    if (!dbus_message_iter_init(message, &iter))
        return method_error(message, DBUS_ERROR_INVALID_ARGS,
                            "Notify requires the standard notification arguments");

    const char *app_name, *app_icon, *summary, *body;
    if (!read_string(&iter, &app_name) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_UINT32)
        goto invalid_args;
    uint32_t replaces_id;
    dbus_message_iter_get_basic(&iter, &replaces_id);
    if (!dbus_message_iter_next(&iter) ||
            !read_string(&iter, &app_icon) ||
            !read_string(&iter, &summary) ||
            !read_string(&iter, &body) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY)
        goto invalid_args;
    (void)app_icon;
    (void)app_name;

    if (!dbus_message_iter_next(&iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY)
        goto invalid_args;
    DBusMessageIter hints;
    dbus_message_iter_recurse(&iter, &hints);
    if (!dbus_message_iter_next(&iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INT32)
        goto invalid_args;
    int32_t expire_timeout;
    dbus_message_iter_get_basic(&iter, &expire_timeout);

    Notification *n = replaces_id ? notification_find(replaces_id) : nullptr;
    if (!n) {
        n = notification_slot();
        if (!n)
            return method_error(message, DBUS_ERROR_NO_MEMORY,
                                "Notification capacity is exhausted");
        do {
            n->id = next_id++;
            if (next_id == 0)
                next_id = 1;
        } while (notification_find(n->id));
    }

    int timeout = expire_timeout;
    if (timeout == 0)
        timeout = NOTIFICATION_DEFAULT_TIMEOUT;
    if (timeout < -1)
        timeout = NOTIFICATION_DEFAULT_TIMEOUT;

    char title[96];
    char text[160];
    snprintf(title, sizeof title, "%s", summary && *summary
            ? summary : "Notification");
    if (body && *body && app_name && *app_name)
        snprintf(text, sizeof text, "%s: %s", app_name, body);
    else if (body && *body)
        snprintf(text, sizeof text, "%s", body);
    else
        snprintf(text, sizeof text, "%s", app_name ? app_name : "");

    n->active = true;
    n->expires_at = timeout < 0 ? ULONG_MAX
        : now_ms() + (unsigned long)timeout;
    osd_notification(n->id, title, text, timeout);

    DBusMessage *response = method_return(message);
    if (!response)
        return nullptr;
    if (!dbus_message_append_args(response, DBUS_TYPE_UINT32, &n->id,
                                  DBUS_TYPE_INVALID)) {
        dbus_message_unref(response);
        return method_error(message, DBUS_ERROR_NO_MEMORY,
                            "Could not build notification reply");
    }
    return response;

invalid_args:
    return method_error(message, DBUS_ERROR_INVALID_ARGS,
                        "Notify requires the standard notification arguments");
}

static DBusMessage *handle_capabilities(DBusMessage *message)
{
    DBusMessage *response = method_return(message);
    if (!response)
        return nullptr;
    DBusMessageIter iter, array;
    dbus_message_iter_init_append(response, &iter);
    if (!dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY,
                                           DBUS_TYPE_STRING_AS_STRING, &array)) {
        dbus_message_unref(response);
        return method_error(message, DBUS_ERROR_NO_MEMORY,
                            "Could not build notification capabilities");
    }
    const char *capability = "body";
    if (!dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING, &capability) ||
            !dbus_message_iter_close_container(&iter, &array)) {
        dbus_message_unref(response);
        return method_error(message, DBUS_ERROR_NO_MEMORY,
                            "Could not build notification capabilities");
    }
    return response;
}

static DBusMessage *handle_server_information(DBusMessage *message)
{
    DBusMessage *response = method_return(message);
    if (!response)
        return nullptr;
    const char *name = GALAXY_NAME;
    const char *vendor = "GalaxyShell";
    const char *version = "1.0";
    const char *spec_version = "1.2";
    if (!dbus_message_append_args(response,
                DBUS_TYPE_STRING, &name,
                DBUS_TYPE_STRING, &vendor,
                DBUS_TYPE_STRING, &version,
                DBUS_TYPE_STRING, &spec_version,
                DBUS_TYPE_INVALID)) {
        dbus_message_unref(response);
        return method_error(message, DBUS_ERROR_NO_MEMORY,
                            "Could not build notification server information");
    }
    return response;
}

static DBusMessage *handle_close(DBusMessage *message)
{
    DBusMessageIter iter;
    uint32_t id;
    if (!dbus_message_iter_init(message, &iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_UINT32)
        return method_error(message, DBUS_ERROR_INVALID_ARGS,
                            "CloseNotification requires a notification ID");
    dbus_message_iter_get_basic(&iter, &id);
    Notification *n = notification_find(id);
    if (n) {
        n->active = false;
        osd_notification_close(id);
        notification_closed(id, 3);
    }
    return method_return(message);
}

static DBusMessage *handle_introspect(DBusMessage *message)
{
    static const char xml[] =
        "<node>"
        "<interface name='org.freedesktop.Notifications'>"
        "<method name='GetCapabilities'><arg type='as' direction='out'/></method>"
        "<method name='Notify'>"
        "<arg type='s' direction='in'/><arg type='u' direction='in'/>"
        "<arg type='s' direction='in'/><arg type='s' direction='in'/>"
        "<arg type='s' direction='in'/><arg type='as' direction='in'/>"
        "<arg type='a{sv}' direction='in'/><arg type='i' direction='in'/>"
        "<arg type='u' direction='out'/></method>"
        "<method name='CloseNotification'><arg type='u' direction='in'/></method>"
        "<method name='GetServerInformation'>"
        "<arg type='s' direction='out'/><arg type='s' direction='out'/>"
        "<arg type='s' direction='out'/><arg type='s' direction='out'/>"
        "</method></interface></node>";
    DBusMessage *response = method_return(message);
    if (!response)
        return nullptr;
    const char *value = xml;
    if (!dbus_message_append_args(response, DBUS_TYPE_STRING, &value,
                                  DBUS_TYPE_INVALID)) {
        dbus_message_unref(response);
        return method_error(message, DBUS_ERROR_NO_MEMORY,
                            "Could not build introspection response");
    }
    return response;
}

static void dispatch_message(DBusMessage *message)
{
    if (dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_METHOD_CALL)
        return;
    const char *path = dbus_message_get_path(message);
    const char *interface = dbus_message_get_interface(message);
    const char *member = dbus_message_get_member(message);
    if (!path || !member)
        return;

    DBusMessage *response = nullptr;
    if (strcmp(path, "/org/freedesktop/Notifications") == 0 &&
            (!interface || strcmp(interface, "org.freedesktop.Notifications") == 0)) {
        if (strcmp(member, "Notify") == 0)
            response = handle_notify(message);
        else if (strcmp(member, "GetCapabilities") == 0)
            response = handle_capabilities(message);
        else if (strcmp(member, "GetServerInformation") == 0)
            response = handle_server_information(message);
        else if (strcmp(member, "CloseNotification") == 0)
            response = handle_close(message);
    } else if (strcmp(path, "/org/freedesktop/Notifications") == 0 &&
            interface &&
            strcmp(interface, "org.freedesktop.DBus.Introspectable") == 0 &&
            strcmp(member, "Introspect") == 0) {
        response = handle_introspect(message);
    }

    if (!response)
        response = method_error(message, DBUS_ERROR_UNKNOWN_METHOD,
                                "Unknown notification method");
    reply(message, response);
}

void notifications_init(void)
{
    if (!getenv("DBUS_SESSION_BUS_ADDRESS") ||
            !*getenv("DBUS_SESSION_BUS_ADDRESS")) {
        fprintf(stderr, GALAXY_NAME
                ": session bus unavailable; desktop notifications are disabled\n");
        return;
    }

    DBusError error;
    dbus_error_init(&error);
    bus = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!bus) {
        fprintf(stderr, GALAXY_NAME ": cannot connect to session bus: %s\n",
                error.message ? error.message : "unknown D-Bus error");
        dbus_error_free(&error);
        return;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    int result = dbus_bus_request_name(bus, "org.freedesktop.Notifications",
                                      DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
    if (dbus_error_is_set(&error) || result != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, GALAXY_NAME
                ": cannot own org.freedesktop.Notifications%s%s\n",
                error.message ? ": " : "",
                error.message ? error.message : "");
        dbus_error_free(&error);
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = nullptr;
        return;
    }
    if (!dbus_connection_get_unix_fd(bus, &bus_fd) ||
            bus_fd < 0 || bus_fd >= FD_SETSIZE) {
        fprintf(stderr, GALAXY_NAME
                ": session bus transport has no usable select descriptor\n");
        dbus_bus_release_name(bus, "org.freedesktop.Notifications", nullptr);
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = nullptr;
        bus_fd = -1;
        return;
    }
    fprintf(stderr, GALAXY_NAME ": Freedesktop notifications enabled\n");
}

int notifications_fill_fds(fd_set *set)
{
    if (!bus || bus_fd < 0)
        return -1;
    FD_SET(bus_fd, set);
    return bus_fd;
}

void notifications_dispatch(fd_set *readable)
{
    if (!bus)
        return;
    if (readable && bus_fd >= 0 && !FD_ISSET(bus_fd, readable))
        return;
    if (!dbus_connection_read_write(bus, 0)) {
        fprintf(stderr, GALAXY_NAME ": session bus disconnected\n");
        notifications_shutdown();
        return;
    }
    DBusMessage *message;
    while ((message = dbus_connection_pop_message(bus)) != nullptr) {
        dispatch_message(message);
        dbus_message_unref(message);
    }
}

void notifications_tick(void)
{
    unsigned long now = now_ms();
    for (size_t i = 0; i < NOTIFICATION_LIMIT; i++) {
        Notification *n = &notifications[i];
        if (!n->active || n->expires_at == ULONG_MAX ||
                now < n->expires_at)
            continue;
        uint32_t id = n->id;
        n->active = false;
        osd_notification_close(id);
        notification_closed(id, 1);
    }
}

void notifications_shutdown(void)
{
    if (!bus)
        return;
    dbus_bus_release_name(bus, "org.freedesktop.Notifications", nullptr);
    dbus_connection_close(bus);
    dbus_connection_unref(bus);
    bus = nullptr;
    bus_fd = -1;
}
