/*
 * sni.c — the StatusNotifierItem tray host (Applets/).
 *
 * Modern applications (Electron, Qt6, many GNOME apps, pasystray, …)
 * expose their tray icons through the freedesktop StatusNotifierItem
 * (SNI) protocol instead of the legacy XEmbed systray, so GalaxyShell
 * owns org.kde.StatusNotifierWatcher on the session bus and renders
 * those icons next to the XEmbed ones in the panel tray module.
 *
 * Protocol coverage:
 *   - owns org.kde.StatusNotifierWatcher (detects an existing one and
 *     stands down — only XEmbed keeps working in that case)
 *   - announces itself as a StatusNotifierHost
 *   - RegisterStatusNotifierItem: both the name-based form
 *     ("org.kde.StatusNotifierItem-pid-1") and the path-based form
 *     (sender + "/org/ayatana/NotificationItem/<app>" path) register
 *   - reads item properties through org.freedesktop.DBus Properties.GetAll
 *     (Id, Title, Status, IconName, IconThemePath, IconPixmap, ToolTip,
 *     Menu), follows PropertiesChanged and the NewIcon / NewStatus /
 *     NewTitle / NewToolTip signals, and NameOwnerChanged for removal
 *   - icons: a themed IconName (the item's private IconThemePath is
 *     searched first) as a Cairo surface, else the IconPixmap that
 *     travels on the wire
 *   - left click calls Activate first, falling back to the item's DBusMenu
 *     only when Activate is unimplemented; right click opens a published
 *     DBusMenu or calls ContextMenu when there is no menu
 *   - middle click → SecondaryActivate, wheel → Scroll
 *   - hover shows the item's ToolTip in the OSD
 *
 * No call ever blocks and no call installs a libdbus callback.  Every
 * call goes through the request registry below: it is answered when its
 * reply is dispatched, or dropped at its own deadline — the shell's
 * select() loop does not service libdbus timeouts, so a call that relied
 * on them would wait forever.  Whatever the other end says — a value, a
 * D-Bus error, nothing at all — ends up as an ordinary event here: the
 * tray never crashes on an item's answer, in either direction.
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

#define SNI_MAX_ITEMS        16
#define SNI_ICON_SIZE        22      /* matches TRAY_ICON_SIZE */
/* appindicator clients (pasystray, nm-applet through libappindicator)
 * publish wire pixmaps well past 64x64; accept up to 128x128-worth of
 * pixels plus slack, and still reject anything larger. */
#define SNI_PIXMAP_MAX   (128 * 128 * 4 + 16)
#define SNI_CALL_TIMEOUT   1000      /* ms to answer a call before we drop it */
#define SNI_GIVE_UP           3     /* unanswered property reads, then drop */
#define SNI_INTERFACE "org.kde.StatusNotifierItem"

/*
 * One registered item.  <service> is the bus name every call goes to:
 * the well-known name of a name-based registration, or the unique name
 * of the registering client for a path-based one.  <owner> is the
 * unique name behind it, so that its signals (whose sender is always a
 * unique name) can be matched either way.  <gen> numbers the slot's
 * occupants: a reply or signal ticketed with an older value belongs to
 * an item that is gone.
 */
typedef struct {
    bool alive;
    char service[128];
    char owner[64];
    char path[192];
    char id[128];
    char title[128];               /* Title / tooltip title           */
    char tooltip[160];             /* tooltip description             */
    char status[24];               /* Active / Passive / NeedsAttention */
    char icon_name[128];           /* IconName (themed, or a path)    */
    char icon_path[256];           /* IconThemePath                   */
    char menu[192];                /* DBusMenu object path, '' = none */
    bool item_is_menu;             /* SNI ItemIsMenu property         */
    cairo_surface_t *icon;         /* the named icon from the theme   */
    cairo_surface_t *pixmap;       /* decoded IconPixmap (owned)      */
    SniRequest *request;           /* property read in flight, null = none */
    bool reread;                   /* it changed while that read was out */
    unsigned failures;            /* property reads that never answered */
    unsigned long hover_since;    /* 0 = not hovered                 */
    unsigned gen;
} SniItem;

/* Every request's ticket: which slot, and which of its occupants. */
typedef struct {
    int slot;
    unsigned gen;
} SniTicket;

typedef struct {
    int slot;
    unsigned gen;
    int px, py;
    int fallback_x;
    Time time;
} SniClickTicket;

static DBusConnection *bus;
static int bus_fd = -1;
static SniItem items[SNI_MAX_ITEMS];
static bool s_watcher_owned;
static char s_host_name[128];

/* ------------------------------------------------------------------ */
/* Request registry: every call the host waits for                    */
/* ------------------------------------------------------------------ */

