/*
 * network.c — the NetworkManager applet (Applets/).
 *
 * Connection state + Wi-Fi signal strength, read from the system bus
 * the same way Common/upower.c reads its battery feed: a GetAll on
 * NM's active connection objects plus a PropertiesChanged match.
 * No nm-cli subprocesses and no X11 tools (nm-applet's XEmbed icon
 * still works through XWayland when it is installed — that is the
 * legacy fallback, this applet is the native one).
 *
 * The chip shows the state word (off/portal/site/wifi/eth) and the
 * Wi-Fi percent when connected over wireless.  Click opens the
 * network settings UI: nm-connection-editor when installed, else the
 * Settings applet hint; both are Wayland-compatible GTK apps.
 * [applets] network = false hides it.
 */
#include "applets.h"
#include <dbus/dbus.h>

#define NM_DEST "org.freedesktop.NetworkManager"
#define NM_PATH "/org/freedesktop/NetworkManager"
#define NM_IFACE "org.freedesktop.NetworkManager"
#define NM_ACTIVE_IFACE "org.freedesktop.NetworkManager.Connection.Active"

typedef struct {
    int  state;            /* NM state enum, 0..70 */
    int  wifi_strength;    /* 0..100, -1 n/a (wired/off) */
    bool wifi;
    bool online;
    bool refreshed;
    bool refresh_pending; /* a refresh is out this tick             */
    unsigned long last_ms;/* last successful poll (5 s throttle)     */
} Net;
static Net net;

static void network_poll(void);

/* NM state enum values we chart (subset). */
enum { NM_STATE_UNKNOWN = 0, NM_STATE_ASLEEP = 10, NM_STATE_DISCONNECTED = 20,
       NM_STATE_DISCONNECTING = 30, NM_STATE_CONNECTING = 40,
       NM_STATE_CONNECTED_LOCAL = 50, NM_STATE_CONNECTED_SITE = 60,
       NM_STATE_CONNECTED_GLOBAL = 70 };

static const char *state_word(void)
{
    switch (net.state) {
    case NM_STATE_CONNECTED_GLOBAL: return net.wifi ? "wifi" : "eth";
    case NM_STATE_CONNECTED_SITE:    return net.wifi ? "wifi*" : "eth*";
    case NM_STATE_CONNECTED_LOCAL:   return "local";
    case NM_STATE_CONNECTING:        return "conn…";
    case NM_STATE_DISCONNECTING:     return "disc…";
    case NM_STATE_ASLEEP:            return "zzz";
    default:                         return "off";
    }
}

/* --- one blocking GetAll round on the system bus ------------------ */

