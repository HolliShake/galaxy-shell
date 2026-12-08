/*
 * sni.c — the StatusNotifierItem tray host (Applets/).
 *
 * Modern applications (Electron, Qt6, many GNOME apps) expose their
 * tray icons through the freedesktop StatusNotifierItem (SNI)
 * protocol instead of the legacy XEmbed systray, so GalaxyShell owns
 * org.kde.StatusNotifierItemWatcher on the session bus and renders
 * those icons next to the XEmbed ones in the panel tray module.
 *
 * Protocol coverage:
 *   - owns org.kde.StatusNotifierWatcher (detects an existing one and
 *     stands down — only XEmbed keeps working in that case)
 *   - registers itself as a StatusNotifierHost
 *   - RegisterStatusNotifierItem: both the name-based form
 *     ("org.kde.StatusNotifierItem-pid-1") and the path-based form
 *     (sender + "/MenuBar/…" path) register identically
 *   - reads item properties through the async org.freedesktop.DBus
 *     Properties.GetAll (never blocks the event loop): Id, Title,
 *     Status, IconName, IconPixmap, ToolTip
 *   - tracks NewIcon / NewStatus / NewTitle / NewToolTip signals and
 *     repaints, plus NameOwnerChanged for silent item removal
 *   - left click -> Activate, middle -> SecondaryActivate, right ->
 *     ContextMenu, wheel -> Scroll
 *   - icons are Cairo surfaces: the SNI IconPixmap (big-endian ARGB)
 *     is decoded into a premultiplied cairo_image_surface_t and
 *     painted through the panel canvas (gdraw_blit_surface)
 *   - hover shows the item's ToolTip in the OSD (drawn with Cairo)
 *
 * Integration with the XEmbed tray (Applets/tray.c): sni_count() /
 * sni_paint() extend the same host window with extra slots after the
 * XEmbed icons — one layout, one overflow rule.  Layout changes go
 * through tray_notify_layout(), the same path a docking XEmbed icon
 * takes.
 */
#include "applets.h"
#include "galaxy/cairo_draw.h"
#include <dbus/dbus.h>

#define SNI_MAX_ITEMS       16
#define SNI_ICON_SIZE        22      /* matches TRAY_ICON_SIZE */
#define SNI_PIXMAP_MAX     (64 * 64 * 4 + 16)
#define SNI_PROPERTY_TIMEOUT 250     /* ms — a stuck item never freezes us */

/* One registered item.  <gen> invalidates in-flight property replies
 * whose item has been replaced or removed in the meantime. */
typedef struct {
    bool alive;
    char service[128];               /* bus name of the item           */
    char path[192];                  /* its object path                 */
    char id[128];                    /* Id property                     */
    char title[128];                 /* Title / tooltip title           */
    char tooltip[160];               /* tooltip description             */
    char status[24];                 /* Active / Passive / NeedsAttention */
    cairo_surface_t *pixmap;         /* decoded IconPixmap (owned)      */
    unsigned long hover_since;       /* 0 = not hovered                 */
    unsigned gen;
} SniItem;

/* An in-flight property request's slot ticket. */
typedef struct {
    int slot;
    unsigned gen;
} SniTicket;

static DBusConnection *bus;
static int bus_fd = -1;
static SniItem items[SNI_MAX_ITEMS];
static bool s_watcher_owned;
static char s_host_name[128];

/* ------------------------------------------------------------------ */
/* Small D-Bus helpers                                                 */
/* ------------------------------------------------------------------ */

static SniItem *sni_find(const char *service)
{
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        if (items[i].alive && strcmp(items[i].service, service) == 0)
            return &items[i];
    return nullptr;
}

static void sni_send(DBusMessage *message)
{
    if (bus && message) {
        if (!dbus_connection_send(bus, message, nullptr))
            fprintf(stderr, GALAXY_NAME ": could not queue an SNI message\n");
        dbus_message_unref(message);
    }
}

static DBusMessage *sni_call(DBusMessage *message)
{
    if (!bus || !message)
        return nullptr;
    DBusError error;
    dbus_error_init(&error);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(
        bus, message, SNI_PROPERTY_TIMEOUT, &error);
    dbus_message_unref(message);
    if (dbus_error_is_set(&error)) {
        /* items vanishing mid-call are routine, not worth a warning */
        dbus_error_free(&error);
        return nullptr;
    }
    return reply;
}

/*
 * sni_emit() — one of the watcher's three signals.
 */
static void sni_emit(const char *member, const char *service)
{
    DBusMessage *signal = dbus_message_new_signal(
        "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher", member);
    if (!signal)
        return;
    if (service) {
        const char *arg = service;
        dbus_message_append_args(signal, DBUS_TYPE_STRING, &arg,
                                  DBUS_TYPE_INVALID);
    }
    sni_send(signal);
}

