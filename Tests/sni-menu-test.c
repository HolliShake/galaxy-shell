/*
 * sni-menu-test.c — a StatusNotifierItem that publishes a DBusMenu
 * (Tests/), for the tray part of the smoke test.
 *
 * This client publishes both a Menu property and optionally an Activate
 * method, like items that have a left-click action as well as a context
 * menu. It answers the DBusMenu calls a host makes (AboutToShow,
 * GetLayout, Event) and prints one line for each, so the test can tell
 * which path the shell took:
 *
 *   REGISTERED              the watcher took the registration
 *   LAYOUT                  a GetLayout was answered (the host is about
 *                           to paint the menu)
 *   ABOUT                   an AboutToShow arrived
 *   OPENED / CLOSED <id>    the host put a page on screen / took it off
 *   CLICKED <id>            the host activated a row
 *   ACTIVATED               Activate was implemented and called
 *   UNKNOWN_METHOD <member>  the item does not implement that method
 *
 * usage: sni-menu-test [seconds] [--activate]   (default 10 seconds)
 * Exit code 0 on a clean run.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/time.h>
#include <dbus/dbus.h>

#define PIXMAP_SIZE 22
#define MENU_PATH "/MenuBar"
#define MENU_INTERFACE "com.canonical.dbusmenu"

/* Solid blue ARGB32 (a=255, r=30, g=60, b=255), big-endian on the wire. */
static unsigned char pixmap_bytes[PIXMAP_SIZE * PIXMAP_SIZE * 4];

static const char *const labels[] = { "First row", "Second row", "Quit" };

/* --- message building (iterator API only) ---------------------------- */

static void append_pixmap(DBusMessageIter *iter)
{
    DBusMessageIter array, entry, bytes;
    if (!dbus_message_iter_open_container(
            iter, DBUS_TYPE_ARRAY, "(iiay)", &array))
        return;
    dbus_message_iter_open_container(&array, DBUS_TYPE_STRUCT, nullptr, &entry);
    int32_t width = PIXMAP_SIZE, height = PIXMAP_SIZE;
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_INT32, &width);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_INT32, &height);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_ARRAY,
                                     DBUS_TYPE_BYTE_AS_STRING, &bytes);
    for (size_t i = 0; i < sizeof pixmap_bytes; i++)
        dbus_message_iter_append_basic(&bytes, DBUS_TYPE_BYTE,
                                        &pixmap_bytes[i]);
    dbus_message_iter_close_container(&entry, &bytes);
    dbus_message_iter_close_container(&array, &entry);
    dbus_message_iter_close_container(iter, &array);
}

static void variant_string(DBusMessageIter *dict, const char *key,
                            const char *value)
{
    DBusMessageIter entry, variant;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry))
        return;
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                     DBUS_TYPE_STRING_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

static void variant_bool(DBusMessageIter *dict, const char *key, bool value)
{
    DBusMessageIter entry, variant;
    dbus_bool_t wire_value = value;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry))
        return;
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                     DBUS_TYPE_BOOLEAN_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &wire_value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

/* One row of the page: a variant holding (int32 id, a{sv} props, av). */
static void append_row(DBusMessageIter *children, int32_t id,
                        const char *label)
{
    DBusMessageIter node, fields, props, entry, variant, kids;
    if (!dbus_message_iter_open_container(children, DBUS_TYPE_VARIANT,
                                          "(ia{sv}av)", &node))
        return;
    /* a struct inside a variant is opened on its own: an int32 appended
     * straight into the variant aborts the connection */
    if (!dbus_message_iter_open_container(&node, DBUS_TYPE_STRUCT, nullptr,
                                          &fields))
        return;
    dbus_message_iter_append_basic(&fields, DBUS_TYPE_INT32, &id);
    dbus_message_iter_open_container(&fields, DBUS_TYPE_ARRAY, "{sv}", &props);
    if (dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry)) {
        const char *key = "label";
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_STRING_AS_STRING, &variant);
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &label);
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&props, &entry);
    }
    dbus_message_iter_close_container(&fields, &props);
    dbus_message_iter_open_container(&fields, DBUS_TYPE_ARRAY, "v", &kids);
    dbus_message_iter_close_container(&fields, &kids);
    dbus_message_iter_close_container(&node, &fields);
    dbus_message_iter_close_container(children, &node);
}

/*
 * GetLayout(parent, 1, []) → (uint32 revision, variant (ia{sv}av)): the
 * root node with the three rows as its children.
 */