/*
 * The shell's loop integrates libdbus with a select() set and a plain
 * read_write(0) + dispatch(); that never services libdbus timeouts and
 * a notify function is not needed.  Each call is polled instead:
 * dbus_pending_call_get_completed() flips once its reply (a value or
 * an error) has been dispatched, and dbus_pending_call_steal_reply()
 * hands it over — it aborts the process on a call that is not
 * completed, so it is only ever called after that check.  A call that
 * passes its deadline is cancelled and reported unanswered.
 *
 * <done> runs exactly once per request, never from inside libdbus, and
 * owns <user>.  A request is unlinked before <done> runs, so <done> may
 * cancel or issue other requests; while a pump is iterating, finished
 * requests are only retired to a list and freed when the pump is over,
 * which keeps the loop's cursor valid.
 */
struct SniRequest {
    DBusPendingCall *call;        /* our reference, released when finished */
    unsigned long deadline_ms;
    SniReplyFn done;
    void *user;
    struct SniRequest *prev, *next;
    bool dead;                    /* cancelled: unlinked, off the registry */
};

static SniRequest *s_requests;    /* newest first                      */
static SniRequest *s_retired;     /* finished during a pump, to be freed */
static int s_pumping;

static void sni_retire(SniRequest *req)
{
    req->dead = true;
    req->prev = nullptr;
    if (s_pumping > 0) {
        req->next = s_retired;
        s_retired = req;
    } else {
        free(req);
    }
}

static void sni_finish(SniRequest *req, DBusMessage *reply)
{
    SniReplyFn done = req->done;
    void *user = req->user;
    if (req->prev)
        req->prev->next = req->next;
    else
        s_requests = req->next;
    if (req->next)
        req->next->prev = req->prev;
    dbus_pending_call_unref(req->call);
    sni_retire(req);
    if (done)
        done(reply, user);          /* it owns <user>; we still own <reply> */
}

SniRequest *sni_request(DBusMessage *call, unsigned timeout_ms,
                        SniReplyFn done, void *user)
{
    if (!bus || !call)
        return nullptr;
    DBusPendingCall *pending = nullptr;
    if (!dbus_connection_send_with_reply(bus, call, &pending, (int)timeout_ms) ||
            !pending)
        return nullptr;

    SniRequest *req = xmalloc(sizeof *req);
    *req = (SniRequest){
        .call = pending,
        .deadline_ms = now_ms() + timeout_ms,
        .done = done,
        .user = user,
        .next = s_requests,
    };
    if (s_requests)
        s_requests->prev = req;
    s_requests = req;
    return req;
}

void sni_request_cancel(SniRequest *req)
{
    if (!req || req->dead)
        return;
    dbus_pending_call_cancel(req->call);
    sni_finish(req, nullptr);
}

static void sni_requests_pump(void)
{
    unsigned long now = now_ms();
    s_pumping++;
    SniRequest *req = s_requests, *next;
    while (req) {
        next = req->next;
        DBusMessage *reply = nullptr;
        if (dbus_pending_call_get_completed(req->call))
            reply = dbus_pending_call_steal_reply(req->call);
        if (reply || now >= req->deadline_ms)
            sni_finish(req, reply); /* may retire <next> through <done> */
        if (reply)
            dbus_message_unref(reply);
        if (next && next->dead)
            break;                  /* the rest continues on the next pump */
        req = next;
    }
    if (--s_pumping == 0) {
        while (s_retired) {
            SniRequest *dead = s_retired;
            s_retired = dead->next;
            free(dead);
        }
    }
}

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

/*
 * sni_find_sender() — the item a signal's sender belongs to.  A signal
 * always carries a unique name: that is the service itself for a
 * path-based registration, and the owner behind a name-based one.
 */
static SniItem *sni_find_sender(const char *sender)
{
    if (!sender)
        return nullptr;
    for (int i = 0; i < SNI_MAX_ITEMS; i++) {
        SniItem *item = &items[i];
        if (!item->alive)
            continue;
        if (strcmp(item->service, sender) == 0 ||
                (item->owner[0] && strcmp(item->owner, sender) == 0))
            return item;
    }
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

/*
 * sni_append_string() / sni_append_int32() — append one argument to a
 * method call through the iterator API.  Unlike the varargs of
 * dbus_message_append_args(), which makes it all too easy to pass an
 * array in a struct where a pointer to the value is required, these
 * take the value itself and cannot be given the wrong thing.
 */
static bool sni_append_string(DBusMessage *call, const char *text)
{
    DBusMessageIter iter;
    dbus_message_iter_init_append(call, &iter);
    return dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &text);
}

static bool sni_append_int32(DBusMessage *call, int32_t value)
{
    DBusMessageIter iter;
    dbus_message_iter_init_append(call, &iter);
    return dbus_message_iter_append_basic(&iter, DBUS_TYPE_INT32, &value);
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
    if (service)
        sni_append_string(signal, service);
    sni_send(signal);
}

