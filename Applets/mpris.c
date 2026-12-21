/*
 * mpris.c — the MPRIS media applet (Applets/).
 *
 * Session-bus media control: one row of ▶/⏸/⏭ glyph buttons for the
 * "most interesting" player (the highest PlaybackStatus-priority one
 * that answers), plus a truncated title.  Clicking the glyphs sends
 * PlayPause / Next / Previous over the session bus; no keys, no
 * subprocesses.
 *
 * Player discovery is ListNames filtered to org.mpris.MediaPlayer2.*
 * — one blocking round per refresh, throttled to every 5 s (the same
 * cadence the notification daemon uses for its history scan).
 * [applets] mpris = false hides it.
 */
#include "applets.h"
#include <dbus/dbus.h>

typedef struct {
    char name[64];             /* "firefox", "vlc", ... (basename)     */
    char bus[128];             /* full org.mpris.MediaPlayer2.<name>   */
    char title[96];
    bool playing;
    bool refreshed;
    bool tick_pending;         /* the panel tick owes us a refresh    */
} Mpris;
static Mpris mpris;
static bool s_tick_pending;

static void mpris_poll(void);

#define MPRIS_PREFIX "org.mpris.MediaPlayer2."

/* --- session-bus helpers ------------------------------------------- */

static DBusConnection *session_bus(void)
{
    /* notifications.c owns the long-lived session connection; a
     * short-lived one per refresh is fine for a 5 s cadence and
     * avoids entangling the two dispatchers. */
    static DBusConnection *bus;
    if (!bus) {
        DBusError err;
        dbus_error_init(&err);
        bus = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
        if (dbus_error_is_set(&err)) {
            dbus_error_free(&err);
            return nullptr;
        }
    }
    return bus;
}

/* One method call, blocking, bounded. */
static DBusMessage *mpris_call(const char *dest, const char *path,
                               const char *iface, const char *method,
                               int timeout_ms)
{
    DBusConnection *bus = session_bus();
    if (!bus)
        return nullptr;
    DBusMessage *call = dbus_message_new_method_call(dest, path, iface,
                                                     method);
    if (!call)
        return nullptr;
    DBusPendingCall *pending = nullptr;
    DBusMessage *reply = nullptr;
    if (dbus_connection_send_with_reply(bus, call, &pending,
                                        timeout_ms) && pending) {
        dbus_pending_call_block(pending);
        reply = dbus_pending_call_steal_reply(pending);
        dbus_pending_call_unref(pending);
    }
    dbus_message_unref(call);
    return reply;
}

static bool eat_player(const char *key, DBusMessageIter *variant, void *ud)
{
    Mpris *m = ud;
    int t = dbus_message_iter_get_arg_type(variant);
    if (strcmp(key, "PlaybackStatus") == 0 && t == DBUS_TYPE_STRING) {
        const char *s = nullptr;
        dbus_message_iter_get_basic(variant, &s);
        m->playing = s && strcmp(s, "Playing") == 0;
        return true;
    }
    if ((strcmp(key, "xesam:title") == 0) && t == DBUS_TYPE_STRING) {
        const char *s = nullptr;
        dbus_message_iter_get_basic(variant, &s);
        snprintf(m->title, sizeof m->title, "%.90s", s ? s : "");
        return true;
    }
    return false;
}

