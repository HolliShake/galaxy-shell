/*
 * notifications.c — the Freedesktop Notifications service on the
 * session bus (Common/), rendering through the OSD bubbles
 * (Osd/osd.c).
 *
 * Protocol coverage (the org.freedesktop.Notifications spec v1.2):
 *   - Notify with actions (as pairs of key, label) — the buttons
 *     render on the bubble and fire ActionInvoked when clicked
 *   - hints: urgency (low/normal/critical with distinct border
 *     styling and default timeouts), image-data (raw ARGB32 pixmaps
 *     decoded into Cairo surfaces), image-path and the app_icon
 *     argument (an icon name or a file path, loaded through the icon
 *     theme engine)
 *   - body markup: the <b>, <i>, <u>, <a> subset, sanitized (every
 *     other tag and entity is escaped) and rendered through Pango
 *   - replace-id: a Notify carrying an existing id reuses it and the
 *     bubble updates in place
 *   - CloseNotification + NotificationClosed with the spec's reasons
 *     (1 expired, 2 dismissed by the user, 3 closed by a call)
 *   - GetCapabilities reports exactly what is implemented: actions,
 *     body, body-markup, icon-static
 *   - do-not-disturb ([notifications] dnd, or galaxyctl): bubbles are
 *     suppressed, history keeps recording, expiry still emits
 *     NotificationClosed(1)
 *   - an in-memory history ring (the last NOTIFICATION_HISTORY
 *     notifications) exposed for galaxyctl / the notification center
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include <dbus/dbus.h>

#define NOTIFICATION_LIMIT 64
#define NOTIFICATION_DEFAULT_TIMEOUT 4000
#define NOTIFICATION_LOW_TIMEOUT     2500
#define NOTIFICATION_HISTORY        20
#define NOTIFICATION_MAX_ACTIONS      6
#define ICON_SIZE                    36

/* The close reasons from the spec. */
enum {
    CLOSED_EXPIRED = 1,      /* the timeout elapsed            */
    CLOSED_DISMISSED = 2,    /* the user clicked it away        */
    CLOSED_BY_CALL = 3,      /* CloseNotification was called    */
};

typedef struct {
    uint32_t id;
    unsigned long expires_at;
    bool active;
    bool has_deadline;
    int urgency;                       /* 0 low · 1 normal · 2 critical */
    char action_keys[NOTIFICATION_MAX_ACTIONS][64];
    char action_labels[NOTIFICATION_MAX_ACTIONS][48];
    int n_actions;
} Notification;

/* One history entry — the public type from galaxy.h is used directly
 * (galaxyctl / a notification center read it through the API). */

static DBusConnection *bus;
static int bus_fd = -1;
static Notification notifications[NOTIFICATION_LIMIT];
static uint32_t next_id = 1;
static GalaxyNotificationHistoryEntry history[NOTIFICATION_HISTORY];
static int history_next;               /* ring: next write slot */
static int history_count;

/* ------------------------------------------------------------------ */
/* History                                                              */
/* ------------------------------------------------------------------ */

static void history_push(const char *app_name, const char *title,
                         const char *body, int urgency)
{
    GalaxyNotificationHistoryEntry *h = &history[history_next];
    snprintf(h->app_name, sizeof h->app_name, "%s",
             app_name ? app_name : "");
    snprintf(h->title, sizeof h->title, "%s", title ? title : "");
    snprintf(h->body, sizeof h->body, "%s", body ? body : "");
    h->urgency = urgency;
    h->at_ms = now_ms();
    history_next = (history_next + 1) % NOTIFICATION_HISTORY;
    if (history_count < NOTIFICATION_HISTORY)
        history_count++;
}

/*
 * notifications_history() — copy the recorded history, newest first,
 * into <out> (at most <cap> entries).  Returns the available count
 * (AFTER the view filter below, so the bell badge and the center agree).
 *
 * "Clear all" (notifications_clear_view) does not wipe the ring — the
 * log keeps recording and galaxyctl history still answers from it —
 * but entries stamped before the cut are hidden from every consumer of
 * this function (the center's list, the bell's unread count), so the
 * UI reads empty while records that arrive later still show.
 */