/* ------------------------------------------------------------------ */
/* Pixmap decoding                                                     */
/* ------------------------------------------------------------------ */

/*
 * sni_decode_pixmap() — turn an SNI IconPixmap struct (a(iiay):
 * width, height and big-endian ARGB32 data) into a Cairo image
 * surface.  Cairo wants native-endian, PREMULTIPLIED ARGB32, so every
 * pixel is byte-swapped (the wire format is big-endian) and the color
 * channels are scaled by the alpha before it is stored.
 */
static cairo_surface_t *sni_decode_pixmap(DBusMessageIter *outer)
{
    if (dbus_message_iter_get_arg_type(outer) != DBUS_TYPE_ARRAY)
        return nullptr;
    DBusMessageIter array;
    dbus_message_iter_recurse(outer, &array);
    if (dbus_message_iter_get_arg_type(&array) != DBUS_TYPE_STRUCT)
        return nullptr;

    DBusMessageIter fields;
    dbus_message_iter_recurse(&array, &fields);
    int width = 0, height = 0;
    if (dbus_message_iter_get_arg_type(&fields) == DBUS_TYPE_INT32)
        dbus_message_iter_get_basic(&fields, &width);
    if (!dbus_message_iter_next(&fields) ||
            dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_INT32)
        return nullptr;
    dbus_message_iter_get_basic(&fields, &height);
    if (!dbus_message_iter_next(&fields) ||
            dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_ARRAY)
        return nullptr;

    if (width <= 0 || height <= 0 ||
            (long)width * height > SNI_PIXMAP_MAX)
        return nullptr;
    DBusMessageIter bytes;
    dbus_message_iter_recurse(&fields, &bytes);
    if (dbus_message_iter_get_arg_type(&bytes) != DBUS_TYPE_BYTE)
        return nullptr;

    size_t stride = (size_t)width * 4;
    unsigned char *data = xmalloc(stride * (size_t)height);
    size_t got = 0;
    while (dbus_message_iter_get_arg_type(&bytes) == DBUS_TYPE_BYTE &&
           got < stride * (size_t)height) {
        unsigned char b;
        dbus_message_iter_get_basic(&bytes, &b);
        data[got++] = b;
        dbus_message_iter_next(&bytes);
    }
    if (got < stride * (size_t)height) {      /* truncated pixmap */
        free(data);
        return nullptr;
    }

    /* big-endian a,r,g,b -> premultiplied little-endian ARGB32 */
    for (size_t p = 0; p < (size_t)width * height; p++) {
        unsigned char a = data[p * 4], r = data[p * 4 + 1],
                      g = data[p * 4 + 2], b = data[p * 4 + 3];
        data[p * 4]     = (unsigned char)((unsigned)b * a / 255);
        data[p * 4 + 1] = (unsigned char)((unsigned)g * a / 255);
        data[p * 4 + 2] = (unsigned char)((unsigned)r * a / 255);
        data[p * 4 + 3] = a;
    }

    cairo_surface_t *surface = cairo_image_surface_create_for_data(
        data, CAIRO_FORMAT_ARGB32, width, height, (int)stride);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        free(data);
        return nullptr;
    }
    cairo_surface_set_user_data(surface, nullptr, data, free);
    return surface;
}

/* ------------------------------------------------------------------ */
/* Property reads (async, never block the loop)                        */
/* ------------------------------------------------------------------ */

static void sni_read_properties(SniItem *item);

static void sni_item_changed(SniItem *item, bool relayout)
{
    if (relayout)
        tray_notify_layout();          /* same path an XEmbed dock takes */
    else
        panel_update();                /* just repaint the icons         */
}

/*
 * properties_reply() — a pending GetAll answered: merge the dict into
 * the item's snapshot.  The ticket's generation guards against the
 * slot having been recycled while the reply was in flight.
 */
