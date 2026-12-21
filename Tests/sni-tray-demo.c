/*
 * sni-tray-demo.c — stand-in StatusNotifierItem tray clients for the
 * screenshot session (Tests/).
 *
 * One process registers THREE items (the way pasystray/nm-applet/
 * appindicator apps do: named registration + org.kde.StatusNotifierItem
 * at /StatusNotifierItem + a com.canonical.dbusmenu DBusMenu), each
 * with its own icon colour and a rich native-GTK menu exercised by
 * Tools/galaxy-sni-menu (labels, separators, check rows, radio groups,
 * disabled rows, icon rows, a submenu):
 *
 *   "Clipboard"  magenta  — icon rows + submenu (History/Clear), checks
 *   "Backups"    green    — radio group (Auto/Hourly/Daily) + Quit
 *   "Security"   orange   — separators, disabled row, icon rows
 *
 * Icons are solid-colour ARGB pixmaps; the three hues are chosen to be
 * distinguishable from the bar background in a pixel scan and from
 * each other.  Menu rows keep the plain-string form sni-menu-test uses
 * (the helper accepts it — bare a{sv} values arrive variant-wrapped
 * from libdbusmenu, bare from hand-rolled clients).
 *
 * Usage: sni-tray-demo [seconds]   (default 300)
 * Prints REGISTERED once all three items are taken by the watcher.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/time.h>
#include <stdbool.h>
#include <dbus/dbus.h>

#define PIXMAP_SIZE 22
#define MENU_PATH "/MenuBar"
#define MENU_INTERFACE "com.canonical.dbusmenu"

typedef struct {
    const char *title;      /* DBusMenu Title */
    const char *id;
    unsigned char rgb[3];   /* icon colour */
} DemoItem;

static const DemoItem demo_items[] = {
    { "Clipboard",  "clipboard",  { 214,  55, 235 } },   /* magenta */
    { "Backups",    "backups",    {  80, 250, 123 } },   /* green   */
    { "Security",   "security",   { 255, 139,  20 } },   /* orange  */
};
#define N_ITEMS (sizeof demo_items / sizeof demo_items[0])

static unsigned char pixmap_bytes[N_ITEMS][PIXMAP_SIZE * PIXMAP_SIZE * 4];

/* ------------------------------------------------------------------ */
/* DBusMenu wire helpers (same shape as Tests/sni-menu-test.c)         */
/* ------------------------------------------------------------------ */

static void append_pixmap(DBusMessageIter *iter, int which)
{
    DBusMessageIter array, entry, bytes;
    dbus_message_iter_open_container(
        iter, DBUS_TYPE_ARRAY, "(iiay)", &array);
    dbus_message_iter_open_container(&array, DBUS_TYPE_STRUCT, nullptr, &entry);
    int32_t width = PIXMAP_SIZE, height = PIXMAP_SIZE;
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_INT32, &width);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_INT32, &height);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_ARRAY,
                                     DBUS_TYPE_BYTE_AS_STRING, &bytes);
    for (size_t i = 0; i < sizeof pixmap_bytes[which]; i++)
        dbus_message_iter_append_basic(&bytes, DBUS_TYPE_BYTE,
                                        &pixmap_bytes[which][i]);
    dbus_message_iter_close_container(&entry, &bytes);
    dbus_message_iter_close_container(&array, &entry);
    dbus_message_iter_close_container(iter, &array);
}