static unsigned long s_view_cut_ms;
static bool s_view_cut;

void notifications_clear_view(void)
{
    s_view_cut = true;
    s_view_cut_ms = now_ms();
}

static bool view_hidden(unsigned long at_ms)
{
    return s_view_cut && at_ms <= s_view_cut_ms;
}

int notifications_history(GalaxyNotificationHistoryEntry *out, int cap)
{
    int n = 0, avail = 0;
    for (int i = 0; i < history_count; i++) {
        int idx = (history_next - 1 - i + NOTIFICATION_HISTORY * 2) %
                  NOTIFICATION_HISTORY;
        if (view_hidden(history[idx].at_ms))
            continue;                   /* cleared from the view */
        avail++;
        if (n < cap)
            out[n++] = history[idx];
    }
    return avail;
}

/* The history entry type is public for galaxyctl (Sec 9) — the name
 * mirrors the file-local struct deliberately; see galaxy.h. */

bool notifications_dnd(void)
{
    return cfg_bool("notifications.dnd", false);
}

void notifications_set_dnd(bool on)
{
    if (!config_set_value("notifications.dnd", on ? "true" : "false"))
        return;
    cfg_touch();
}

/* ------------------------------------------------------------------ */
/* Signals                                                              */
/* ------------------------------------------------------------------ */

static void notification_signal2(const char *member, uint32_t id,
                                 const char *key)
{
    if (!bus)
        return;
    DBusMessage *signal = dbus_message_new_signal(
            "/org/freedesktop/Notifications",
            "org.freedesktop.Notifications", member);
    if (!signal)
        return;
    if (key)
        dbus_message_append_args(signal,
                                 DBUS_TYPE_UINT32, &id,
                                 DBUS_TYPE_STRING, &key,
                                 DBUS_TYPE_INVALID);
    else
        dbus_message_append_args(signal,
                                 DBUS_TYPE_UINT32, &id,
                                 DBUS_TYPE_INVALID);
    if (!dbus_connection_send(bus, signal, nullptr))
        fprintf(stderr, GALAXY_NAME ": could not queue notification signal\n");
    dbus_message_unref(signal);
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

/* ------------------------------------------------------------------ */
/* Record lifecycle                                                     */
/* ------------------------------------------------------------------ */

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
        notification_closed(oldest->id, CLOSED_EXPIRED);
        oldest->active = false;
    }
    return oldest;
}

/* ------------------------------------------------------------------ */
/* D-Bus plumbing                                                       */
/* ------------------------------------------------------------------ */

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

/* ------------------------------------------------------------------ */
/* Icon + markup helpers                                                */
/* ------------------------------------------------------------------ */

/*
 * decode_pixmap_hint() — the image-data / icon_data hint (a(iiay)):
 * big-endian ARGB32 data decoded into a premultiplied Cairo surface.
 */
