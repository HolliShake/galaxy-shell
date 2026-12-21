/*
 * bluetooth.c — the BlueZ applet (Applets/).
 *
 * Powered state + connected-device count from the system bus, the
 * same shape as network.c: a GetAll on org.bluez (powered) plus a
 * ListNames probe for connected devices through the ObjectManager
 * GetManagedObjects — simplified to the adapter's Powered boolean and
 * the count of GetManagedObjects objects whose
 * org.bluez.Device1.Connected is true.
 *
 * The chip shows "bt N" when N devices are connected, "bt" when the
 * adapter is on but nothing is paired-in-range, and hides entirely
 * when BlueZ is off the bus or the adapter is powered down.
 * Click opens blueman-manager (a Wayland GTK app) or the Settings
 * app as the fallback.  [applets] bluetooth = false hides it.
 */
#include "applets.h"
#include <dbus/dbus.h>

#define BLUEZ_DEST "org.bluez"
#define BLUEZ_PATH "/org/bluez/hci0"
#define BLUEZ_IFACE "org.bluez.Adapter1"

typedef struct {
    bool powered;
    int  connected;
    bool refreshed;
} Bt;
static Bt bt;
static bool s_tick_pending;

static void bluetooth_refresh(void);
static void bluetooth_poll(void);

/* One GetAll round on the system bus (network.c's shape). */
static bool bz_getall(const char *path, const char *iface,
                       bool (*eat)(const char *key, double v, bool b))
{
    DBusConnection *bus = sbus_connection();
    if (!bus)
        return false;
    DBusMessage *call = dbus_message_new_method_call(
        BLUEZ_DEST, path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!call)
        return false;
    dbus_message_append_args(call, DBUS_TYPE_STRING, &iface,
                             DBUS_TYPE_INVALID);
    DBusPendingCall *pending = nullptr;
    bool any = false;
    if (dbus_connection_send_with_reply(bus, call, &pending, 1500) &&
            pending) {
        dbus_pending_call_block(pending);
        DBusMessage *reply = dbus_pending_call_steal_reply(pending);
        if (reply &&
                dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_ERROR) {
            DBusMessageIter array, entry;
            if (dbus_message_iter_init(reply, &array) &&
                    dbus_message_iter_get_arg_type(&array) ==
                        DBUS_TYPE_ARRAY) {
                dbus_message_iter_recurse(&array, &entry);
                while (dbus_message_iter_get_arg_type(&entry) ==
                       DBUS_TYPE_DICT_ENTRY) {
                    DBusMessageIter fields;
                    dbus_message_iter_recurse(&entry, &fields);
                    const char *key = nullptr;
                    if (dbus_message_iter_get_arg_type(&fields) ==
                            DBUS_TYPE_STRING)
                        dbus_message_iter_get_basic(&fields, &key);
                    if (key && dbus_message_iter_next(&fields)) {
                        DBusMessageIter variant;
                        dbus_message_iter_recurse(&fields, &variant);
                        int t = dbus_message_iter_get_arg_type(&variant);
                        double v = 0.0;
                        dbus_bool_t b = FALSE;
                        bool got = false;
                        if (t == DBUS_TYPE_BOOLEAN) {
                            dbus_message_iter_get_basic(&variant, &b);
                            got = true;
                        } else if (t == DBUS_TYPE_UINT32 ||
                                   t == DBUS_TYPE_INT32 ||
                                   t == DBUS_TYPE_BYTE) {
                            dbus_uint32_t u;
                            dbus_message_iter_get_basic(&variant, &u);
                            v = (double)u;
                            got = true;
                        }
                        if (got && eat(key, v, b))
                            any = true;
                    }
                    dbus_message_iter_next(&entry);
                }
            }
        }
        if (reply)
            dbus_message_unref(reply);
        dbus_pending_call_unref(pending);
    }
    dbus_message_unref(call);
    return any;
}