static DBusMessage *layout_reply(DBusMessage *call)
{
    DBusMessage *reply = dbus_message_new_method_return(call);
    if (!reply)
        return nullptr;
    DBusMessageIter args, layout, fields, props, children;
    dbus_uint32_t revision = 1;
    dbus_int32_t root = 0;
    dbus_message_iter_init_append(reply, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &revision);
    if (!dbus_message_iter_open_container(&args, DBUS_TYPE_VARIANT,
                                          "(ia{sv}av)", &layout)) {
        dbus_message_unref(reply);
        return nullptr;
    }
    /* the struct inside the variant is opened on its own (see append_row) */
    if (!dbus_message_iter_open_container(&layout, DBUS_TYPE_STRUCT, nullptr,
                                          &fields)) {
        dbus_message_iter_close_container(&args, &layout);
        dbus_message_unref(reply);
        return nullptr;
    }
    dbus_message_iter_append_basic(&fields, DBUS_TYPE_INT32, &root);
    dbus_message_iter_open_container(&fields, DBUS_TYPE_ARRAY, "{sv}", &props);
    dbus_message_iter_close_container(&fields, &props);
    dbus_message_iter_open_container(&fields, DBUS_TYPE_ARRAY, "v", &children);
    for (size_t i = 0; i < sizeof labels / sizeof labels[0]; i++)
        append_row(&children, (int32_t)(i + 1), labels[i]);
    dbus_message_iter_close_container(&fields, &children);
    dbus_message_iter_close_container(&layout, &fields);
    dbus_message_iter_close_container(&args, &layout);
    return reply;
}

/* The item's properties, as the host reads them with GetAll. */
static DBusMessage *properties_reply(DBusMessage *call, bool item_is_menu)
{
    DBusMessage *reply = dbus_message_new_method_return(call);
    if (!reply)
        return nullptr;
    DBusMessageIter iter, dict, entry, variant;
    dbus_message_iter_init_append(reply, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
    variant_string(&dict, "Id", "sni-menu-test");
    variant_string(&dict, "Title", "SNI Menu Test");
    variant_string(&dict, "Status", "Active");
    variant_bool(&dict, "ItemIsMenu", item_is_menu);
    if (dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry)) {
        const char *pixkey = "IconPixmap";
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &pixkey);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "a(iiay)",
                                         &variant);
        append_pixmap(&variant);
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&dict, &entry);
    }
    if (dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry)) {
        const char *menukey = "Menu";
        const char *menu = MENU_PATH;
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &menukey);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_OBJECT_PATH_AS_STRING,
                                         &variant);
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_OBJECT_PATH, &menu);
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&dict, &entry);
    }
    dbus_message_iter_close_container(&iter, &dict);
    return reply;
}