/* full row with children (submenu contents or the page itself) */
static void append_row_full(DBusMessageIter *children, int32_t id,
                             const char *label, const char *type,
                             const char *toggle, dbus_int32_t toggle_state,
                             const char *icon, bool enabled,
                             const char *display,
                             void (*fill_kids)(DBusMessageIter *))
{
    DBusMessageIter variant, node, props, kids, entry, val;
    dbus_message_iter_open_container(children, DBUS_TYPE_VARIANT,
                                      "(ia{sv}av)", &variant);
    dbus_message_iter_open_container(&variant, DBUS_TYPE_STRUCT, nullptr, &node);
    dbus_message_iter_append_basic(&node, DBUS_TYPE_INT32, &id);
    dbus_message_iter_open_container(&node, DBUS_TYPE_ARRAY, "{sv}", &props);

    const char *k;
    if (label) {
        k = "label";
        dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_STRING_AS_STRING, &val);
        dbus_message_iter_append_basic(&val, DBUS_TYPE_STRING, &label);
        dbus_message_iter_close_container(&entry, &val);
        dbus_message_iter_close_container(&props, &entry);
    }
    if (type) {
        k = "type";
        dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_STRING_AS_STRING, &val);
        dbus_message_iter_append_basic(&val, DBUS_TYPE_STRING, &type);
        dbus_message_iter_close_container(&entry, &val);
        dbus_message_iter_close_container(&props, &entry);
    }
    if (toggle) {
        k = "toggle-type";
        dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_STRING_AS_STRING, &val);
        dbus_message_iter_append_basic(&val, DBUS_TYPE_STRING, &toggle);
        dbus_message_iter_close_container(&entry, &val);
        dbus_message_iter_close_container(&props, &entry);
        k = "toggle-state";
        dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_INT32_AS_STRING, &val);
        dbus_message_iter_append_basic(&val, DBUS_TYPE_INT32, &toggle_state);
        dbus_message_iter_close_container(&entry, &val);
        dbus_message_iter_close_container(&props, &entry);
    }
    if (icon) {
        k = "icon-name";
        dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_STRING_AS_STRING, &val);
        dbus_message_iter_append_basic(&val, DBUS_TYPE_STRING, &icon);
        dbus_message_iter_close_container(&entry, &val);
        dbus_message_iter_close_container(&props, &entry);
    }
    if (!enabled) {
        dbus_bool_t f = FALSE;
        k = "enabled";
        dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_BOOLEAN_AS_STRING, &val);
        dbus_message_iter_append_basic(&val, DBUS_TYPE_BOOLEAN, &f);
        dbus_message_iter_close_container(&entry, &val);
        dbus_message_iter_close_container(&props, &entry);
    }
    if (display) {
        k = "children-display";
        dbus_message_iter_open_container(&props, DBUS_TYPE_DICT_ENTRY,
                                          nullptr, &entry);
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         DBUS_TYPE_STRING_AS_STRING, &val);
        dbus_message_iter_append_basic(&val, DBUS_TYPE_STRING, &display);
        dbus_message_iter_close_container(&entry, &val);
        dbus_message_iter_close_container(&props, &entry);
    }

    dbus_message_iter_close_container(&node, &props);
    dbus_message_iter_open_container(&node, DBUS_TYPE_ARRAY, "v", &kids);
    if (fill_kids)
        fill_kids(&kids);
    dbus_message_iter_close_container(&node, &kids);
    dbus_message_iter_close_container(&variant, &node);
    dbus_message_iter_close_container(children, &variant);
}

/* submenu contents: Clipboard > History */
static void fill_clip_history(DBusMessageIter *kids)
{
    append_row_full(kids, 21, "Copy of “Q3 report.docx”", nullptr, nullptr, 0,
                    "edit-copy", true, nullptr, nullptr);
    append_row_full(kids, 22, "screenshot-2026-12-20.png", nullptr, nullptr, 0,
                    "image-x-generic", true, nullptr, nullptr);
    append_row_full(kids, 23, "https://galaxyshell.dev", nullptr, nullptr, 0,
                    "web-browser", true, nullptr, nullptr);
    append_row_full(kids, 24, nullptr, "separator", nullptr, 0, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 25, "Clear history", nullptr, nullptr, 0,
                    "edit-delete", true, nullptr, nullptr);
}

/* the Clipboard menu page */
static void page_clipboard(DBusMessageIter *kids)
{
    append_row_full(kids, 10, "Paste", nullptr, nullptr, 0, "edit-paste",
                    true, nullptr, nullptr);
    append_row_full(kids, 11, "History", nullptr, nullptr, 0, nullptr,
                    true, "submenu", fill_clip_history);
    append_row_full(kids, 12, nullptr, "separator", nullptr, 0, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 13, "Synchronise clipboard", nullptr, "check", 1,
                    nullptr, true, nullptr, nullptr);
    append_row_full(kids, 14, "Quit", nullptr, nullptr, 0,
                    "application-exit", true, nullptr, nullptr);
}