static void sni_add_match(const char *rule)
{
    DBusError error;
    dbus_error_init(&error);
    dbus_bus_add_match(bus, rule, &error);
    if (dbus_error_is_set(&error)) {
        fprintf(stderr, GALAXY_NAME ": SNI match rule failed: %s\n",
                error.message);
        dbus_error_free(&error);
    }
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
/* Property reads (polled, never block the loop)                      */
/* ------------------------------------------------------------------ */

static void sni_read_properties(SniItem *item);

static void sni_item_changed(SniItem *item, bool relayout)
{
    if (relayout)
        tray_notify_layout();          /* same path an XEmbed dock takes */
    else
        panel_update();                /* just repaint the icons         */
}

static void sni_copy_string(DBusMessageIter *value, char *out, size_t size)
{
    const char *s = nullptr;
    dbus_message_iter_get_basic(value, &s);
    snprintf(out, size, "%s", s ? s : "");
}

/*
 * sni_apply_property() — merge one property into the item's snapshot.
 * Returns true for the two name properties the icon lookup depends on,
 * so the caller can re-resolve the icon afterwards.
 */
static bool sni_apply_property(SniItem *item, const char *key,
                              DBusMessageIter *value)
{
    int type = dbus_message_iter_get_arg_type(value);
    if (!strcmp(key, "Id") && type == DBUS_TYPE_STRING) {
        sni_copy_string(value, item->id, sizeof item->id);
    } else if (!strcmp(key, "Title") && type == DBUS_TYPE_STRING) {
        sni_copy_string(value, item->title, sizeof item->title);
    } else if (!strcmp(key, "Status") && type == DBUS_TYPE_STRING) {
        sni_copy_string(value, item->status, sizeof item->status);
        if (!item->status[0])
            snprintf(item->status, sizeof item->status, "Active");
    } else if (!strcmp(key, "IconName") && type == DBUS_TYPE_STRING) {
        sni_copy_string(value, item->icon_name, sizeof item->icon_name);
        return true;
    } else if (!strcmp(key, "IconThemePath") && type == DBUS_TYPE_STRING) {
        sni_copy_string(value, item->icon_path, sizeof item->icon_path);
        return true;
    } else if (!strcmp(key, "IconPixmap")) {
        cairo_surface_t *pixmap = sni_decode_pixmap(value);
        if (pixmap) {
            if (item->pixmap)
                cairo_surface_destroy(item->pixmap);
            item->pixmap = pixmap;
        }
    } else if (!strcmp(key, "Menu") &&
               (type == DBUS_TYPE_OBJECT_PATH || type == DBUS_TYPE_STRING)) {
        /* the spec says object path; items built on older toolkits send
         * the same value as a string */
        sni_copy_string(value, item->menu, sizeof item->menu);
    } else if (!strcmp(key, "ItemIsMenu") && type == DBUS_TYPE_BOOLEAN) {
        dbus_bool_t item_is_menu = FALSE;
        dbus_message_iter_get_basic(value, &item_is_menu);
        item->item_is_menu = item_is_menu != FALSE;
    } else if (!strcmp(key, "ToolTip")) {
        /* (s(iiay)ss): icon, pixmap, title, description */
        DBusMessageIter tip;
        dbus_message_iter_recurse(value, &tip);
        if (dbus_message_iter_get_arg_type(&tip) == DBUS_TYPE_STRING)
            dbus_message_iter_next(&tip);          /* icon name */
        if (dbus_message_iter_get_arg_type(&tip) == DBUS_TYPE_STRUCT)
            dbus_message_iter_next(&tip);          /* pixmap   */
        if (dbus_message_iter_get_arg_type(&tip) == DBUS_TYPE_STRING)
            sni_copy_string(&tip, item->title, sizeof item->title);
        if (dbus_message_iter_next(&tip) &&
                dbus_message_iter_get_arg_type(&tip) == DBUS_TYPE_STRING)
            sni_copy_string(&tip, item->tooltip, sizeof item->tooltip);
    }
    return false;
}

/*
 * sni_resolve_icon() — load the item's named icon.  IconThemePath comes
 * first: an application that ships its own icons points at its private
 * directory, which no theme lookup knows about.  An IconName that is
 * an absolute path is a file; anything else goes through the theme
 * search.  GThemedIcon-style suffix variants follow: appindicator
 * clients (pasystray, nm-applet) publish the bare name —
 * "audio-volume-muted" — while the installed theme ships the "-panel"
 * and "-symbolic" spellings of the same icon, so when the bare name
 * misses, the conventional suffixes are probed in order through the
 * same theme lookup.  Nothing found leaves <icon> null and the wire
 * pixmap (or the placeholder) is painted instead.
 */
static void sni_resolve_icon(SniItem *item)
{
    cairo_surface_t *named = nullptr;
    if (item->icon_name[0] == '/')
        named = icon_surface(item->icon_name, SNI_ICON_SIZE);
    else if (item->icon_name[0]) {
        if (item->icon_path[0])
            named = icon_surface_in_dir(item->icon_path, item->icon_name,
                                        SNI_ICON_SIZE);
        if (!named)
            named = icon_surface(item->icon_name, SNI_ICON_SIZE);
        /* bare name missed: probe the themed spellings, most specific
         * first — exactly the fallbacks GThemedIcon clients expect */
        static const char *variants[] = {
            "-panel", "-symbolic", "-fallback", nullptr
        };
        char probe[160];               /* icon_name is 128 bytes */
        for (int i = 0; !named && variants[i]; i++) {
            snprintf(probe, sizeof probe, "%s%s",
                     item->icon_name, variants[i]);
            named = icon_surface(probe, SNI_ICON_SIZE);
        }
    }
    if (item->icon)
        cairo_surface_destroy(item->icon);
    item->icon = named;
}

static void sni_free_surfaces(SniItem *item)
{
    if (item->icon)
        cairo_surface_destroy(item->icon);
    if (item->pixmap)
        cairo_surface_destroy(item->pixmap);
    item->icon = item->pixmap = nullptr;
}

static void sni_remove(int slot);

/*
 * properties_done() — the property read answered (or did not).  The
 * ticket's generation guards against the slot having been recycled
 * while the reply was in flight.  A successful GetAll is a full
 * snapshot, so the icon and menu fields are rebuilt from scratch: an
 * icon the item dropped is really gone.
 */
static void properties_done(DBusMessage *reply, void *user)
{
    SniTicket *ticket = user;
    int slot = ticket->slot;
    unsigned gen = ticket->gen;
    free(ticket);
    if (slot < 0 || slot >= SNI_MAX_ITEMS)
        return;
    SniItem *item = &items[slot];
    item->request = nullptr;          /* this read is over, whatever came */

    if (!item->alive || item->gen != gen)
        return;                      /* recycled slot, or removed */

    if (!reply || dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN) {
        /* a D-Bus error (an item that implements no Properties) or no
         * answer at all: give it a couple more chances, then drop it */
        if (++item->failures >= SNI_GIVE_UP)
            sni_remove(slot);
        return;
    }
    item->failures = 0;

    DBusMessageIter iter, dict;
    if (!dbus_message_iter_init(reply, &iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY)
        return;
    dbus_message_iter_recurse(&iter, &dict);

    bool icons_changed = false;
    char menu_before[192];           /* an open menu belongs to this path */
    snprintf(menu_before, sizeof menu_before, "%s", item->menu);
    item->icon_name[0] = item->icon_path[0] = item->menu[0] = '\0';
    item->item_is_menu = false;
    if (item->pixmap) {
        cairo_surface_destroy(item->pixmap);
        item->pixmap = nullptr;
    }
    if (item->icon) {
        cairo_surface_destroy(item->icon);
        item->icon = nullptr;
    }
    for (; dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY;
            dbus_message_iter_next(&dict)) {
        DBusMessageIter entry, value;
        const char *key = nullptr;
        dbus_message_iter_recurse(&dict, &entry);
        if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING)
            continue;
        dbus_message_iter_get_basic(&entry, &key);
        if (!dbus_message_iter_next(&entry) ||
                dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT)
            continue;
        dbus_message_iter_recurse(&entry, &value);
        if (key)
            icons_changed |= sni_apply_property(item, key, &value);
    }
    sni_resolve_icon(item);

    if (menu_before[0] && strcmp(menu_before, item->menu) != 0)
        sni_menu_item_gone(slot);

    if (item->reread) {              /* it changed while this read was out */
        item->reread = false;
        sni_read_properties(item);
    }
    sni_item_changed(item, false);
}

/*
 * sni_read_properties() — issue the GetAll for one item.  At most one
 * read per item is in flight; one requested meanwhile is folded into
 * it and repeated the moment it lands, so a chatty item cannot pile up
 * calls faster than it answers them.
 */
static void sni_read_properties(SniItem *item)
{
    if (!bus || !item->alive)
        return;
    if (item->request) {
        item->reread = true;
        return;
    }
    DBusMessage *call = dbus_message_new_method_call(
        item->service, item->path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!call)
        return;
    if (!sni_append_string(call, SNI_INTERFACE)) {
        dbus_message_unref(call);
        return;
    }
    SniTicket *ticket = xmalloc(sizeof *ticket);
    *ticket = (SniTicket){ .slot = (int)(item - items), .gen = item->gen };
    item->request = sni_request(call, SNI_CALL_TIMEOUT, properties_done, ticket);
    dbus_message_unref(call);
    if (!item->request)
        free(ticket);
}

/*
 * owner_done() — GetNameOwner answered for a name-based registration:
 * remember the unique name so the item's signals can be matched.
 */
static void owner_done(DBusMessage *reply, void *user)
{
    SniTicket *ticket = user;
    int slot = ticket->slot;
    unsigned gen = ticket->gen;
    free(ticket);
    if (slot < 0 || slot >= SNI_MAX_ITEMS)
        return;
    SniItem *item = &items[slot];
    if (!item->alive || item->gen != gen)
        return;
    DBusMessageIter iter;
    if (reply && dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
            dbus_message_iter_init(reply, &iter) &&
            dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_STRING)
        sni_copy_string(&iter, item->owner, sizeof item->owner);
}

static void sni_resolve_owner(SniItem *item)
{
    DBusMessage *call = dbus_message_new_method_call(
            DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "GetNameOwner");
    if (!call)
        return;
    if (!sni_append_string(call, item->service)) {
        dbus_message_unref(call);
        return;
    }
    SniTicket *ticket = xmalloc(sizeof *ticket);
    *ticket = (SniTicket){ .slot = (int)(item - items), .gen = item->gen };
    if (!sni_request(call, SNI_CALL_TIMEOUT, owner_done, ticket))
        free(ticket);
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
    item->alive = false;             /* before the cancel: its done()
                                      * function must see the item gone */
    sni_menu_item_gone(slot);
    sni_request_cancel(item->request); /* no-op once it already landed */
    item->request = nullptr;
    item->reread = false;
    sni_free_surfaces(item);
    sni_emit("StatusNotifierItemUnregistered", item->service);
    tray_notify_layout();
}

/*
 * sni_add() — a registration arrived.  <owner> is the sender for a
 * path-based registration (the sender is the item's own connection);
 * a name-based registration learns its owner with GetNameOwner.
 */
static void sni_add(const char *service, const char *path, const char *owner)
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
    unsigned gen = item->gen + 1;            /* a new occupant          */
    memset(item, 0, sizeof *item);
    item->alive = true;
    item->gen = gen;
    snprintf(item->service, sizeof item->service, "%s", service);
    snprintf(item->owner, sizeof item->owner, "%s", owner ? owner : "");
    snprintf(item->path, sizeof item->path, "%s", path);
    snprintf(item->status, sizeof item->status, "Active");

    /* GALAXY_SNI_DEBUG=1: the slot, bus name and menu path of every
     * registration — diagnosing which tray icon sits where. */
    if (getenv("GALAXY_SNI_DEBUG"))
        fprintf(stderr, GALAXY_NAME ": SNI slot %d <- %s %s\n",
                slot, item->service, item->path);

    sni_emit("StatusNotifierItemRegistered", item->service);
    if (!item->owner[0])
        sni_resolve_owner(item);
    sni_read_properties(item);
    tray_notify_layout();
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
        sni_add(sender, arg, sender);         /* path-based registration */
    else
        sni_add(arg, "/StatusNotifierItem", nullptr); /* name-based one */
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
    const char *member = dbus_message_get_member(message);
    SniItem *item = sni_find_sender(dbus_message_get_sender(message));
    if (!item || !member)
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

/*
 * properties_changed() — org.freedesktop.DBus.Properties.PropertiesChanged
 * on an item: apply what changed, and re-read what was invalidated.
 * The StatusNotifierItem spec has its own New* signals, but items built
 * on toolkits that emit the standard one are followed too.
 */
static void properties_changed(DBusMessage *message)
{
    DBusMessageIter iter, changed;
    const char *interface = nullptr;
    if (!dbus_message_iter_init(message, &iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING)
        return;
    dbus_message_iter_get_basic(&iter, &interface);
    if (!interface || strcmp(interface, SNI_INTERFACE) != 0)
        return;
    SniItem *item = sni_find_sender(dbus_message_get_sender(message));
    if (!item)
        return;
    if (!dbus_message_iter_next(&iter) ||
            dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY)
        return;

    bool icons_changed = false, relayout = false, invalid = false;
    char menu_before[192];
    snprintf(menu_before, sizeof menu_before, "%s", item->menu);
    dbus_message_iter_recurse(&iter, &changed);
    for (; dbus_message_iter_get_arg_type(&changed) == DBUS_TYPE_DICT_ENTRY;
            dbus_message_iter_next(&changed)) {
        DBusMessageIter entry, value;
        const char *key = nullptr;
        dbus_message_iter_recurse(&changed, &entry);
        if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING)
            continue;
        dbus_message_iter_get_basic(&entry, &key);
        if (!dbus_message_iter_next(&entry) ||
                dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT)
            continue;
        dbus_message_iter_recurse(&entry, &value);
        if (!key)
            continue;
        icons_changed |= sni_apply_property(item, key, &value);
        if (strcmp(key, "Status") == 0)
            relayout = true;
    }
    if (icons_changed)
        sni_resolve_icon(item);
    if (menu_before[0] && strcmp(menu_before, item->menu) != 0)
        sni_menu_item_gone((int)(item - items));

    /* the third argument lists properties whose value did not travel */
    if (dbus_message_iter_next(&iter) &&
            dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_ARRAY) {
        DBusMessageIter names;
        dbus_message_iter_recurse(&iter, &names);
        invalid = dbus_message_iter_get_arg_type(&names) == DBUS_TYPE_STRING;
    }
    if (invalid)
        sni_read_properties(item);
    sni_item_changed(item, relayout);
}

/*
 * name_owner_changed() — a bus name appeared, changed hands or
 * vanished.  Every item dies with the connection behind it; a
 * well-known name that merely appeared belongs to an item that
 * registered before its NameAcquired — resolve its owner then.
 */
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
    if (!name)
        return;
    bool gone = !new_owner || !*new_owner;

    for (int i = SNI_MAX_ITEMS - 1; i >= 0; i--) {
        SniItem *item = &items[i];
        if (!item->alive)
            continue;
        bool by_owner = item->owner[0] && strcmp(item->owner, name) == 0;
        if (by_owner) {              /* a unique name never changes hands */
            if (gone)
                sni_remove(i);
        } else if (strcmp(item->service, name) == 0) {
            if (!gone && !*old_owner)
                sni_resolve_owner(item); /* the item's own name, late */
            else
                sni_remove(i);       /* gone, or a new owner took it   */
        }
    }
}