/* Generic GetAll walk (network.c's shape, session-bus flavor). */
static bool getall_walk(DBusConnection *bus, const char *dest,
                        const char *path, const char *iface,
                        bool (*eat)(const char *, DBusMessageIter *, void *),
                        void *ud)
{
    DBusMessage *call = dbus_message_new_method_call(
        dest, path, "org.freedesktop.DBus.Properties", "GetAll");
    if (!call)
        return false;
    dbus_message_append_args(call, DBUS_TYPE_STRING, &iface,
                             DBUS_TYPE_INVALID);
    DBusPendingCall *pending = nullptr;
    bool any = false;
    if (dbus_connection_send_with_reply(bus, call, &pending, 800) &&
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
                        if (eat(key, &variant, ud))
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

/* --- refresh -------------------------------------------------------- */

/*
 * mpris_refresh() — the blocking half.  Only ever called from
 * mpris_tick() (the once-per-second panel tick), NEVER from a width
 * hook: panel_update -> applet_mpris_width -> mpris_refresh ->
 * panel_update is unbounded recursion (found the hard way — the
 * Pango stack died in gfont_text_width).
 */
void mpris_refresh(void)
{
    DBusConnection *bus = session_bus();
    if (!bus)
        return;

    /* ListNames -> first org.mpris.MediaPlayer2.* (playing ones first:
     * we simply take the first that reports a Playing status; a single
     * player desktop is the norm, multi-player picks the one that
     * answers with a title). */
    DBusMessage *reply = mpris_call("org.freedesktop.DBus",
                                    "/org/freedesktop/DBus",
                                    "org.freedesktop.DBus", "ListNames", 500);
    if (!reply)
        return;
    mpris.refreshed = false;
    mpris.title[0] = '\0';
    mpris.playing = false;

    char candidates[8][128];
    int n_candidates = 0;
    DBusMessageIter array;
    if (dbus_message_iter_init(reply, &array) &&
            dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_ARRAY) {
        DBusMessageIter name;
        dbus_message_iter_recurse(&array, &name);
        while (dbus_message_iter_get_arg_type(&name) == DBUS_TYPE_STRING &&
               n_candidates < 8) {
            const char *s = nullptr;
            dbus_message_iter_get_basic(&name, &s);
            if (s && strncmp(s, MPRIS_PREFIX, sizeof MPRIS_PREFIX - 1) == 0 &&
                    strlen(s) < sizeof candidates[0] - 1)
                snprintf(candidates[n_candidates++], sizeof candidates[0],
                         "%s", s);
            dbus_message_iter_next(&name);
        }
    }
    dbus_message_unref(reply);

    for (int i = 0; i < n_candidates && !mpris.refreshed; i++) {
        char player[192];
        snprintf(player, sizeof player, "/org/mpris/MediaPlayer2");
        if (getall_walk(bus, candidates[i], player,
                        "org.mpris.MediaPlayer2.Player", eat_player, &mpris) ||
                getall_walk(bus, candidates[i], player,
                            "org.mpris.MediaPlayer2.Player", eat_player,
                            &mpris)) {
            /* only claim a player when it gave us a title */
            if (mpris.title[0]) {
                snprintf(mpris.bus, sizeof mpris.bus, "%.120s", candidates[i]);
                const char *base = candidates[i] + sizeof MPRIS_PREFIX - 1;
                snprintf(mpris.name, sizeof mpris.name, "%.55s", base);
                mpris.refreshed = true;
            } else {
                mpris.title[0] = '\0';   /* try the next candidate */
            }
        }
    }
    panel_applet_touch("mpris");
    panel_update();
}

/* --- the transport buttons ---------------------------------------- */

static void player_method(const char *method)
{
    if (!mpris.refreshed)
        return;
    DBusConnection *bus = session_bus();
    if (!bus)
        return;
    DBusMessage *call = dbus_message_new_method_call(
        mpris.bus, "/org/mpris/MediaPlayer2",
        "org.mpris.MediaPlayer2.Player", method);
    if (!call)
        return;
    dbus_connection_send(bus, call, nullptr);
    dbus_message_unref(call);
    /* the next refresh re-reads the state (5 s) — also nudge it now */
    mpris.playing = !mpris.playing;     /* optimistic flip for the glyph */
    panel_update();
    mpris_refresh();
}

/* --- applet hooks -------------------------------------------------- */

static int measure(char *label, size_t n)
{
    if (!mpris.refreshed)
        return 0;
    snprintf(label, n, "%.70s", mpris.title);
    if (!label[0])
        return 0;                    /* a player with no title: skip   */
    int text_width = gfont_text_width(gfont_get(FONT_CLOCK), label);
    int buttons = 3 * 18;             /* prev, play/pause, next        */
    if (applet_status_powerline())
        return 2 * applet_status_pad() + buttons + 4 + text_width;
    return applet_status_pad() + buttons + 4 + text_width + 4;
}

int applet_mpris_width(void)
{
    if (!cfg_bool("applets.mpris", true))
        return 0;
    mpris_poll();                   /* throttled; reads cache below  */
    char label[104];
    return measure(label, sizeof label);
}

/*
 * mpris_poll() — called from the width hook: schedules at most one
 * refresh per 5 s; mpris_tick() (panel tick) runs the blocking D-Bus
 * round off the layout path and repaints once.
 */
static void mpris_poll(void)
{
    if (!cfg_bool("applets.mpris", true))
        return;
    static unsigned long last_ms;
    unsigned long interval = 5000;
    unsigned long now = now_ms();
    if (last_ms && now - last_ms < interval)
        return;
    last_ms = now;
    s_tick_pending = true;
}

void mpris_tick(void)
{
    if (!s_tick_pending)
        return;
    s_tick_pending = false;
    mpris_refresh();
}

int applet_mpris_draw(Window w, int x)
{
    if (!cfg_bool("applets.mpris", true))
        return x;
    if (!mpris.refreshed || !mpris.title[0])
        return x;

    char label[104];
    int width = measure(label, sizeof label);
    int H = panel_height();
    int y = (H - 13) / 2;
    PalId accent = mpris.playing ? PAL_PRIMARY : PAL_TEXT_DIM;
    GFont *font = gfont_get(FONT_CLOCK);

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, accent, true, true);
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, accent);
    }

    /* glyph row: ◀ ◀◀ | ▶/▮▮ | ▶▶ ▶ — geometric, font-independent */
    int bx = x + (applet_status_powerline()
                      ? 2 * applet_status_pad() : applet_status_pad());
    int by = y + 2;
    GalaxyColor ink = applet_status_powerline()
        ? applet_status_dark() : theme_color(PAL_TEXT);
    /* prev: two left triangles */
    for (int i = 0; i < 2; i++)
        gdraw_polygon(w, (GalaxyPoint[]){
            { bx + i * 5 + 4, by }, { bx + i * 5, by + 5 },
            { bx + i * 5 + 4, by + 10 } }, 3, ink);
    /* play/pause: triangle or two bars */
    if (mpris.playing)
        gdraw_polygon(w, (GalaxyPoint[]){
            { bx + 16, by }, { bx + 10, by + 5 }, { bx + 16, by + 10 } }, 3, ink);
    else {
        gdraw_round_rect(w, ink, ink, bx + 11, by, 2, 10, 1);
        gdraw_round_rect(w, ink, ink, bx + 15, by, 2, 10, 1);
    }
    /* next: two right triangles */
    for (int i = 0; i < 2; i++)
        gdraw_polygon(w, (GalaxyPoint[]){
            { bx + 22 + i * 5, by }, { bx + 26 + i * 5, by + 5 },
            { bx + 22 + i * 5, by + 10 } }, 3, ink);

    gdraw_text(w, font,
               bx + 3 * 18 + 4,
               applet_status_powerline()
                   ? applet_status_baseline(font, 0, H) : H / 2 + 4,
               label,
               applet_status_powerline() ? applet_status_dark()
                                         : theme_color(PAL_TEXT));

    panel_region_add(x, width, 0);
    return x + width;
}

/* Click zones are not subdivided per-glyph yet: any click on the chip
 * toggles play/pause (the most common action).  The wheel skips
 * tracks; a future round can split the hit rects. */
void applet_mpris_click(void)
{
    player_method("PlayPause");
}

void applet_mpris_wheel(int up)
{
    player_method(up ? "Next" : "Previous");
}
