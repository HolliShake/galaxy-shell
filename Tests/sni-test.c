/*
 * sni-test.c — a StatusNotifierItem client for the tray smoke test
 * (Tests/).
 *
 * Registers one tray item with the shell's StatusNotifierWatcher the
 * way modern apps do (name-based registration, org.kde.StatusNotifierItem
 * interface at /StatusNotifierItem), answers the watcher's property
 * queries with a solid green IconPixmap, and prints ACTIVATED to
 * stdout when the host invokes its Activate method — proving the
 * whole watcher + property + click pipeline works end to end.
 *
 * Exit code 0 on a clean run; the smoke test additionally scans the
 * screenshot for the green icon pixels.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/time.h>
#include <dbus/dbus.h>

#define PIXMAP_SIZE 22

/* Solid green ARGB32, big-endian on the wire. */
static unsigned char pixmap_bytes[PIXMAP_SIZE * PIXMAP_SIZE * 4];

static void append_pixmap(DBusMessageIter *iter)
{
    DBusMessageIter array, entry, bytes;
    dbus_message_iter_open_container(
        iter, DBUS_TYPE_ARRAY, "(iiay)", &array);
    dbus_message_iter_open_container(&array, DBUS_TYPE_STRUCT, nullptr, &entry);

    /* plain basic fields — no open_container (which is for containers
     * only; the width/height ints of the (iiay) struct tripped the
     * dbus_type_is_container assertion when this was first written) */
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

static void append_variant_string(DBusMessageIter *dict, const char *key,
                                  const char *value)
{
    DBusMessageIter entry, variant;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                     &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                     DBUS_TYPE_STRING_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 10;
    if (seconds < 1)
        seconds = 10;

    /* big-endian a=255, r=40, g=230, b=120 (a distinctive green) */
    for (size_t i = 0; i < sizeof pixmap_bytes; i += 4) {
        pixmap_bytes[i]     = 255;   /* alpha */
        pixmap_bytes[i + 1] = 40;    /* red   */
        pixmap_bytes[i + 2] = 230;   /* green */
        pixmap_bytes[i + 3] = 120;   /* blue  */
    }

    DBusError error;
    dbus_error_init(&error);
    DBusConnection *bus = dbus_bus_get(DBUS_BUS_SESSION, &error);
    if (!bus) {
        fprintf(stderr, "sni-test: no session bus: %s\n",
                error.message ? error.message : "?");
        dbus_error_free(&error);
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);

    /* the well-known item name apps register */
    char name[96];
    snprintf(name, sizeof name, "org.kde.StatusNotifierItem-%d-1", getpid());
    if (dbus_bus_request_name(bus, name, DBUS_NAME_FLAG_DO_NOT_QUEUE,
                              &error) != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "sni-test: could not own %s: %s\n", name,
                error.message ? error.message : "?");
        dbus_error_free(&error);
        return 1;
    }

    /* register with the watcher */
    DBusMessage *call = dbus_message_new_method_call(
        "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
        "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem");
    const char *registered_name = name;   /* append_args wants char ** */
    if (!dbus_message_append_args(call, DBUS_TYPE_STRING, &registered_name,
                                  DBUS_TYPE_INVALID)) {
        fprintf(stderr, "sni-test: could not build the register call\n");
        return 1;
    }
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(
        bus, call, 2000, &error);
    dbus_message_unref(call);
    if (!reply) {
        fprintf(stderr, "sni-test: the watcher did not answer: %s\n",
                error.message ? error.message : "?");
        dbus_error_free(&error);
        return 1;
    }
    dbus_message_unref(reply);
    printf("REGISTERED\n");
    fflush(stdout);

    /* Serve the item for <seconds>: property queries and Activate.
     * NOTE: no dbus_connection_dispatch() here — dispatch would run the
     * built-in default handler, which auto-replies UnknownMethod to any
     * method call no filter/object path claimed and CONSUME it before
     * dbus_connection_pop_message() below ever sees it (exactly the bug
     * this client shipped with: the shell's GetAll was answered with
     * "Method GetAll doesn't exist").  This connection registers no
     * filters and no object paths, so popping is safe and gets every
     * incoming message. */
    unsigned long deadline = (unsigned long)time(nullptr) + seconds;
    while (time(nullptr) < (time_t)deadline) {
        DBusMessage *message;
        while ((message = dbus_connection_pop_message(bus)) != nullptr) {
            const char *interface = dbus_message_get_interface(message);
            const char *member = dbus_message_get_member(message);
            const char *path = dbus_message_get_path(message);

            if (dbus_message_get_type(message) == DBUS_MESSAGE_TYPE_METHOD_CALL &&
                    path && strcmp(path, "/StatusNotifierItem") == 0) {
                DBusMessage *response = nullptr;
                if (interface &&
                        strcmp(interface, "org.freedesktop.DBus.Properties") == 0) {
                    if (member && strcmp(member, "GetAll") == 0) {
                        response = dbus_message_new_method_return(message);
                        DBusMessageIter iter, dict;
                        dbus_message_iter_init_append(response, &iter);
                        dbus_message_iter_open_container(
                            &iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
                        append_variant_string(&dict, "Id", "sni-test");
                        append_variant_string(&dict, "Title",
                                              "SNI Smoke Test");
                        append_variant_string(&dict, "Status", "Active");
                        DBusMessageIter entry, variant;
                        dbus_message_iter_open_container(
                            &dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
                        const char *pixkey = "IconPixmap";
                        dbus_message_iter_append_basic(&entry,
                                                       DBUS_TYPE_STRING, &pixkey);
                        dbus_message_iter_open_container(
                            &entry, DBUS_TYPE_VARIANT, "a(iiay)", &variant);
                        append_pixmap(&variant);
                        dbus_message_iter_close_container(&entry, &variant);
                        dbus_message_iter_close_container(&dict, &entry);
                        dbus_message_iter_close_container(&iter, &dict);
                        dbus_message_iter_close_container(&iter, &iter);
                    } else if (member && strcmp(member, "Get") == 0) {
                        response = dbus_message_new_error(
                            message, DBUS_ERROR_INVALID_ARGS,
                            "Use GetAll");
                    }
                } else if (interface &&
                           strcmp(interface, "org.kde.StatusNotifierItem") == 0) {
                    if (member && strcmp(member, "Activate") == 0) {
                        printf("ACTIVATED\n");
                        fflush(stdout);
                        response = dbus_message_new_method_return(message);
                    } else if (member) {
                        response = dbus_message_new_method_return(message);
                    }
                }
                if (!response)
                    response = dbus_message_new_error(
                        message, DBUS_ERROR_UNKNOWN_METHOD, "Not handled");
                if (response) {
                    dbus_connection_send(bus, response, nullptr);
                    dbus_message_unref(response);
                }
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