static bool eat_adapter(const char *key, double v, bool b)
{
    (void)v;
    if (strcmp(key, "Powered") == 0) {
        bt.powered = b;
        return true;
    }
    return false;
}

/* Connected count: walk GetManagedObjects, count Device1.Connected.
 * One call, iterated the same way the SNI menu parser walks its
 * arrays.  Absent ObjectManager (very old BlueZ) leaves the count 0. */
static void count_connected(void)
{
    DBusConnection *bus = sbus_connection();
    if (!bus)
        return;
    DBusMessage *call = dbus_message_new_method_call(
        BLUEZ_DEST, "/", "org.freedesktop.DBus.ObjectManager",
        "GetManagedObjects");
    if (!call)
        return;
    DBusPendingCall *pending = nullptr;
    if (dbus_connection_send_with_reply(bus, call, &pending, 1500) &&
            pending) {
        dbus_pending_call_block(pending);
        DBusMessage *reply = dbus_pending_call_steal_reply(pending);
        if (reply &&
                dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_ERROR) {
            /* reply is a{oa{sa{sv}}} — the outer dict keyed by path */
            DBusMessageIter objects;
            if (dbus_message_iter_init(reply, &objects) &&
                    dbus_message_iter_get_arg_type(&objects) ==
                        DBUS_TYPE_ARRAY) {
                DBusMessageIter obj;
                dbus_message_iter_recurse(&objects, &obj);
                while (dbus_message_iter_get_arg_type(&obj) ==
                        DBUS_TYPE_DICT_ENTRY) {
                    DBusMessageIter ifaces;
                    dbus_message_iter_recurse(&obj, &ifaces);
                    /* skip the path string */
                    dbus_message_iter_next(&ifaces);
                    if (dbus_message_iter_get_arg_type(&ifaces) ==
                            DBUS_TYPE_ARRAY) {
                        DBusMessageIter iface_entry;
                        dbus_message_iter_recurse(&ifaces, &iface_entry);
                        while (dbus_message_iter_get_arg_type(
                                   &iface_entry) == DBUS_TYPE_DICT_ENTRY) {
                            DBusMessageIter pair;
                            dbus_message_iter_recurse(&iface_entry, &pair);
                            const char *iname = nullptr;
                            if (dbus_message_iter_get_arg_type(&pair) ==
                                    DBUS_TYPE_STRING)
                                dbus_message_iter_get_basic(&pair, &iname);
                            if (iname && strcmp(iname, "org.bluez.Device1") == 0 &&
                                    dbus_message_iter_next(&pair)) {
                                /* the props dict */
                                DBusMessageIter props;
                                dbus_message_iter_recurse(&pair, &props);
                                while (dbus_message_iter_get_arg_type(
                                           &props) == DBUS_TYPE_DICT_ENTRY) {
                                    DBusMessageIter kv;
                                    dbus_message_iter_recurse(&props, &kv);
                                    const char *pk = nullptr;
                                    if (dbus_message_iter_get_arg_type(&kv) ==
                                            DBUS_TYPE_STRING)
                                        dbus_message_iter_get_basic(&kv, &pk);
                                    if (pk && strcmp(pk, "Connected") == 0 &&
                                            dbus_message_iter_next(&kv)) {
                                        DBusMessageIter pv;
                                        dbus_message_iter_recurse(&kv, &pv);
                                        if (dbus_message_iter_get_arg_type(&pv) ==
                                                DBUS_TYPE_BOOLEAN) {
                                            dbus_bool_t conn = FALSE;
                                            dbus_message_iter_get_basic(&pv, &conn);
                                            if (conn)
                                                bt.connected++;
                                        }
                                    }
                                    dbus_message_iter_next(&props);
                                }
                            }
                            dbus_message_iter_next(&iface_entry);
                        }
                    }
                    dbus_message_iter_next(&obj);
                }
            }
        }
        if (reply)
            dbus_message_unref(reply);
        dbus_pending_call_unref(pending);
    }
    dbus_message_unref(call);
}