/* the Backups menu page */
static void page_backups(DBusMessageIter *kids)
{
    append_row_full(kids, 30, "Backup now", nullptr, nullptr, 0,
                    "document-save", true, nullptr, nullptr);
    append_row_full(kids, 31, nullptr, "separator", nullptr, 0, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 32, "Automatic", nullptr, "radio", 0, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 33, "Hourly", nullptr, "radio", 0, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 34, "Daily", nullptr, "radio", 1, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 35, nullptr, "separator", nullptr, 0, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 36, "Restore files…", nullptr, nullptr, 0,
                    "document-open", false, nullptr, nullptr);
}

/* the Security menu page */
static void page_security(DBusMessageIter *kids)
{
    append_row_full(kids, 40, "Scan complete — no threats", nullptr, nullptr,
                    0, "security-high", true, nullptr, nullptr);
    append_row_full(kids, 41, nullptr, "separator", nullptr, 0, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 42, "Firewall", nullptr, "check", 1, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 43, "Intrusion alerts", nullptr, "check", 0,
                    nullptr, true, nullptr, nullptr);
    append_row_full(kids, 44, nullptr, "separator", nullptr, 0, nullptr,
                    true, nullptr, nullptr);
    append_row_full(kids, 45, "Open Security Center", nullptr, nullptr, 0,
                    "preferences-system", true, nullptr, nullptr);
    append_row_full(kids, 46, "Pause protection 1 h", nullptr, nullptr, 0,
                    "media-playback-pause", false, nullptr, nullptr);
}

static void (*const pages[N_ITEMS])(DBusMessageIter *) = {
    page_clipboard, page_backups, page_security,
};

static DBusMessage *layout_reply(DBusMessage *call, int which)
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
    pages[which](&children);
    dbus_message_iter_close_container(&fields, &children);
    dbus_message_iter_close_container(&layout, &fields);
    dbus_message_iter_close_container(&args, &layout);
    return reply;
}