static void properties_reply(DBusPendingCall *pending, void *user)
{
    SniTicket *ticket = user;
    SniItem *item = ticket->slot >= 0 && ticket->slot < SNI_MAX_ITEMS
        ? &items[ticket->slot] : nullptr;
    if (!item || !item->alive || item->gen != ticket->gen) {
        free(ticket);
        return;
    }

    DBusMessage *reply = dbus_pending_call_steal_reply(pending);
    if (reply && dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
        DBusMessageIter iter;
        if (dbus_message_iter_init(reply, &iter) &&
                dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_ARRAY) {
            DBusMessageIter dict;
            dbus_message_iter_recurse(&iter, &dict);
            for (; dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY;
                    dbus_message_iter_next(&dict)) {
                DBusMessageIter entry, value;
                const char *key = nullptr;
                dbus_message_iter_recurse(&dict, &entry);
                if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING)
                    continue;
                dbus_message_iter_get_basic(&entry, &key);
                if (!dbus_message_iter_next(&entry))
                    continue;
                if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT)
                    continue;
                dbus_message_iter_recurse(&entry, &value);

                if (!key)
                    continue;
                if (strcmp(key, "Id") == 0 &&
                        dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING) {
                    const char *s = nullptr;
                    dbus_message_iter_get_basic(&value, &s);
                    snprintf(item->id, sizeof item->id, "%s", s ? s : "");
                } else if (strcmp(key, "Title") == 0 &&
                        dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING) {
                    const char *s = nullptr;
                    dbus_message_iter_get_basic(&value, &s);
                    snprintf(item->title, sizeof item->title, "%s", s ? s : "");
                } else if (strcmp(key, "Status") == 0 &&
                        dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING) {
                    const char *s = nullptr;
                    dbus_message_iter_get_basic(&value, &s);
                    snprintf(item->status, sizeof item->status, "%s",
                             s ? s : "Active");
                } else if (strcmp(key, "IconPixmap") == 0) {
                    cairo_surface_t *pixmap = sni_decode_pixmap(&value);
                    if (pixmap) {
                        if (item->pixmap)
                            cairo_surface_destroy(item->pixmap);
                        item->pixmap = pixmap;
                    }
                } else if (strcmp(key, "ToolTip") == 0) {
                    /* (s(iiay)ss): icon, pixmap, title, description */
                    DBusMessageIter tip;
                    dbus_message_iter_recurse(&value, &tip);
                    if (dbus_message_iter_get_arg_type(&tip) == DBUS_TYPE_STRING)
                        dbus_message_iter_next(&tip);          /* icon name */
                    if (dbus_message_iter_get_arg_type(&tip) == DBUS_TYPE_STRUCT)
                        dbus_message_iter_next(&tip);          /* pixmap   */
                    if (dbus_message_iter_get_arg_type(&tip) == DBUS_TYPE_STRING) {
                        const char *s = nullptr;
                        dbus_message_iter_get_basic(&tip, &s);
                        snprintf(item->title, sizeof item->title, "%s", s ? s : "");
                    }
                    if (dbus_message_iter_next(&tip) &&
                            dbus_message_iter_get_arg_type(&tip) == DBUS_TYPE_STRING) {
                        const char *s = nullptr;
                        dbus_message_iter_get_basic(&tip, &s);
                        snprintf(item->tooltip, sizeof item->tooltip, "%s", s ? s : "");
                    }
                }
            }
        }
    }
    if (reply)
        dbus_message_unref(reply);
    free(ticket);
    sni_item_changed(item, false);
}

/*
 * sni_read_properties() — issue the async GetAll for one item.
 */
static void sni_read_properties(SniItem *item)
{
    if (!bus)
        return;
    int slot = (int)(item - items);
    item->gen++;

    DBusMessage *call = dbus_message_new_method_call(
        item->service, item->path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!call)
        return;
    const char *iface = "org.kde.StatusNotifierItem";
    if (!dbus_message_append_args(call, DBUS_TYPE_STRING, &iface,
                                  DBUS_TYPE_INVALID)) {
        dbus_message_unref(call);
        return;
    }

    SniTicket *ticket = xmalloc(sizeof *ticket);
    *ticket = (SniTicket){ slot, item->gen };
    DBusPendingCall *pending = nullptr;
    if (dbus_connection_send_with_reply(bus, call, &pending,
                                        SNI_PROPERTY_TIMEOUT) && pending) {
        dbus_pending_call_set_notify(pending, properties_reply, ticket, nullptr);
        dbus_pending_call_unref(pending);
    } else {
        free(ticket);
    }
    dbus_message_unref(call);
}

/* ------------------------------------------------------------------ */
/* Item lifecycle                                                      */
/* ------------------------------------------------------------------ */

static void sni_remove(int slot)
{
    SniItem *item = &items[slot];
    if (!item->alive)
        return;
    item->alive = false;
    if (item->pixmap)
        cairo_surface_destroy(item->pixmap);
    item->pixmap = nullptr;
    sni_emit("StatusNotifierItemUnregistered", item->service);
    sni_item_changed(item, true);
}

static void sni_add(const char *service, const char *path)
{
    if (sni_find(service))                    /* already registered */
        return;
    int slot = -1;
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        if (!items[i].alive) {
            slot = i;
            break;
        }
    if (slot < 0) {
        fprintf(stderr, GALAXY_NAME ": SNI tray is full; ignoring %s\n", service);
        return;
    }

    SniItem *item = &items[slot];
    *item = (SniItem){ .alive = true, .gen = 0 };
    snprintf(item->service, sizeof item->service, "%s", service);
    snprintf(item->path, sizeof item->path, "%s", path);
    snprintf(item->status, sizeof item->status, "Active");

    sni_emit("StatusNotifierItemRegistered", item->service);
    sni_read_properties(item);
    sni_item_changed(item, true);
}