static cairo_surface_t *decode_pixmap_hint(DBusMessageIter *variant)
{
    if (dbus_message_iter_get_arg_type(variant) != DBUS_TYPE_ARRAY)
        return nullptr;
    DBusMessageIter array, fields;
    dbus_message_iter_recurse(variant, &array);
    if (dbus_message_iter_get_arg_type(&array) != DBUS_TYPE_STRUCT)
        return nullptr;
    dbus_message_iter_recurse(&array, &fields);
    int32_t width = 0, height = 0;
    if (dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_INT32)
        return nullptr;
    dbus_message_iter_get_basic(&fields, &width);
    if (!dbus_message_iter_next(&fields) ||
            dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_INT32)
        return nullptr;
    dbus_message_iter_get_basic(&fields, &height);
    if (!dbus_message_iter_next(&fields) ||
            dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_ARRAY)
        return nullptr;
    if (width <= 0 || height <= 0 || width > 512 || height > 512)
        return nullptr;

    DBusMessageIter bytes;
    dbus_message_iter_recurse(&fields, &bytes);
    size_t want = (size_t)width * (size_t)height * 4;
    unsigned char *data = xmalloc(want);
    size_t got = 0;
    while (dbus_message_iter_get_arg_type(&bytes) == DBUS_TYPE_BYTE &&
           got < want) {
        unsigned char b;
        dbus_message_iter_get_basic(&bytes, &b);
        data[got++] = b;
        dbus_message_iter_next(&bytes);
    }
    if (got < want) {                           /* truncated pixmap */
        free(data);
        return nullptr;
    }
    /* big-endian a,r,g,b -> premultiplied little-endian ARGB32 */
    for (size_t p = 0; p < (size_t)width * (size_t)height; p++) {
        unsigned char a = data[p * 4], r = data[p * 4 + 1],
                      g = data[p * 4 + 2], b = data[p * 4 + 3];
        data[p * 4]     = (unsigned char)((unsigned)b * a / 255);
        data[p * 4 + 1] = (unsigned char)((unsigned)g * a / 255);
        data[p * 4 + 2] = (unsigned char)((unsigned)r * a / 255);
        data[p * 4 + 3] = a;
    }
    cairo_surface_t *surface = cairo_image_surface_create_for_data(
        data, CAIRO_FORMAT_ARGB32, width, height, width * 4);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        free(data);
        return nullptr;
    }
    cairo_surface_set_user_data(surface, nullptr, data, free);
    return surface;
}

/*
 * sanitize_markup() — reduce raw notification body text to the
 * supported Pango subset: <b>, <i>, <u>, <a> (plus their closing
 * tags).  Every other tag, every angle bracket and every stray & is
 * escaped, so a hostile body can neither inject Pango markup the
 * renderer does not support nor break the layout.  Returns a
 * freshly allocated string.
 */
static char *sanitize_markup(const char *body)
{
    if (!body)
        return nullptr;
    size_t cap = strlen(body) * 6 + 8;         /* worst case &amp; etc. */
    char *out = xmalloc(cap);
    size_t o = 0;

    #define PUT(...) do { \
            o += (size_t)snprintf(out + o, cap - o, __VA_ARGS__); \
            if (o >= cap) { free(out); return nullptr; } \
        } while (0)

    for (const char *p = body; *p; p++) {
        if (*p != '<') {                        /* regular text */
            if (*p == '&')
                PUT("&amp;");
            else if ((unsigned char)*p < 128 || (unsigned char)*p >= 0xC0)
                PUT("%c", *p);                   /* UTF-8 lead or ASCII */
            else
                PUT("%c", *p);                  /* UTF-8 continuation */
            continue;
        }
        /* a tag: check against the whitelist; <a href="…"> link tags
         * (with any attributes) render underlined — Pango markup has
         * no hyperlink tag of its own */
        static const struct {
            const char *tag;        /* what the input contains        */
            const char *out;        /* what Pango gets                */
            bool any_attrs;         /* consume up to '>' when set      */
        } allowed[] = {
            { "<b>",  "<b>",  false }, { "</b>", "</b>", false },
            { "<i>",  "<i>",  false }, { "</i>", "</i>", false },
            { "<u>",  "<u>",  false }, { "</u>", "</u>", false },
            { "<a",   "<u>",  true  }, { "</a>", "</u>", false },
        };
        bool ok = false;
        for (size_t k = 0; k < sizeof allowed / sizeof allowed[0]; k++)
            if (strncmp(p, allowed[k].tag, strlen(allowed[k].tag)) == 0) {
                PUT("%s", allowed[k].out);
                p += strlen(allowed[k].tag) - 1;
                if (allowed[k].any_attrs)    /* skip to the tag's end */
                    while (*p && *p != '>')
                        p++;
                ok = true;
                break;
            }
        if (!ok)
            PUT("&lt;");                        /* any other tag: text */
    }
    out[o] = '\0';
    return out;
    #undef PUT
}

/* ------------------------------------------------------------------ */
/* Bubble click callback                                                */
/* ------------------------------------------------------------------ */

/*
 * osd_action() — the OSD reports a click on notification <id>: an
 * action button (key set) fires ActionInvoked, and either way the
 * notification is over (closed with the dismissed reason).
 */