static void bluetooth_refresh(void)
{
    if (!sbus_connected())
        return;
    bt.connected = 0;
    if (!bz_getall(BLUEZ_PATH, BLUEZ_IFACE, eat_adapter)) {
        bt.refreshed = false;       /* BlueZ absent or adapter missing */
        return;
    }
    if (bt.powered)
        count_connected();
    bt.refreshed = true;
    panel_applet_touch("bluetooth");
    panel_update();     /* only ever called from the tick, never width */
}

/* --- applet hooks -------------------------------------------------- */

static int measure(char *label, size_t n)
{
    if (!bt.refreshed || !bt.powered)
        return 0;                   /* hidden: bus off or adapter off  */
    if (bt.connected > 0)
        snprintf(label, n, "bt %d", bt.connected);
    else
        snprintf(label, n, "bt");
    int text_width = gfont_text_width(gfont_get(FONT_CLOCK), label);
    if (applet_status_powerline())
        return 2 * applet_status_pad() + 22 + 4 + text_width;
    return applet_status_pad() + 22 + 4 + text_width + 4;
}

int applet_bluetooth_width(void)
{
    if (!cfg_bool("applets.bluetooth", true))
        return 0;
    bluetooth_poll();               /* throttled; reads cache below  */
    char label[24];
    return measure(label, sizeof label);
}

/*
 * bluetooth_poll() — width-hook half: at most one blocking round per
 * 5 s; bluetooth_tick() (the panel tick) runs it off the layout path.
 */
static void bluetooth_poll(void)
{
    static unsigned long last_ms;
    unsigned long now = now_ms();
    if (last_ms && now - last_ms < 5000)
        return;
    last_ms = now;
    s_tick_pending = true;
}

void bluetooth_tick(void)
{
    if (!s_tick_pending)
        return;
    s_tick_pending = false;
    bluetooth_refresh();
}

int applet_bluetooth_draw(Window w, int x)
{
    if (!cfg_bool("applets.bluetooth", true))
        return x;
    if (!bt.refreshed || !bt.powered)
        return x;

    char label[24];
    int width = measure(label, sizeof label);
    int H = panel_height();
    int y = (H - 13) / 2;
    PalId accent = bt.connected ? PAL_SECONDARY : PAL_TEXT_DIM;
    GFont *font = gfont_get(FONT_CLOCK);
    int text_width = gfont_text_width(font, label);

    /* the BlueZ glyph: a "b" built from a round-rect bowl + stem */
    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, accent, true, true);
        int content_x = x + (width - 22 - 4 - text_width) / 2;
        gdraw_round_rect(w, applet_status_dark(), applet_status_dark(),
                         content_x + 2, y + 2, 8, 9, 3);
        gdraw_round_rect(w, applet_status_dark(), applet_status_dark(),
                         content_x + 9, y + 2, 2, 10, 1);
        gdraw_text(w, font, content_x + 22 + 4,
                   applet_status_baseline(font, 0, H), label,
                   applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, accent);
        gdraw_round_rect(w, theme_color(PAL_TEXT), theme_color(PAL_TEXT),
                         x + 10, y + 2, 8, 9, 3);
        gdraw_round_rect(w, theme_color(PAL_TEXT), theme_color(PAL_TEXT),
                         x + 17, y + 2, 2, 10, 1);
        gdraw_text(w, font, x + 30, H / 2 + 4, label, theme_color(PAL_TEXT));
    }

    panel_region_add(x, width, 0);
    return x + width;
}

/* Click: the Bluetooth device manager (Wayland GTK apps). */
void applet_bluetooth_click(void)
{
    spawn("command -v blueman-manager >/dev/null 2>&1 && "
          "exec blueman-manager || exec galaxy-settings");
}