static void dispatch_signal(DBusMessage *message)
{
    const char *interface = dbus_message_get_interface(message);
    if (!interface)
        return;
    if (strcmp(interface, SNI_INTERFACE) == 0)
        item_signal(message);
    else if (strcmp(interface, "com.canonical.dbusmenu") == 0)
        sni_menu_dispatch(message);
    else if (strcmp(interface, "org.freedesktop.DBus") == 0) {
        const char *member = dbus_message_get_member(message);
        if (member && strcmp(member, "NameOwnerChanged") == 0)
            name_owner_changed(message);
        else if (member && strcmp(member, "PropertiesChanged") == 0)
            properties_changed(message);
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
 * item signals, property changes, DBusMenu updates and NameOwnerChanged.
 * A signal it has seen is fully handled: it is not offered to the pop
 * loop as well, so nothing is ever processed twice.
 */
static DBusHandlerResult sni_filter(DBusConnection *connection,
                                    DBusMessage *message, void *user)
{
    (void)connection;
    (void)user;
    if (dbus_message_get_type(message) == DBUS_MESSAGE_TYPE_SIGNAL) {
        dispatch_signal(message);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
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

    /* Take the host name the protocol asks hosts to register with, and
     * announce ourselves.  The watcher that would take the
     * RegisterStatusNotifierHost call is this very process: a call to
     * it could only ever be answered from inside our own dispatch, so
     * the announcement is made directly. */
    snprintf(s_host_name, sizeof s_host_name,
             "org.kde.StatusNotifierHost_%d_%d", getpid(), 1);
    dbus_bus_request_name(bus, s_host_name, DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
    if (dbus_error_is_set(&error))
        dbus_error_free(&error);
    sni_emit("StatusNotifierHostRegistered", nullptr);

    /* Watch item signals and name losses. */
    sni_add_match("type='signal',interface='" SNI_INTERFACE "'");
    sni_add_match("type='signal',sender='org.freedesktop.DBus',"
                  "interface='org.freedesktop.DBus',member='NameOwnerChanged'");
    sni_add_match("type='signal',interface='org.freedesktop.DBus',"
                  "member='PropertiesChanged'");
    sni_add_match("type='signal',interface='com.canonical.dbusmenu'");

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
    /* libdbus keeps a queued message in its own buffer until one of its
     * io calls runs, so besides readability the loop must come here
     * whenever something is waiting to go out — otherwise a call made
     * after the last arrival (a click's menu request) never leaves. */
    if (readable && bus_fd >= 0 && !FD_ISSET(bus_fd, readable) &&
            !dbus_connection_has_messages_to_send(bus))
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
        if (dbus_message_get_type(message) == DBUS_MESSAGE_TYPE_METHOD_CALL &&
                dbus_message_get_path(message) &&
                strcmp(dbus_message_get_path(message), "/StatusNotifierWatcher") == 0)
            watcher_message(message);
        else if (dbus_message_get_type(message) == DBUS_MESSAGE_TYPE_SIGNAL)
            dispatch_signal(message);
        dbus_message_unref(message);
    }
    sni_requests_pump();             /* answers that landed, calls that timed out */
}

void sni_tick(void)
{
    if (bus)
        sni_requests_pump();         /* a silent bus still has deadlines */
}

void sni_shutdown(void)
{
    if (!bus)
        return;
    sni_menu_shutdown();                     /* it may be waiting on a call */
    sni_gtk_shutdown();                      /* the readiness pipe, if any */
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        items[i].alive = false;              /* first: their pending reads
                                              * must not count as failures */
    while (s_requests)
        sni_request_cancel(s_requests);      /* reports each as unanswered */
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        sni_free_surfaces(&items[i]);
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

DBusConnection *sni_bus(void)
{
    return bus;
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

/* The item visible at tray-window x <px>, or null; its slot x in <slot_x>. */
static SniItem *sni_at_tray_x(int px, int xembed_end, int *slot_x)
{
    int x = xembed_end;
    for (int i = 0; i < SNI_MAX_ITEMS; i++) {
        SniItem *item = &items[i];
        if (!item->alive || strcmp(item->status, "Passive") == 0)
            continue;
        if (px >= x && px < x + SNI_ICON_SIZE) {
            if (slot_x)
                *slot_x = x;
            return item;
        }
        x += SNI_ICON_SIZE;
    }
    return nullptr;
}

/*
 * sni_paint() — paint every visible SNI icon from <x> rightward on
 * the tray host window through the Cairo canvas; returns the end x.
 * A themed icon wins over the wire pixmap; until either arrives a quiet
 * placeholder diamond keeps the slot.
 */
int sni_paint(Window w, int x, int y)
{
    GalaxyCairo canvas;
    bool drawing = galaxy_cairo_begin(&canvas, w);
    for (int i = 0; i < SNI_MAX_ITEMS; i++) {
        SniItem *item = &items[i];
        if (!item->alive || strcmp(item->status, "Passive") == 0)
            continue;
        cairo_surface_t *image = item->icon ? item->icon : item->pixmap;
        if (drawing && image) {
            int iw = cairo_image_surface_get_width(image);
            int ih = cairo_image_surface_get_height(image);
            if (iw > 0 && ih > 0) {
                double fit = (double)SNI_ICON_SIZE / (iw > ih ? iw : ih);
                cairo_save(canvas.context);
                cairo_set_operator(canvas.context, CAIRO_OPERATOR_OVER);
                cairo_translate(canvas.context,
                                x + (SNI_ICON_SIZE - iw * fit) / 2,
                                y + (SNI_ICON_SIZE - ih * fit) / 2);
                cairo_scale(canvas.context, fit, fit);
                cairo_set_source_surface(canvas.context, image, 0, 0);
                cairo_paint(canvas.context);
                cairo_restore(canvas.context);
            }
        } else if (drawing) {
            /* no icon (yet): a quiet placeholder keeps the slot */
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

static void sni_open_menu(int slot, int px, int py, int fallback_x,
                          unsigned button, Time time)
{
    if (sni_gtk_menu_spawn(slot, px, py, fallback_x, button, time))
        return;
    sni_menu_open(slot, fallback_x, SNI_ICON_SIZE);
}

static void sni_activate_done(DBusMessage *reply, void *user)
{
    SniClickTicket *ticket = user;
    int slot = ticket->slot;
    if (slot >= 0 && slot < SNI_MAX_ITEMS) {
        SniItem *item = &items[slot];
        const char *error = reply ? dbus_message_get_error_name(reply) : nullptr;
        if (item->alive && item->gen == ticket->gen && item->menu[0] &&
                error && strcmp(error, DBUS_ERROR_UNKNOWN_METHOD) == 0) {
            if (getenv("GALAXY_SNI_DEBUG"))
                fprintf(stderr, GALAXY_NAME ": SNI Activate is unimplemented; "
                        "opening menu for %s\n", item->service);
            sni_open_menu(slot, ticket->px, ticket->py,
                          ticket->fallback_x, Button1, ticket->time);
        }
    }
    free(ticket);
}

static void sni_activate(SniItem *item, int slot, int px, int py,
                         int slot_x, int xembed_end, Time time)
{
    DBusMessage *call = dbus_message_new_method_call(
        item->service, item->path, SNI_INTERFACE, "Activate");
    if (!call)
        return;
    int32_t x = px - slot_x;
    int32_t y = py - (panel_height() - SNI_ICON_SIZE) / 2;
    if (!dbus_message_append_args(call, DBUS_TYPE_INT32, &x,
                                  DBUS_TYPE_INT32, &y, DBUS_TYPE_INVALID)) {
        dbus_message_unref(call);
        return;
    }

    SniClickTicket *ticket = nullptr;
    if (item->menu[0]) {
        ticket = xmalloc(sizeof *ticket);
        *ticket = (SniClickTicket){
            .slot = slot,
            .gen = item->gen,
            .px = px,
            .py = py,
            .fallback_x = tray_sni_zone_x() + (slot_x - xembed_end),
            .time = time,
        };
    }
    if (!sni_request(call, SNI_CALL_TIMEOUT, ticket ? sni_activate_done : nullptr,
                     ticket))
        free(ticket);
    dbus_message_unref(call);
}

/*
 * The armed half of a click: the press stores what to do, the release
 * does it.  <px, py> are the release's window-relative coordinates on
 * the tray host; the item must still be under them (a drag onto another
 * slot or off the tray disarms instead).
 */
static struct {
    int      px, py;             /* the press position on the host     */
    int      xembed_end;         /* the SNI zone start at press time   */
    unsigned button;
    Time     time;
    bool     armed;
} s_click = { .armed = false };

/*
 * sni_button() — route a press on the tray host's SNI zone according to
 * the StatusNotifierItem click contract. Menu-only AppIndicators fall
 * back to their DBusMenu when Activate answers UnknownMethod.
 *
 * Buttons 1 and 3 do NOT act on the press: the press ARMS the action
 * and sni_release() runs it when the button comes up (see the click
 * comment there — the activating-release race).  Wheel and middle
 * clicks still act immediately: they never open anything, so there is
 * no popover to race.
 */
void sni_button(int px, int py, int xembed_end, unsigned button, Time time)
{
    int slot_x = 0;
    SniItem *item = sni_at_tray_x(px, xembed_end, &slot_x);
    if (!item || !bus)
        return;
    item->hover_since = 0;             /* a click ends the tooltip dwell */

    if (button == Button4 || button == Button5) {
        DBusMessage *call = dbus_message_new_method_call(
            item->service, item->path, SNI_INTERFACE, "Scroll");
        if (call) {
            /* delta sign: the SNI spec leaves it undefined, but the
             * appindicator stack (libayatana-appindicator — what
             * pasystray and most SNI tray apps are built on) maps
             * NEGATIVE delta to "scroll up", matching the X11 content
             * convention (wheel up moves content up).  Verified live:
             * pasystray raises its sink volume on Scroll(-1).  Wheel
             * up must raise the volume, so Button4 sends -1. */
            sni_append_int32(call, button == Button4 ? -1 : 1);
            sni_append_string(call, "vertical");
            sni_send(call);
        }
        return;
    }
    if (button == Button2) {          /* middle: has no coordinates */
        sni_send(dbus_message_new_method_call(item->service, item->path,
                                              SNI_INTERFACE, "SecondaryActivate"));
        return;
    }
    if (button != Button1 && button != Button3)
        return;

    if (getenv("GALAXY_SNI_DEBUG"))
        fprintf(stderr, GALAXY_NAME ": SNI click px=%d py=%d slot=%td "
                "button=%u menu='%s' service='%s'\n", px, py, item - items,
                button, item->menu, item->service);

    /* arm: everything below runs on the release (sni_release) */
    s_click.px = px;
    s_click.py = py;
    s_click.xembed_end = xembed_end;
    s_click.button = button;
    s_click.time = time;
    s_click.armed = true;
}

/*
 * sni_release() — the other half of the click, and why it exists:
 * a physical click is press-hold-release, and the hold routinely
 * outlasts the native popover helper's startup (a warm GTK helper maps
 * its menu in ~150-400 ms — inside a 250 ms human click).  A menu that
 * maps while the initiating button is STILL DOWN grabs the pointer,
 * and the pending release lands on the fresh menu, which GTK treats
 * as drag-to-select: the popover flashes and is gone before the
 * finger is off the button — on real hardware the tray read as
 * "clicking the icon does nothing".  Synthesized test clicks (a press
 * with no release at all) can never show it.  Opening the menu on the
 * RELEASE means the button is already up when the helper starts, so
 * no pending release can ever dismiss its menu.
 */
void sni_release(int px, int py, unsigned button)
{
    if (!s_click.armed || button != s_click.button) {
        s_click.armed = false;             /* a stray or foreign release */
        return;
    }
    s_click.armed = false;
    if (!bus)
        return;
    int slot_x = 0;
    SniItem *item = sni_at_tray_x(px, s_click.xembed_end, &slot_x);
    if (!item)
        return;                    /* released over no SNI item */
    item->hover_since = 0;

    int slot = (int)(item - items);
    if (button == Button1) {
        if (item->menu[0] && item->item_is_menu) {
            int fallback_x = tray_sni_zone_x() + (slot_x - s_click.xembed_end);
            sni_open_menu(slot, s_click.px, s_click.py, fallback_x, button,
                           s_click.time);
            return;
        }
        sni_activate(item, slot, s_click.px, s_click.py, slot_x,
                     s_click.xembed_end, s_click.time);
        return;
    }
    if (item->menu[0] && button == Button3) {
        int fallback_x = tray_sni_zone_x() + (slot_x - s_click.xembed_end);
        sni_open_menu(slot, s_click.px, s_click.py, fallback_x, button,
                      s_click.time);
        return;
    }

    DBusMessage *call = dbus_message_new_method_call(
        item->service, item->path, SNI_INTERFACE,
        "ContextMenu");
    if (call) {
        int32_t x = px - slot_x;         /* item-relative, as the spec wants */
        int32_t y = py - (panel_height() - SNI_ICON_SIZE) / 2;
        sni_append_int32(call, x);
        sni_append_int32(call, y);
        sni_send(call);
    }
}

/*
 * sni_motion() — pointer moved over the tray host: start the tooltip
 * dwell timer on the icon under the pointer, if any.
 */
void sni_motion(int px, int xembed_end)
{
    SniItem *item = sni_at_tray_x(px, xembed_end, nullptr);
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
    s_click.armed = false;         /* pointer left the tray: no release
                                    * will arrive here to fire it */
    for (int i = 0; i < SNI_MAX_ITEMS; i++)
        items[i].hover_since = 0;
}

bool sni_item_menu(int slot, char *service, size_t service_size,
                   char *path, size_t path_size)
{
    if (slot < 0 || slot >= SNI_MAX_ITEMS)
        return false;
    SniItem *item = &items[slot];
    if (!item->alive || !item->service[0] || !item->menu[0])
        return false;
    snprintf(service, service_size, "%s", item->service);
    snprintf(path, path_size, "%s", item->menu);
    return true;
}