static void osd_action(void *user, uint32_t id, const char *key)
{
    (void)user;
    Notification *n = notification_find(id);
    if (n) {
        if (key)
            notification_signal2("ActionInvoked", id, key);
        n->active = false;
    }
    notification_closed(id, CLOSED_DISMISSED);
}

/* ------------------------------------------------------------------ */
/* Notify                                                               */
/* ------------------------------------------------------------------ */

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

    /* actions: (key, label) pairs; keep up to NOTIFICATION_MAX_ACTIONS */
    char keys[NOTIFICATION_MAX_ACTIONS][64];
    char labels[NOTIFICATION_MAX_ACTIONS][48];
    int n_actions = 0;
    {
        DBusMessageIter actions;
        dbus_message_iter_recurse(&iter, &actions);
        for (int i = 0; i < NOTIFICATION_MAX_ACTIONS * 2; i++) {
            if (dbus_message_iter_get_arg_type(&actions) != DBUS_TYPE_STRING)
                break;
            const char *s = nullptr;
            dbus_message_iter_get_basic(&actions, &s);
            if (n_actions < NOTIFICATION_MAX_ACTIONS) {
                if (i % 2 == 0)
                    snprintf(keys[n_actions], sizeof keys[n_actions],
                             "%s", s ? s : "");
                else
                    snprintf(labels[n_actions], sizeof labels[n_actions],
                             "%s", s ? s : "");
            }
            if (i % 2 == 1)
                n_actions++;
            if (!dbus_message_iter_next(&actions))
                break;
        }
    }

    if (!dbus_message_iter_next(&iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY)
        goto invalid_args;

    /* hints: urgency, image-data, image-path (icon fallbacks) */
    int urgency = 1;
    cairo_surface_t *icon = nullptr;
    char icon_path[256] = "";
    {
        DBusMessageIter hints;
        dbus_message_iter_recurse(&iter, &hints);
        while (dbus_message_iter_get_arg_type(&hints) ==
               DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter entry, value;
            const char *key = nullptr;
            dbus_message_iter_recurse(&hints, &entry);
            if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING)
                break;
            dbus_message_iter_get_basic(&entry, &key);
            if (!dbus_message_iter_next(&entry) ||
                    dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT)
                break;
            dbus_message_iter_recurse(&entry, &value);

            if (key && strcmp(key, "urgency") == 0) {
                /* byte per the spec; gdbus and friends send int32 */
                int type = dbus_message_iter_get_arg_type(&value);
                if (type == DBUS_TYPE_BYTE || type == DBUS_TYPE_INT32) {
                    dbus_uint32_t u = 0;
                    dbus_message_iter_get_basic(&value, &u);
                    urgency = (int)u;
                }
            } else if (key && !icon &&
                    (strcmp(key, "image-data") == 0 ||
                     strcmp(key, "icon_data") == 0)) {
                icon = decode_pixmap_hint(&value);
            } else if (key && strcmp(key, "image-path") == 0 &&
                    dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING) {
                const char *s = nullptr;
                dbus_message_iter_get_basic(&value, &s);
                snprintf(icon_path, sizeof icon_path, "%s", s ? s : "");
            }
            dbus_message_iter_next(&hints);
        }
    }
    if (urgency < 0 || urgency > 2)
        urgency = 1;

    if (!dbus_message_iter_next(&iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INT32)
        goto invalid_args;
    int32_t expire_timeout;
    dbus_message_iter_get_basic(&iter, &expire_timeout);

    /* icon fallbacks: image-data hint > image-path/app_icon */
    if (!icon && (icon_path[0] || (app_icon && *app_icon))) {
        const char *name = icon_path[0] ? icon_path : app_icon;
        icon = icon_surface(name, ICON_SIZE);
    }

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

    /* Per-urgency default timeouts; explicit positive timeouts win.
     * Per the freedesktop spec expire_timeout == -1 asks for the
     * server's default, not "no deadline": resolve it (as before for
     * 0 and other junk) per urgency — low 2.5 s, normal 4 s, critical
     * keeping "never expires on its own" (a critical bubble with no
     * explicit timeout still waits for the user's dismissal).  The
     * resolved value flows into osd_notification(), whose
     * expire_timeout_ms >= 0 test then arms the bubble's
     * has_deadline, so osd_tick() retires it. */
    int timeout = expire_timeout;
    if (timeout <= 0)
        timeout = urgency == 0 ? NOTIFICATION_LOW_TIMEOUT
                 : urgency == 2 ? -1 : NOTIFICATION_DEFAULT_TIMEOUT;

    char title[96];
    snprintf(title, sizeof title, "%s", summary && *summary
            ? summary : "Notification");
    char *markup = sanitize_markup(body && *body ? body : "");
    char *prefix = sanitize_markup(app_name && *app_name ? app_name : "");
    char text[192];
    if (markup && prefix && *prefix)
        snprintf(text, sizeof text, "<b>%s:</b> %s", prefix, markup);
    else if (markup)
        snprintf(text, sizeof text, "%s", markup);
    else if (prefix)
        snprintf(text, sizeof text, "<b>%s</b>", prefix);
    else
        text[0] = '\0';
    free(markup);
    free(prefix);

    n->active = true;
    n->urgency = urgency;
    n->n_actions = n_actions;
    for (int i = 0; i < n_actions; i++) {
        snprintf(n->action_keys[i], sizeof n->action_keys[i], "%s", keys[i]);
        snprintf(n->action_labels[i], sizeof n->action_labels[i], "%s", labels[i]);
    }
    n->has_deadline = timeout >= 0;
    n->expires_at = timeout < 0 ? 0 : now_ms() + (unsigned long)timeout;

    history_push(app_name, title, body, urgency);

    if (notifications_dnd()) {
        /* suppressed: the bubble will never be shown, so the record
         * closes as "expired" right away instead of lingering — a
         * suppressed no-deadline notification would otherwise stay
         * active forever, and one with a resolved default deadline
         * would keep a slot busy for seconds the user never sees. */
        if (icon)
            cairo_surface_destroy(icon);
        n->active = false;
        notification_closed(n->id, CLOSED_EXPIRED);
    } else {
        const char *akeys[NOTIFICATION_MAX_ACTIONS];
        const char *alabels[NOTIFICATION_MAX_ACTIONS];
        for (int i = 0; i < n_actions; i++) {
            akeys[i] = n->action_keys[i];
            alabels[i] = n->action_labels[i];
        }
        osd_notification(n->id, title, text, timeout, urgency, icon,
                         akeys, alabels, n_actions, osd_action, nullptr);
    }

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

/* ------------------------------------------------------------------ */
/* The rest of the interface                                            */
/* ------------------------------------------------------------------ */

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
    /* report exactly what this server implements */
    const char *capabilities[] = {
        "body", "body-markup", "actions", "icon-static",
    };
    for (size_t k = 0; k < sizeof capabilities / sizeof capabilities[0]; k++)
        if (!dbus_message_iter_append_basic(&array, DBUS_TYPE_STRING,
                                            &capabilities[k])) {
            dbus_message_unref(response);
            return method_error(message, DBUS_ERROR_NO_MEMORY,
                                "Could not build notification capabilities");
        }
    if (!dbus_message_iter_close_container(&iter, &array)) {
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
        notification_closed(id, CLOSED_BY_CALL);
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
        "</method>"
        "<signal name='NotificationClosed'>"
        "<arg type='u'/><arg type='u'/></signal>"
        "<signal name='ActionInvoked'>"
        "<arg type='u'/><arg type='s'/></signal>"
        "</interface></node>";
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

/* ------------------------------------------------------------------ */
/* Lifecycle                                                            */
/* ------------------------------------------------------------------ */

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
        if (!n->active || !n->has_deadline || now < n->expires_at)
            continue;
        uint32_t id = n->id;
        n->active = false;
        osd_notification_close(id);
        notification_closed(id, CLOSED_EXPIRED);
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