/* ------------------------------------------------------------------ */
/* Watcher interface                                                   */
/* ------------------------------------------------------------------ */

static DBusMessage *watcher_return(DBusMessage *message)
{
    return dbus_message_new_method_return(message);
}

static void watcher_reply(DBusMessage *message, DBusMessage *response)
{
    if (response && bus) {
        if (!dbus_connection_send(bus, response, nullptr))
            fprintf(stderr, GALAXY_NAME ": could not queue watcher reply\n");
        dbus_message_unref(response);
    }
}

static void handle_register_item(DBusMessage *message)
{
    DBusMessageIter iter;
    const char *arg = nullptr;
    if (!dbus_message_iter_init(message, &iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING)
        return;
    dbus_message_iter_get_basic(&iter, &arg);
    if (!arg || !*arg)
        return;

    const char *sender = dbus_message_get_sender(message);
    if (!sender)
        return;
    if (arg[0] == '/')
        sni_add(sender, arg);              /* path-based registration */
    else
        sni_add(arg, "/StatusNotifierItem"); /* name-based registration */
}

static void handle_register_host(DBusMessage *message)
{
    /* We are the (only) host that matters; other hosts registering is
     * acknowledged by replying, and we announce ours once at startup. */
    (void)message;
}

/*
 * watcher_get_property() — one of the three watcher properties:
 * IsStatusNotifierHostRegistered (b), ProtocolVersion (i),
 * RegisteredStatusNotifierItems (as).
 */
static DBusMessage *watcher_get_property(DBusMessage *message,
                                         const char *property)
{
    DBusMessage *response = watcher_return(message);
    if (!response)
        return nullptr;
    DBusMessageIter iter, variant;
    dbus_message_iter_init_append(response, &iter);

    if (strcmp(property, "IsStatusNotifierHostRegistered") == 0) {
        dbus_bool_t yes = s_watcher_owned;
        if (!dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT,
                                               DBUS_TYPE_BOOLEAN_AS_STRING,
                                               &variant) ||
                !dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN,
                                                &yes) ||
                !dbus_message_iter_close_container(&iter, &variant))
            goto fail;
    } else if (strcmp(property, "ProtocolVersion") == 0) {
        int32_t version = 0;
        if (!dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT,
                                               DBUS_TYPE_INT32_AS_STRING,
                                               &variant) ||
                !dbus_message_iter_append_basic(&variant, DBUS_TYPE_INT32,
                                                &version) ||
                !dbus_message_iter_close_container(&iter, &variant))
            goto fail;
    } else if (strcmp(property, "RegisteredStatusNotifierItems") == 0) {
        DBusMessageIter array;
        if (!dbus_message_iter_open_container(
                    &iter, DBUS_TYPE_VARIANT, DBUS_TYPE_ARRAY_AS_STRING
                    DBUS_TYPE_STRING_AS_STRING, &variant) ||
                !dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY,
                                                  DBUS_TYPE_STRING_AS_STRING,
                                                  &array))
            goto fail;
        for (int i = 0; i < SNI_MAX_ITEMS; i++)
            if (items[i].alive) {
                const char *name = items[i].service;
                if (!dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING,
                                                    &name))
                    goto fail;
            }
        if (!dbus_message_iter_close_container(&variant, &array) ||
                !dbus_message_iter_close_container(&iter, &variant))
            goto fail;
    } else {
        dbus_message_unref(response);
        return dbus_message_new_error(message, DBUS_ERROR_INVALID_ARGS,
                                     "Unknown watcher property");
    }
    return response;

fail:
    dbus_message_unref(response);
    return dbus_message_new_error(message, DBUS_ERROR_NO_MEMORY,
                                  "Could not build watcher property");
}

/*
 * watcher_properties() — Get/GetAll on the watcher object.
 */