static void variant_string(DBusMessageIter *dict, const char *key,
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

static void variant_bool(DBusMessageIter *dict, const char *key,
                          dbus_bool_t value)
{
    DBusMessageIter entry, variant;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                      &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                      DBUS_TYPE_BOOLEAN_AS_STRING, &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

static DBusMessage *properties_reply(DBusMessage *call, int which)
{
    DBusMessage *reply = dbus_message_new_method_return(call);
    if (!reply)
        return nullptr;
    DBusMessageIter iter, dict, entry, variant;
    dbus_message_iter_init_append(reply, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
    variant_string(&dict, "Id", demo_items[which].id);
    variant_string(&dict, "Title", demo_items[which].title);
    variant_string(&dict, "Status", "Active");
    variant_bool(&dict, "ItemIsMenu", TRUE);
    if (dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry)) {
        const char *pixkey = "IconPixmap";
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &pixkey);
        dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                         "a(iiay)", &variant);
        append_pixmap(&variant, which);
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
    int seconds = 300;
    if (argc > 1)
        seconds = atoi(argv[1]);
    if (seconds < 1)
        seconds = 300;

    for (int which = 0; which < (int)N_ITEMS; which++)
        for (size_t i = 0; i < sizeof pixmap_bytes[which]; i += 4) {
            pixmap_bytes[which][i]     = 255;                    /* a */
            pixmap_bytes[which][i + 1] = demo_items[which].rgb[0]; /* r */
            pixmap_bytes[which][i + 2] = demo_items[which].rgb[1]; /* g */
            pixmap_bytes[which][i + 3] = demo_items[which].rgb[2]; /* b */
        }

    DBusError error;
    dbus_error_init(&error);
    DBusConnection *bus = dbus_bus_get(DBUS_BUS_SESSION, &error);
    if (!bus) {
        fprintf(stderr, "sni-tray-demo: no session bus: %s\n",
                error.message ? error.message : "?");
        dbus_error_free(&error);
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);

    int registered = 0;
    for (int which = 0; which < (int)N_ITEMS; which++) {
        char name[96];
        snprintf(name, sizeof name, "org.kde.StatusNotifierItem-%s-%d",
                 demo_items[which].id, getpid());
        if (dbus_bus_request_name(bus, name, DBUS_NAME_FLAG_DO_NOT_QUEUE,
                                  &error) !=
                DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
            fprintf(stderr, "sni-tray-demo: could not own %s: %s\n", name,
                    error.message ? error.message : "?");
            dbus_error_free(&error);
            continue;
        }

        DBusMessage *call = dbus_message_new_method_call(
            "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
            "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem");
        const char *registered_name = name;   /* append_args wants char ** */
        if (!call ||
                !dbus_message_append_args(call, DBUS_TYPE_STRING,
                                          &registered_name,
                                          DBUS_TYPE_INVALID)) {
            fprintf(stderr, "sni-tray-demo: could not build the register call\n");
            continue;
        }
        DBusMessage *reply = dbus_connection_send_with_reply_and_block(
            bus, call, 2000, &error);
        dbus_message_unref(call);
        if (!reply) {
            fprintf(stderr, "sni-tray-demo: the watcher did not answer "
                    "for %s: %s\n", demo_items[which].title,
                    error.message ? error.message : "?");
            dbus_error_free(&error);
            continue;
        }
        dbus_message_unref(reply);
        registered++;
    }
    printf("REGISTERED %d/%d\n", registered, (int)N_ITEMS);
    fflush(stdout);
    if (registered == 0)
        return 1;

    /* Pop, never dispatch (sni-test.c: the default handler would answer
     * calls with UnknownMethod before this loop sees them). */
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
                int which = -1;
                /* every item answers on the same /StatusNotifierItem path;
                 * they are distinguished by the DESTINATION bus name */
                const char *dest = dbus_message_get_destination(message);
                if (dest) {
                    for (int i = 0; i < (int)N_ITEMS; i++) {
                        char prefix[96];
                        snprintf(prefix, sizeof prefix,
                                 "org.kde.StatusNotifierItem-%s-",
                                 demo_items[i].id);
                        if (strncmp(dest, prefix, strlen(prefix)) == 0) {
                            which = i;
                            break;
                        }
                    }
                }
                (void)which;
                if (path && strcmp(path, "/StatusNotifierItem") == 0) {
                    if (interface && member &&
                            strcmp(interface,
                                   "org.freedesktop.DBus.Properties") == 0 &&
                            strcmp(member, "GetAll") == 0 &&
                            which >= 0)
                        response = properties_reply(message, which);
                    else if (interface && member &&
                             strcmp(interface,
                                    "org.freedesktop.DBus.Properties") == 0)
                        response = dbus_message_new_error(message,
                                                          DBUS_ERROR_INVALID_ARGS,
                                                          "Use GetAll");
                    else if (interface && member &&
                             strcmp(interface,
                                    "org.kde.StatusNotifierItem") == 0)
                        response = dbus_message_new_error(message,
                                                          DBUS_ERROR_UNKNOWN_METHOD,
                                                          "Method is not implemented");
                } else if (path && strcmp(path, MENU_PATH) == 0 &&
                           interface &&
                           strcmp(interface, MENU_INTERFACE) == 0 && member) {
                    if (strcmp(member, "AboutToShow") == 0) {
                        dbus_bool_t update = FALSE;
                        response = dbus_message_new_method_return(message);
                        if (response)
                            dbus_message_append_args(response,
                                                     DBUS_TYPE_BOOLEAN,
                                                     &update, DBUS_TYPE_INVALID);
                    } else if (strcmp(member, "GetLayout") == 0 &&
                               which >= 0) {
                        response = layout_reply(message, which);
                    }
                }
                if (!response && want_reply)
                    response = dbus_message_new_error(message,
                                                      DBUS_ERROR_UNKNOWN_METHOD,
                                                      "Not handled");
                if (response && want_reply)
                    dbus_connection_send(bus, response, nullptr);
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