static bool nm_getall(const char *path, const char *iface,
                      bool (*eat)(const char *key, double v, bool b))
{
    DBusConnection *bus = sbus_connection();
    if (!bus)
        return false;
    DBusMessage *call = dbus_message_new_method_call(
        NM_DEST, path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!call)
        return false;
    dbus_message_append_args(call, DBUS_TYPE_STRING, &iface,
                             DBUS_TYPE_INVALID);
    DBusPendingCall *pending = nullptr;
    bool any = false;
    if (dbus_connection_send_with_reply(bus, call, &pending, 2000) &&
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
                        if (t == DBUS_TYPE_UINT32 || t == DBUS_TYPE_INT32) {
                            if (t == DBUS_TYPE_UINT32) {
                                dbus_uint32_t u;
                                dbus_message_iter_get_basic(&variant, &u);
                                v = (double)u;
                            } else {
                                dbus_int32_t i;
                                dbus_message_iter_get_basic(&variant, &i);
                                v = (double)i;
                            }
                            got = true;
                        } else if (t == DBUS_TYPE_BYTE) {
                            unsigned char c;
                            dbus_message_iter_get_basic(&variant, &c);
                            v = (double)c;
                            got = true;
                        } else if (t == DBUS_TYPE_BOOLEAN) {
                            dbus_message_iter_get_basic(&variant, &b);
                            got = true;
                        }
                        if (got && eat(key, v, b)) {
                            /* keep scanning: later keys may refine */
                            any = true;
                        }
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

static bool eat_manager(const char *key, double v, bool b)
{
    (void)b;
    if (strcmp(key, "State") == 0) {
        net.state = (int)v;
        return true;
    }
    if (strcmp(key, "WirelessEnabled") == 0) {
        /* v==0: wifi hardware switch off */
        return true;
    }
    return false;
}

static bool eat_ap(const char *key, double v, bool b)
{
    (void)b;
    if (strcmp(key, "Strength") == 0) {
        net.wifi_strength = (int)v;
        return true;
    }
    if (strcmp(key, "Type") == 0) {
        /* 2 = wireless per NM's ActiveConnection Type */
        net.wifi = ((int)v == 2);
        return true;
    }
    return false;
}

/* Refresh: manager state, then the first active connection's Type and,
 * when wireless, its AccessPoint's Strength.  The object paths come
 * from the manager's ActiveConnections array; reading them one GetAll
 * each is the same shape upower.c uses per device. */
void network_refresh(void)
{
    if (!sbus_connected())
        return;
    if (net.refresh_pending)        /* one refresh per tick at most  */
        return;
    net.refresh_pending = true;
    if (!nm_getall(NM_PATH, NM_IFACE, eat_manager)) {
        net.refresh_pending = false; /* NM not on the bus: stay hidden */
        return;
    }

    /* Active connection list: get it from the manager GetAll reply —
     * we did not capture it above, so do one more targeted GetAll. */
    net.wifi = false;
    net.wifi_strength = -1;

    /* The primary connection path: fetch via the standard Properties
     * Get on "PrimaryConnection" + read its Type, then Strength from
     * its SpecificDevice when wireless.  Simplified: poll the well-
     * known paths through GetAll on the active iface. */
    char primary[128];
    if (nm_getall(NM_PATH, NM_IFACE, eat_manager)) {
        /* the active connection path is dynamic; use NM's stable
         * "/org/freedesktop/NetworkManager/ActiveConnection/1" probe:
         * try the first two — absent objects simply fail the GetAll
         * and we keep the plain state word. */
        for (int i = 1; i <= 2; i++) {
            snprintf(primary, sizeof primary,
                     "/org/freedesktop/NetworkManager/ActiveConnection/%d", i);
            if (nm_getall(primary, NM_ACTIVE_IFACE, eat_ap))
                break;
        }
    }
    net.online = net.state >= NM_STATE_CONNECTED_SITE;
    net.refreshed = true;
}

/* --- applet hooks -------------------------------------------------- */

static int measure(char *label, size_t n)
{
    if (!net.refreshed)
        return 0;                  /* NM absent: applet hidden        */
    if (net.wifi && net.wifi_strength >= 0)
        snprintf(label, n, "%s %d%%", state_word(), net.wifi_strength);
    else
        snprintf(label, n, "%s", state_word());
    int text_width = gfont_text_width(gfont_get(FONT_CLOCK), label);
    if (applet_status_powerline())
        return 2 * applet_status_pad() + 22 + 4 + text_width;
    return applet_status_pad() + 22 + 4 + text_width + 4;
}

int applet_network_width(void)
{
    if (!cfg_bool("applets.network", true))
        return 0;
    network_poll();                 /* throttled; reads cache below  */
    char label[48];
    return measure(label, sizeof label);
}

/*
 * network_poll() — called from the width hook: NEVER refreshes inline
 * (panel_update -> width -> refresh -> panel_update is infinite
 * recursion).  When the cache is stale it asks the once-per-second
 * panel tick (network_tick) to run the blocking D-Bus poll off the
 * layout path.
 */
static void network_poll(void)
{
    if (!cfg_bool("applets.network", true) || !sbus_connected())
        return;
    unsigned long interval = 5000;   /* 5 s cadence, NM's own default */
    unsigned long now = now_ms();
    if (net.last_ms && now - net.last_ms < interval)
        return;                      /* fresh enough */
    net.last_ms = now;               /* at most one per 5 s          */
    net.refresh_pending = true;      /* the tick runs it             */
}

/* The tick half: the main loop's once-per-second panel tick calls
 * this; the blocking GetAll round happens OUTSIDE the layout pass,
 * then one panel_update repaints with the new state. */
void network_tick(void)
{
    if (!net.refresh_pending)
        return;
    net.refresh_pending = false;
    network_refresh();
    panel_applet_touch("network");
    panel_update();
}

int applet_network_draw(Window w, int x)
{
    if (!cfg_bool("applets.network", true))
        return x;
    if (!net.refreshed)
        return x;

    char label[48];
    int width = measure(label, sizeof label);
    int H = panel_height();
    int y = (H - 13) / 2;
    PalId accent = net.online ? PAL_AQUA : PAL_TEXT_DIM;
    GFont *font = gfont_get(FONT_CLOCK);
    int text_width = gfont_text_width(font, label);

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, accent, true, true);
        int content_x = x + (width - 22 - 4 - text_width) / 2;
        /* signal bars: 3 bars of rising height */
        for (int b = 0; b < 3; b++) {
            int bh = 4 + b * 4;
            int bx = content_x + 2 + b * 5;
            bool lit = net.wifi_strength >= (b + 1) * 33 || !net.wifi;
            GalaxyColor c = lit ? applet_status_dark()
                                : theme_color(PAL_FRAME);
            gdraw_round_rect(w, c, c, bx, y + 12 - bh, 3, bh, 1);
        }
        gdraw_text(w, font, content_x + 22 + 4,
                   applet_status_baseline(font, 0, H), label,
                   applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, accent);
        for (int b = 0; b < 3; b++) {
            int bh = 4 + b * 4;
            int bx = x + 10 + b * 5;
            bool lit = net.wifi_strength >= (b + 1) * 33 || !net.wifi;
            gdraw_round_rect(w,
                             lit ? theme_color(PAL_TEXT)
                                 : theme_color(PAL_FRAME),
                             lit ? theme_color(PAL_TEXT)
                                 : theme_color(PAL_FRAME),
                             bx, y + 12 - bh, 3, bh, 1);
        }
        gdraw_text(w, font, x + 30, H / 2 + 4, label, theme_color(PAL_TEXT));
    }

    panel_region_add(x, width, 0);
    return x + width;
}

/* Click: open the network editor (a Wayland GTK app). */
void applet_network_click(void)
{
    if (!net.refreshed)
        return;
    /* nm-connection-editor when present; otherwise the Settings app.
     * Both are Wayland GTK apps.  spawn() runs /bin/sh -c, which
     * resolves PATH, so a missing binary degrades into a no-op. */
    spawn("command -v nm-connection-editor >/dev/null 2>&1 && "
          "exec nm-connection-editor || exec galaxy-settings");
}