static DBusMessage *watcher_properties(DBusMessage *message)
{
    const char *interface = nullptr, *property = nullptr;
    DBusMessageIter iter;
    if (!dbus_message_iter_init(message, &iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING)
        return dbus_message_new_error(message, DBUS_ERROR_INVALID_ARGS,
                                      "Get requires an interface");
    dbus_message_iter_get_basic(&iter, &interface);
    if (!dbus_message_iter_next(&iter))
        return dbus_message_new_error(message, DBUS_ERROR_INVALID_ARGS,
                                      "Get requires a property");
    dbus_message_iter_get_basic(&iter, &property);
    if (property && *property)
        return watcher_get_property(message, property);
    return dbus_message_new_error(message, DBUS_ERROR_INVALID_ARGS,
                                  "Get requires a property");
}

static void watcher_get_all(DBusMessage *message)
{
    /* GetAll: the three properties concatenated, one variant each */
    const char *names[] = {
        "IsStatusNotifierHostRegistered", "ProtocolVersion",
        "RegisteredStatusNotifierItems",
    };
    DBusMessage *response = watcher_return(message);
    if (!response)
        return;
    DBusMessageIter iter, dict, entry, variant;
    dbus_message_iter_init_append(response, &iter);
    if (!dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY,
                                           DBUS_DICT_ENTRY_BEGIN_CHAR_AS_STRING
                                           DBUS_TYPE_STRING_AS_STRING
                                           DBUS_TYPE_VARIANT_AS_STRING
                                           DBUS_DICT_ENTRY_END_CHAR_AS_STRING,
                                           &dict)) {
        dbus_message_unref(response);
        return;
    }
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) {
        const char *key = names[k];
        if (!dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY,
                                               nullptr, &entry))
            break;
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        if (strcmp(key, "IsStatusNotifierHostRegistered") == 0) {
            dbus_bool_t yes = s_watcher_owned;
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                             DBUS_TYPE_BOOLEAN_AS_STRING,
                                             &variant);
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &yes);
        } else if (strcmp(key, "ProtocolVersion") == 0) {
            int32_t version = 0;
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                             DBUS_TYPE_INT32_AS_STRING,
                                             &variant);
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_INT32, &version);
        } else {
            DBusMessageIter array;
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                             DBUS_TYPE_ARRAY_AS_STRING
                                             DBUS_TYPE_STRING_AS_STRING,
                                             &variant);
            dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY,
                                             DBUS_TYPE_STRING_AS_STRING,
                                             &array);
            for (int i = 0; i < SNI_MAX_ITEMS; i++)
                if (items[i].alive) {
                    const char *name = items[i].service;
                    dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING,
                                                   &name);
                }
            dbus_message_iter_close_container(&variant, &array);
        }
        dbus_message_iter_close_container(&entry, &variant);
        dbus_message_iter_close_container(&dict, &entry);
    }
    dbus_message_iter_close_container(&iter, &dict);
    watcher_reply(message, response);
}

static DBusMessage *watcher_introspect(DBusMessage *message)
{
    static const char xml[] =
        "<node>"
        "<interface name='org.kde.StatusNotifierWatcher'>"
        "<method name='RegisterStatusNotifierItem'>"
        "<arg type='s' direction='in'/></method>"
        "<method name='RegisterStatusNotifierHost'>"
        "<arg type='s' direction='in'/></method>"
        "<property name='IsStatusNotifierHostRegistered' type='b' access='read'/>"
        "<property name='ProtocolVersion' type='i' access='read'/>"
        "<property name='RegisteredStatusNotifierItems' type='as' access='read'/>"
        "<signal name='StatusNotifierItemRegistered'><arg type='s'/></signal>"
        "<signal name='StatusNotifierItemUnregistered'><arg type='s'/></signal>"
        "<signal name='StatusNotifierHostRegistered'/>"
        "</interface></node>";
    DBusMessage *response = watcher_return(message);
    if (!response)
        return nullptr;
    const char *value = xml;
    if (!dbus_message_append_args(response, DBUS_TYPE_STRING, &value,
                                  DBUS_TYPE_INVALID)) {
        dbus_message_unref(response);
        return nullptr;
    }
    return response;
}

/*
 * watcher_message() — one method call aimed at the watcher object.
 */
static void watcher_message(DBusMessage *message)
{
    const char *interface = dbus_message_get_interface(message);
    const char *member = dbus_message_get_member(message);
    if (!member)
        return;

    if (interface && strcmp(interface, "org.freedesktop.DBus.Properties") == 0) {
        if (strcmp(member, "Get") == 0) {
            watcher_reply(message, watcher_properties(message));
            return;
        }
        if (strcmp(member, "GetAll") == 0) {
            watcher_get_all(message);
            return;
        }
    } else if (interface && strcmp(interface, "org.freedesktop.DBus.Introspectable") == 0) {
        if (strcmp(member, "Introspect") == 0) {
            watcher_reply(message, watcher_introspect(message));
            return;
        }
    } else if (!interface ||
               strcmp(interface, "org.kde.StatusNotifierWatcher") == 0) {
        if (strcmp(member, "RegisterStatusNotifierItem") == 0) {
            handle_register_item(message);
            watcher_reply(message, watcher_return(message));
            return;
        }
        if (strcmp(member, "RegisterStatusNotifierHost") == 0) {
            handle_register_host(message);
            watcher_reply(message, watcher_return(message));
            return;
        }
    }
    watcher_reply(message, dbus_message_new_error(
                      message, DBUS_ERROR_UNKNOWN_METHOD,
                      "Unknown StatusNotifierWatcher method"));
}