int main(int argc, char **argv)
{
    int seconds = 10;
    bool activate_supported = false;
    bool item_is_menu = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--activate") == 0)
            activate_supported = true;
        else if (strcmp(argv[i], "--item-is-menu") == 0)
            item_is_menu = true;
        else
            seconds = atoi(argv[i]);
    }
    if (seconds < 1)
        seconds = 10;

    for (size_t i = 0; i < sizeof pixmap_bytes; i += 4) {
        pixmap_bytes[i]     = 255;   /* alpha */
        pixmap_bytes[i + 1] = 30;    /* red   */
        pixmap_bytes[i + 2] = 60;    /* green */
        pixmap_bytes[i + 3] = 255;   /* blue  */
    }

    DBusError error;
    dbus_error_init(&error);
    DBusConnection *bus = dbus_bus_get(DBUS_BUS_SESSION, &error);
    if (!bus) {
        fprintf(stderr, "sni-menu-test: no session bus: %s\n",
                error.message ? error.message : "?");
        dbus_error_free(&error);
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);

    char name[96];
    snprintf(name, sizeof name, "org.kde.StatusNotifierItem-%d-2", getpid());
    if (dbus_bus_request_name(bus, name, DBUS_NAME_FLAG_DO_NOT_QUEUE,
                              &error) != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "sni-menu-test: could not own %s: %s\n", name,
                error.message ? error.message : "?");
        dbus_error_free(&error);
        return 1;
    }

    DBusMessage *call = dbus_message_new_method_call(
        "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
        "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem");
    const char *registered_name = name;   /* append_args wants char ** */
    if (!call ||
            !dbus_message_append_args(call, DBUS_TYPE_STRING, &registered_name,
                                      DBUS_TYPE_INVALID)) {
        fprintf(stderr, "sni-menu-test: could not build the register call\n");
        return 1;
    }
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(
        bus, call, 2000, &error);
    dbus_message_unref(call);
    if (!reply) {
        fprintf(stderr, "sni-menu-test: the watcher did not answer: %s\n",
                error.message ? error.message : "?");
        dbus_error_free(&error);
        return 1;
    }
    dbus_message_unref(reply);
    printf("REGISTERED\n");
    fflush(stdout);

    /* Pop, never dispatch (see sni-test.c: the default handler would
     * answer calls with UnknownMethod before this loop sees them). */
    unsigned long deadline = (unsigned long)time(nullptr) + seconds;
    while (time(nullptr) < (time_t)deadline) {
        DBusMessage *message;
        while ((message = dbus_connection_pop_message(bus)) != nullptr) {
            if (dbus_message_get_type(message) == DBUS_MESSAGE_TYPE_METHOD_CALL) {
                const char *interface = dbus_message_get_interface(message);
                const char *member = dbus_message_get_member(message);
                const char *path = dbus_message_get_path(message);
                bool want_reply = !dbus_message_get_no_reply(message);
                DBusMessage *response = nullptr;

                if (path && strcmp(path, "/StatusNotifierItem") == 0) {
                    if (interface && member &&
                            strcmp(interface, "org.freedesktop.DBus.Properties") == 0 &&
                            strcmp(member, "GetAll") == 0)
                        response = properties_reply(message, item_is_menu);
                    else if (interface && member &&
                             strcmp(interface, "org.freedesktop.DBus.Properties") == 0)
                        response = dbus_message_new_error(message,
                                                          DBUS_ERROR_INVALID_ARGS,
                                                          "Use GetAll");
                    else if (interface && member &&
                             strcmp(interface, "org.kde.StatusNotifierItem") == 0) {
                        if (activate_supported &&
                                strcmp(member, "Activate") == 0) {
                            printf("ACTIVATED\n");
                            response = dbus_message_new_method_return(message);
                        } else {
                            printf("UNKNOWN_METHOD %s\n", member);
                            response = dbus_message_new_error(
                                message, DBUS_ERROR_UNKNOWN_METHOD,
                                "Method is not implemented");
                        }
                        fflush(stdout);
                    }
                } else if (path && strcmp(path, MENU_PATH) == 0 && interface &&
                           strcmp(interface, MENU_INTERFACE) == 0 && member) {
                    if (strcmp(member, "AboutToShow") == 0) {
                        printf("ABOUT\n");
                        dbus_bool_t update = FALSE;
                        response = dbus_message_new_method_return(message);
                        if (response)
                            dbus_message_append_args(response, DBUS_TYPE_BOOLEAN,
                                                     &update, DBUS_TYPE_INVALID);
                    } else if (strcmp(member, "GetLayout") == 0) {
                        response = layout_reply(message);
                    } else if (strcmp(member, "Event") == 0) {
                        dbus_int32_t id = 0;
                        const char *event = nullptr;
                        if (dbus_message_get_args(message, nullptr,
                                                  DBUS_TYPE_INT32, &id,
                                                  DBUS_TYPE_STRING, &event,
                                                  DBUS_TYPE_INVALID) && event) {
                            /* the host prints nothing; this log does */
                            printf("EVENT %s %d\n", event, id);
                        }
                    }
                    if (strcmp(member, "GetLayout") == 0 || response) {
                        if (strcmp(member, "GetLayout") == 0) {
                            printf("LAYOUT\n");
                            fflush(stdout);
                        }
                    }
                }
                if (!response && want_reply)
                    response = dbus_message_new_error(message,
                                                      DBUS_ERROR_UNKNOWN_METHOD,
                                                      "Not handled");
                if (response && want_reply) {
                    dbus_connection_send(bus, response, nullptr);
                }
                if (response)
                    dbus_message_unref(response);
                fflush(stdout);
            }
            dbus_message_unref(message);
        }

        int fd = -1;
        if (dbus_connection_get_unix_fd(bus, &fd) && fd >= 0) {
            fd_set fds;
            FD_ZERO(&fds);
            FD_SET(fd, &fds);
            struct timeval tv = { 0, 100000 };
            select(fd + 1, &fds, nullptr, nullptr, &tv);
        } else {
            struct timespec pause = { 0, 100 * 1000 * 1000 };
            nanosleep(&pause, nullptr);
        }
        dbus_connection_read_write(bus, 0);
    }

    dbus_connection_unref(bus);
    printf("DONE\n");
    return 0;
}