/* ------------------------------------------------------------------ */
/* Item signals                                                        */
/* ------------------------------------------------------------------ */

static void item_signal(DBusMessage *message)
{
    const char *sender = dbus_message_get_sender(message);
    const char *member = dbus_message_get_member(message);
    if (!sender || !member)
        return;
    SniItem *item = sni_find(sender);
    if (!item)
        return;                       /* not one of ours (yet)          */

    if (strcmp(member, "NewIcon") == 0 ||
            strcmp(member, "NewOverlayIcon") == 0 ||
            strcmp(member, "NewAttentionIcon") == 0 ||
            strcmp(member, "NewToolTip") == 0 ||
            strcmp(member, "NewTitle") == 0)
        sni_read_properties(item);    /* re-read and repaint            */
    else if (strcmp(member, "NewStatus") == 0) {
        DBusMessageIter iter;
        const char *status = nullptr;
        if (dbus_message_iter_init(message, &iter) &&
                dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&iter, &status);
            snprintf(item->status, sizeof item->status, "%s",
                     status ? status : "Active");
            sni_item_changed(item, true);   /* Passive items hide        */
        }
    }
}

static void name_owner_changed(DBusMessage *message)
{
    DBusMessageIter iter;
    const char *name = nullptr, *old_owner = nullptr, *new_owner = nullptr;
    if (!dbus_message_iter_init(message, &iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING)
        return;
    dbus_message_iter_get_basic(&iter, &name);
    if (!dbus_message_iter_next(&iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING)
        return;
    dbus_message_iter_get_basic(&iter, &old_owner);
    if (!dbus_message_iter_next(&iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING)
        return;
    dbus_message_iter_get_basic(&iter, &new_owner);

    if (name && (!new_owner || !*new_owner)) {
        /* the name is gone: drop items registered under it.  Items
         * registered by unique sender name carry that name directly. */
        for (int i = 0; i < SNI_MAX_ITEMS; i++)
            if (items[i].alive && strcmp(items[i].service, name) == 0)
                sni_remove(i);
        if (bus)
            dbus_connection_flush(bus);
    }
}

static void dispatch_message(DBusMessage *message)
{
    const char *interface = dbus_message_get_interface(message);
    const char *path = dbus_message_get_path(message);

    switch (dbus_message_get_type(message)) {
    case DBUS_MESSAGE_TYPE_METHOD_CALL:
        if (path && strcmp(path, "/StatusNotifierWatcher") == 0)
            watcher_message(message);
        break;
    case DBUS_MESSAGE_TYPE_SIGNAL:
        if (!interface)
            break;
        if (strcmp(interface, "org.kde.StatusNotifierItem") == 0)
            item_signal(message);
        else if (strcmp(interface, "org.freedesktop.DBus") == 0 &&
                 strcmp(dbus_message_get_member(message),
                        "NameOwnerChanged") == 0)
            name_owner_changed(message);
        break;
    default:
        break;
    }
}

/*
 * watcher_vtable() — the object-path handler for /StatusNotifierWatcher.
 * dbus_connection_dispatch() routes method calls aimed at the watcher
 * here (and would auto-reject them otherwise, before the pop loop
 * below ever saw them).
 */
static DBusHandlerResult watcher_vtable(DBusConnection *connection,
                                        DBusMessage *message, void *user)
{
    (void)connection;
    (void)user;
    if (dbus_message_get_type(message) == DBUS_MESSAGE_TYPE_METHOD_CALL)
        watcher_message(message);
    return DBUS_HANDLER_RESULT_HANDLED;
}

/*
 * sni_filter() — the message filter every broadcast passes through:
 * item signals (NewIcon / NewStatus / …) and NameOwnerChanged.
 */
static DBusHandlerResult sni_filter(DBusConnection *connection,
                                    DBusMessage *message, void *user)
{
    (void)connection;
    (void)user;
    if (dbus_message_get_type(message) == DBUS_MESSAGE_TYPE_SIGNAL)
        dispatch_message(message);
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

/* ------------------------------------------------------------------ */
/* Public API: lifecycle + I/O                                          */
/* ------------------------------------------------------------------ */

void sni_init(void)
{
    if (!getenv("DBUS_SESSION_BUS_ADDRESS") ||
            !*getenv("DBUS_SESSION_BUS_ADDRESS"))
        return;                            /* no session bus, no SNI   */

    DBusError error;
    dbus_error_init(&error);
    bus = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!bus) {
        fprintf(stderr, GALAXY_NAME ": SNI tray cannot reach the session bus\n");
        dbus_error_free(&error);
        return;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);

    int result = dbus_bus_request_name(bus, "org.kde.StatusNotifierWatcher",
                                       DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
    if (dbus_error_is_set(&error) ||
            result != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, GALAXY_NAME
                ": another StatusNotifierWatcher owns the tray; "
                "SNI icons are disabled (XEmbed tray still works)\n");
        dbus_error_free(&error);
        dbus_connection_close(bus);
        dbus_connection_unref(bus);
        bus = nullptr;
        return;
    }
    s_watcher_owned = true;

    /* Register ourselves as the host, as the protocol asks. */
    snprintf(s_host_name, sizeof s_host_name,
             "org.kde.StatusNotifierHost_%d_%d", getpid(), 1);
    dbus_bus_request_name(bus, s_host_name, DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
    if (dbus_error_is_set(&error))
        dbus_error_free(&error);
    DBusMessage *call = dbus_message_new_method_call(
        "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
        "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierHost");
    if (call) {
        const char *arg = s_host_name;
        dbus_message_append_args(call, DBUS_TYPE_STRING, &arg,
                                 DBUS_TYPE_INVALID);
        DBusMessage *reply = sni_call(call);
        if (reply)
            dbus_message_unref(reply);
    }
    sni_emit("StatusNotifierHostRegistered", nullptr);

    /* Watch item signals and name losses. */
    dbus_bus_add_match(bus, "type='signal',interface='org.kde.StatusNotifierItem'",
                       &error);
    if (dbus_error_is_set(&error))
        dbus_error_free(&error);
    dbus_bus_add_match(bus, "type='signal',sender='org.freedesktop.DBus',"
                      "interface='org.freedesktop.DBus',member='NameOwnerChanged'",
                       &error);
    if (dbus_error_is_set(&error))
        dbus_error_free(&error);

    /* Route the watcher's method calls and the item broadcasts: dispatch
     * needs an object path handler for the former and a filter for the
     * latter, or it rejects / drops them before we ever see them. */
    static const DBusObjectPathVTable vtable = {
        .message_function = watcher_vtable,
    };
    dbus_connection_register_object_path(bus, "/StatusNotifierWatcher",
                                         &vtable, nullptr);
    dbus_connection_add_filter(bus, sni_filter, nullptr, nullptr);

    if (!dbus_connection_get_unix_fd(bus, &bus_fd) || bus_fd < 0) {
        fprintf(stderr, GALAXY_NAME ": SNI tray has no usable bus fd\n");
        sni_shutdown();
        return;
    }
    fprintf(stderr, GALAXY_NAME ": StatusNotifierItem tray enabled\n");
}

int sni_fill_fds(fd_set *set)
{
    if (!bus || bus_fd < 0)
        return -1;
    FD_SET(bus_fd, set);
    return bus_fd;
}

void sni_dispatch(fd_set *readable)
{
    if (!bus)
        return;
    if (readable && bus_fd >= 0 && !FD_ISSET(bus_fd, readable))
        return;
    if (!dbus_connection_read_write(bus, 0)) {
        sni_shutdown();
        return;
    }
    /* pending calls (the async property reads) complete inside
     * dispatch(); whatever they do not consume (method calls aimed at
     * the watcher, item signals) is popped and handled here */
    while (dbus_connection_dispatch(bus) == DBUS_DISPATCH_DATA_REMAINS) {}
    DBusMessage *message;
    while ((message = dbus_connection_pop_message(bus)) != nullptr) {
        dispatch_message(message);
        dbus_message_unref(message);
    }
}

void sni_shutdown(void)
{
    if (!bus)
        return;
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        if (items[i].alive) {
            items[i].alive = false;
            if (items[i].pixmap)
                cairo_surface_destroy(items[i].pixmap);
            items[i].pixmap = nullptr;
        }
    if (s_watcher_owned) {
        dbus_bus_release_name(bus, "org.kde.StatusNotifierWatcher", nullptr);
        dbus_bus_release_name(bus, s_host_name, nullptr);
        s_watcher_owned = false;
    }
    dbus_connection_close(bus);
    dbus_connection_unref(bus);
    bus = nullptr;
    bus_fd = -1;
}

/* ------------------------------------------------------------------ */
/* Public API: tray integration (called by Applets/tray.c)            */
/* ------------------------------------------------------------------ */

/*
 * sni_count() — how many SNI icons are currently visible.  Passive
 * items stay hidden, like a real tray's collapsed icons.
 */
int sni_count(void)
{
    int n = 0;
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        if (items[i].alive && strcmp(items[i].status, "Passive") != 0)
            n++;
    return n;
}

/*
 * sni_paint() — paint every visible SNI icon from <x> rightward on
 * the tray host window through the Cairo canvas; returns the end x.
 */
int sni_paint(Window w, int x, int y)
{
    GalaxyCairo canvas;
    bool drawing = galaxy_cairo_begin(&canvas, w);
    for (int i = 0; i < SNI_MAX_ITEMS; i++) {
        SniItem *item = &items[i];
        if (!item->alive || strcmp(item->status, "Passive") == 0)
            continue;
        if (drawing && item->pixmap) {
            int iw = cairo_image_surface_get_width(item->pixmap);
            int ih = cairo_image_surface_get_height(item->pixmap);
            if (iw > 0 && ih > 0) {
                double fit = (double)SNI_ICON_SIZE / (iw > ih ? iw : ih);
                cairo_save(canvas.context);
                cairo_set_operator(canvas.context, CAIRO_OPERATOR_OVER);
                cairo_translate(canvas.context,
                                 x + (SNI_ICON_SIZE - iw * fit) / 2,
                                 y + (SNI_ICON_SIZE - ih * fit) / 2);
                cairo_scale(canvas.context, fit, fit);
                cairo_set_source_surface(canvas.context, item->pixmap, 0, 0);
                cairo_paint(canvas.context);
                cairo_restore(canvas.context);
            }
        } else if (drawing) {
            /* no pixmap (yet): a quiet placeholder dot keeps the slot */
            double cx = x + SNI_ICON_SIZE / 2.0;
            double cy = y + SNI_ICON_SIZE / 2.0;
            cairo_save(canvas.context);
            cairo_move_to(canvas.context, cx, cy - 3);
            cairo_line_to(canvas.context, cx + 3, cy);
            cairo_line_to(canvas.context, cx, cy + 3);
            cairo_line_to(canvas.context, cx - 3, cy);
            cairo_close_path(canvas.context);
            galaxy_cairo_source(canvas.context, pal(PAL_TEXT_DIM));
            cairo_fill(canvas.context);
            cairo_restore(canvas.context);
        }
        x += SNI_ICON_SIZE;
    }
    if (drawing)
        galaxy_cairo_end(&canvas);
    return x;
}

static SniItem *sni_at_tray_x(int px, int xembed_end)
{
    int x = xembed_end;
    for (int i = 0; i < SNI_MAX_ITEMS; i++) {
        SniItem *item = &items[i];
        if (!item->alive || strcmp(item->status, "Passive") == 0)
            continue;
        if (px >= x && px < x + SNI_ICON_SIZE)
            return item;
        x += SNI_ICON_SIZE;
    }
    return nullptr;
}

/*
 * sni_button() — a press on the tray host window landed in the SNI
 * zone (px >= xembed_end): route it as the SNI protocol defines.
 */
void sni_button(int px, int xembed_end, unsigned button)
{
    SniItem *item = sni_at_tray_x(px, xembed_end);
    if (!item || !bus)
        return;
    const char *member =
        button == Button1 ? "Activate" :
        button == Button2 ? "SecondaryActivate" :
        button == Button3 ? "ContextMenu" : nullptr;
    if (button == Button4 || button == Button5) {
        DBusMessage *call = dbus_message_new_method_call(
            item->service, item->path, "org.kde.StatusNotifierItem", "Scroll");
        if (call) {
            int32_t delta = button == Button4 ? 1 : -1;
            const char *orientation = "vertical";
            dbus_message_append_args(call, DBUS_TYPE_INT32, &delta,
                                     DBUS_TYPE_STRING, &orientation,
                                     DBUS_TYPE_INVALID);
            sni_send(call);
        }
        return;
    }
    if (!member)
        return;
    DBusMessage *call = dbus_message_new_method_call(
        item->service, item->path, "org.kde.StatusNotifierItem", member);
    if (call) {
        int32_t zero = 0;
        if (strcmp(member, "Activate") == 0)
            dbus_message_append_args(call, DBUS_TYPE_INT32, &zero,
                                     DBUS_TYPE_INT32, &zero,
                                     DBUS_TYPE_INVALID);
        dbus_message_unref(sni_call(call));
    }
}

/*
 * sni_motion() — pointer moved over the tray host: start the tooltip
 * dwell timer on the icon under the pointer, if any.
 */
void sni_motion(int px, int xembed_end)
{
    SniItem *item = sni_at_tray_x(px, xembed_end);
    unsigned long now = now_ms();
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        if (items[i].hover_since && &items[i] != item)
            items[i].hover_since = 0;
    if (item) {
        if (!item->hover_since)
            item->hover_since = now;
        else if (now - item->hover_since >= 600 &&
                 now - item->hover_since < 700) {
            /* show the tooltip once per dwell, not every frame */
            if (item->title[0] || item->tooltip[0])
                osd_message(item->title[0] ? item->title : "Tray",
                           item->tooltip[0] ? item->tooltip : item->id);
            item->hover_since = now - 700;
        }
    }
}

void sni_leave(void)
{
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        items[i].hover_since = 0;
}
