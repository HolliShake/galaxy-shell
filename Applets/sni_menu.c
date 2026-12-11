/*
 * sni_menu.c — the DBusMenu popup of a StatusNotifierItem (Applets/).
 *
 * Tray applications built on libdbusmenu / libappindicator (pasystray,
 * nm-applet, Chromium, …) do not draw their menus: they publish a
 * com.canonical.dbusmenu object and expect the tray host to render it.
 * Such items have no Activate or ContextMenu method, so GalaxyShell
 * shows this popup for them on left and right click.  (Calling the
 * missing method was the old crash: the error reply came back as a
 * null message and was unreferenced — see sni.c.)
 *
 * Protocol (com.canonical.dbusmenu):
 *   - AboutToShow(parent) is asked for every page before its layout.
 *     The answer only says whether a layout update is about to follow;
 *     some clients only build a submenu after being asked, so it is
 *     always requested.  Its failure changes nothing: the layout is
 *     requested next either way.
 *   - GetLayout(parent, 1, []) returns (u revision, v(ia{sv}av)): the
 *     parent's node, whose children are the rows of that page.  Each row
 *     is {int32 id, a{sv} properties, av children}; the properties read
 *     here are label, enabled, visible, type ("separator"),
 *     children-display ("submenu"), icon-name, toggle-type and
 *     toggle-state.
 *   - Event(id, "clicked", int32 0, time) activates a row; "opened" and
 *     "closed" tell a client which of its submenu pages are on screen.
 *   - LayoutUpdated, ItemsPropertiesUpdated and ItemPropertyChanged
 *     while open all take one path: the page is fetched again from
 *     scratch, and the rows on screen stay until the new ones land.
 *
 * The window is created once and resized for each page; it follows the
 * session menu's popup pattern (Cairo canvas, rounded frame, an active
 * pointer grab that turns any outside press into dismissal).  It acts on
 * presses only: the release of the click that opened it is still on its
 * way when the grab starts and must not reach a row.  Every call goes
 * through the SNI host's request registry (sni_request), so nothing
 * blocks and a client that never answers simply leaves the popup closed.
 *
 * One request is out at a time (s_request); it is cancelled on close,
 * and its done callback ignores the null reply that the cancellation
 * delivers because s_open is already false by then.
 */
#include "applets.h"
#include <dbus/dbus.h>

#define MENU_INTERFACE  "com.canonical.dbusmenu"
#define MENU_ROW_H       26      /* one row, separator rows included    */
#define MENU_PAD_X       12
#define MENU_PAD_Y       6
#define MENU_MIN_W      140
#define MENU_MAX_W      340
#define MENU_MARGIN       4      /* keep the frame off the screen edge */
#define MENU_DEPTH        8      /* submenu levels, cycle guard        */
#define MENU_MAX_ROWS   200
#define MENU_CALL_TIMEOUT 1000  /* ms per DBusMenu round trip          */
#define MENU_SCROLL_STEP  3     /* rows per wheel notch               */

typedef struct {
    int id;
    char label[128];              /* mnemonic marker stripped           */
    char icon[96];                /* icon-name property                 */
    cairo_surface_t *image;       /* that icon, owned                   */
    char toggle_type[12];         /* "checkmark" / "radio"              */
    int toggle_state;             /* -1 = not a toggle item             */
    bool enabled;
    bool separator;
    bool submenu;
} MenuRow;

static GWindow s_win;             /* the popup (ARGB glass)             */
static bool s_mapped;
static bool s_open;               /* on screen, or loading its first page */
static bool s_loading;            /* a DBusMenu request is out          */
static bool s_dirty;               /* the client signalled a change      */
static SniRequest *s_request;
static char s_service[128];       /* the item behind the menu           */
static char s_path[192];
static int s_slot;
static int s_anchor_x, s_anchor_w;
static int s_w, s_h;              /* current page size                  */
static int s_stack[MENU_DEPTH + 1]; /* parents shown, the root is 0      */
static int s_depth;
static MenuRow *s_rows;           /* the page on screen                 */
static int s_nrows, s_rows_cap;
static int s_hover;               /* page row under the pointer, -1 = none */
static int s_scroll;              /* first page row on screen           */

/* ------------------------------------------------------------------ */
/* Message builders (iterator API only)                               */
/* ------------------------------------------------------------------ */

/* Event(id, eventId, int32 0, time) — fire and forget, no reply wanted. */
static void menu_event(int id, const char *event, Time time)
{
    if (!sni_bus())
        return;
    DBusMessage *call = dbus_message_new_method_call(s_service, s_path,
                                                     MENU_INTERFACE, "Event");
    if (!call)
        return;
    DBusMessageIter iter, variant;
    dbus_int32_t item = id;
    dbus_int32_t zero = 0;
    dbus_uint32_t stamp = (dbus_uint32_t)time;
    dbus_message_iter_init_append(call, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_INT32, &item);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &event);
    if (dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT,
                                        DBUS_TYPE_INT32_AS_STRING, &variant)) {
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_INT32, &zero);
        dbus_message_iter_close_container(&iter, &variant);
    }
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &stamp);
    dbus_message_set_no_reply(call, TRUE);
    dbus_connection_send(sni_bus(), call, nullptr);
    dbus_message_unref(call);
}

/* GetLayout(parent, 1, []) — one page of rows, every property. */
static DBusMessage *menu_layout_call(int parent)
{
    DBusMessage *call = dbus_message_new_method_call(s_service, s_path,
                                                     MENU_INTERFACE, "GetLayout");
    if (!call)
        return nullptr;
    DBusMessageIter iter, names;
    dbus_int32_t item = parent;
    dbus_int32_t depth = 1;
    dbus_message_iter_init_append(call, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_INT32, &item);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_INT32, &depth);
    if (dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY,
                                         DBUS_TYPE_STRING_AS_STRING, &names))
        dbus_message_iter_close_container(&iter, &names);
    return call;
}

/* AboutToShow(parent) — asked before every page fetch. */
static DBusMessage *menu_about_call(int parent)
{
    DBusMessage *call = dbus_message_new_method_call(s_service, s_path,
                                                     MENU_INTERFACE, "AboutToShow");
    if (!call)
        return nullptr;
    DBusMessageIter iter;
    dbus_int32_t item = parent;
    dbus_message_iter_init_append(call, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_INT32, &item);
    return call;
}

/* ------------------------------------------------------------------ */
/* Layout parsing                                                      */
/* ------------------------------------------------------------------ */

/*
 * row_property() — the value iterator of property <name> in a dict-entry
 * array.  The array is walked on a copy, so the caller's iterator stays on
 * the array for the next lookup (properties come in any order; one lookup
 * that ran past "label" used to hide every property behind it).
 */
static bool row_property(DBusMessageIter *props, const char *name,
                         DBusMessageIter *out)
{
    DBusMessageIter it = *props;
    for (; dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_DICT_ENTRY;
            dbus_message_iter_next(&it)) {
        DBusMessageIter entry, value;
        const char *key = nullptr;
        dbus_message_iter_recurse(&it, &entry);
        if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING)
            continue;
        dbus_message_iter_get_basic(&entry, &key);
        if (!dbus_message_iter_next(&entry) ||
                dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT)
            continue;
        dbus_message_iter_recurse(&entry, &value);
        if (key && strcmp(key, name) == 0) {
            *out = value;
            return true;
        }
    }
    return false;
}

/* Copy a string property into <out>, dropping the mnemonic "_" marker. */
static void row_string(const char *name, DBusMessageIter *props,
                       char *out, size_t size)
{
    DBusMessageIter value;
    if (!row_property(props, name, &value) ||
            dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_STRING)
        return;
    const char *s = nullptr;
    dbus_message_iter_get_basic(&value, &s);
    if (!s)
        return;
    /* "_" marks the mnemonic, "__" is a literal underscore */
    size_t n = 0;
    for (const char *p = s; *p && n + 1 < size; p++) {
        if (*p == '_') {
            if (p[1] == '_')
                p++;
            continue;
        }
        out[n++] = *p;
    }
    out[n] = '\0';
}

static bool row_bool(DBusMessageIter *props, const char *name, bool fallback)
{
    DBusMessageIter value;
    dbus_bool_t flag = fallback ? TRUE : FALSE;
    if (row_property(props, name, &value) &&
            dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_BOOLEAN)
        dbus_message_iter_get_basic(&value, &flag);
    return flag != FALSE;          /* dbus_bool_t is int sized */
}

/*
 * menu_add_row() — one child of the page: a variant wrapping the
 * (ia{sv}av) struct.  Rows a client marks invisible, and placeholder
 * rows with nothing in them, are skipped.
 */
static void menu_add_row(DBusMessageIter *node)
{
    if (s_nrows >= MENU_MAX_ROWS)
        return;
    DBusMessageIter s, props, value;
    dbus_message_iter_recurse(node, &s);
    if (dbus_message_iter_get_arg_type(&s) == DBUS_TYPE_STRUCT) {
        /* a recursed variant is on its container, not on the first
         * field of the struct inside it */
        DBusMessageIter outer = s;
        dbus_message_iter_recurse(&outer, &s);
    }
    if (dbus_message_iter_get_arg_type(&s) != DBUS_TYPE_INT32)
        return;
    dbus_int32_t id = 0;
    dbus_message_iter_get_basic(&s, &id);
    if (!dbus_message_iter_next(&s))
        return;

    MenuRow row = { .id = id, .enabled = true, .toggle_state = -1 };
    dbus_message_iter_recurse(&s, &props);        /* the a{sv}          */
    row_string("label", &props, row.label, sizeof row.label);
    row_string("icon-name", &props, row.icon, sizeof row.icon);
    row_string("toggle-type", &props, row.toggle_type, sizeof row.toggle_type);
    row.enabled = row_bool(&props, "enabled", true);
    if (!row_bool(&props, "visible", true))
        return;                       /* the client hid this row        */
    if (row_property(&props, "type", &value) &&
            dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING) {
        const char *type = nullptr;
        dbus_message_iter_get_basic(&value, &type);
        row.separator = type && strcmp(type, "separator") == 0;
    }
    if (row_property(&props, "children-display", &value) &&
            dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING) {
        const char *display = nullptr;
        dbus_message_iter_get_basic(&value, &display);
        row.submenu = display && strcmp(display, "submenu") == 0;
    }
    if (row_property(&props, "toggle-state", &value) &&
            dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_INT32) {
        dbus_int32_t state = -1;
        dbus_message_iter_get_basic(&value, &state);
        row.toggle_state = state;
    }
    if (!row.separator && !row.label[0] && !row.icon[0] && !row.toggle_type[0])
        return;                       /* a node with nothing to show     */

    if (row.icon[0])
        row.image = icon_surface(row.icon, 16);
    if (s_nrows == s_rows_cap) {
        s_rows_cap = s_rows_cap ? s_rows_cap * 2 : 16;
        s_rows = xrealloc(s_rows, (size_t)s_rows_cap * sizeof *s_rows);
    }
    s_rows[s_nrows++] = row;
}

static void menu_rows_free(void)
{
    for (int i = 0; i < s_nrows; i++)
        if (s_rows[i].image)
            cairo_surface_destroy(s_rows[i].image);
    free(s_rows);
    s_rows = nullptr;
    s_nrows = s_rows_cap = 0;
}

/* Page rows: the page's own plus the "Back" row of a sub page. */
static int menu_page_rows(void)
{
    return s_nrows + (s_depth > 0 ? 1 : 0);
}

static int menu_rows_per_page(void)
{
    return (s_h - 2 * MENU_PAD_Y) / MENU_ROW_H;
}

static int menu_max_scroll(void)
{
    int scroll = menu_page_rows() - menu_rows_per_page();
    return scroll > 0 ? scroll : 0;
}

/* The page row under window coordinates <x, y>, -1 when off the list. */
static int menu_row_at(int x, int y)
{
    if (x < 0 || x >= s_w || y < MENU_PAD_Y)
        return -1;
    int row = (y - MENU_PAD_Y) / MENU_ROW_H + s_scroll;
    if (row >= menu_page_rows() || row - s_scroll >= menu_rows_per_page())
        return -1;
    return row;
}

/* ------------------------------------------------------------------ */
/* Geometry and painting                                               */
/* ------------------------------------------------------------------ */

/*
 * menu_place() — size the popup for the page and put it under its tray
 * icon, right edge to right edge; clamped to the screen.  A page too
 * tall for the screen gets as many whole rows as fit; the wheel scrolls
 * the rest (see sni_menu_button).
 */
static void menu_place(void)
{
    GFont *font = gfont_get(FONT_OSD_BODY);
    s_w = MENU_MIN_W;
    for (int i = 0; i < s_nrows; i++) {
        if (s_rows[i].separator || !s_rows[i].label[0])
            continue;
        int need = 2 * MENU_PAD_X + gfont_text_width(font, s_rows[i].label) + 34;
        if (need > s_w)
            s_w = need;
    }
    if (s_w > MENU_MAX_W)
        s_w = MENU_MAX_W;
    if (s_w > sw - 2 * MENU_MARGIN)
        s_w = sw - 2 * MENU_MARGIN;
    if (s_w < MENU_MIN_W)
        s_w = MENU_MIN_W;

    int h = 2 * MENU_PAD_Y + menu_page_rows() * MENU_ROW_H;
    s_h = h;
    int y = panel_height() + 4;
    int max_h = sh - y - MENU_MARGIN;
    if (max_h < 2 * MENU_PAD_Y + MENU_ROW_H)
        max_h = 2 * MENU_PAD_Y + MENU_ROW_H;
    if (s_h > max_h)             /* whole rows only */
        s_h = max_h - (max_h - 2 * MENU_PAD_Y) % MENU_ROW_H;
    if (s_scroll > menu_max_scroll())
        s_scroll = menu_max_scroll();

    int x = s_anchor_x + s_anchor_w - s_w;
    if (x + s_w > sw - MENU_MARGIN)
        x = sw - s_w - MENU_MARGIN;
    if (x < MENU_MARGIN)
        x = MENU_MARGIN;
    if (y + s_h > sh - MENU_MARGIN)
        y = sh - s_h - MENU_MARGIN;
    if (y < MENU_MARGIN)
        y = MENU_MARGIN;

    backend_surface_configure(s_win, x, y, s_w, s_h);
    gdraw_resize(s_win, s_w, s_h);
}

static void menu_paint(void)
{
    if (!s_mapped || !s_win)
        return;
    gdraw_clear(s_win);
    gdraw_round_rect(s_win, theme_color(PAL_FRAME_BG), theme_color(PAL_FRAME),
                     0, 0, s_w, s_h, 12);
    GFont *font = gfont_get(FONT_OSD_BODY);
    int baseline = MENU_PAD_Y +
            (MENU_ROW_H - gfont_height(font)) / 2 + gfont_ascent(font);
    GalaxyColor text = theme_color(PAL_TEXT);
    GalaxyColor dim = theme_color(PAL_TEXT_DIM);

    if (s_depth > 0 && s_scroll == 0) {     /* the way back up one level */
        if (s_hover == 0)
            gdraw_round_rect(s_win, theme_color_alpha(PAL_PRIMARY, 0x38),
                             (GalaxyColor){0}, 4, MENU_PAD_Y, s_w - 8, MENU_ROW_H, 7);
        gdraw_text(s_win, font, MENU_PAD_X, baseline, "Back", text);
    }
    for (int i = s_nrows - 1; i >= 0; i--) {   /* back to front, overlays win */
        MenuRow *row = &s_rows[i];
        int page_row = i + (s_depth > 0 ? 1 : 0);
        if (page_row < s_scroll)
            continue;
        int y = MENU_PAD_Y + (page_row - s_scroll) * MENU_ROW_H;
        if (y + MENU_ROW_H > s_h - MENU_PAD_Y)
            break;
        if (row->separator) {            /* gdraw_round_rect draws nothing  */
            gdraw_fill(s_win, theme_color(PAL_FRAME),   /* under 2 px      */
                       MENU_PAD_X, y + MENU_ROW_H / 2, s_w - 2 * MENU_PAD_X, 1);
            continue;
        }
        int x = MENU_PAD_X;
        if (s_hover == page_row && row->enabled)
            gdraw_round_rect(s_win, theme_color_alpha(PAL_PRIMARY, 0x38),
                             (GalaxyColor){0}, 4, y, s_w - 8, MENU_ROW_H, 7);
        if (row->toggle_type[0]) {           /* a check / radio box        */
            gdraw_round_rect(s_win,
                             row->toggle_state > 0 ? theme_color(PAL_PRIMARY)
                                                    : gcolor(0, 0, 0, 0),
                             theme_color_alpha(PAL_TEXT_DIM, 0xff),
                             x, y + (MENU_ROW_H - 11) / 2, 11, 11, 3);
            x += 20;
        } else if (row->image) {
            gdraw_blit_surface(s_win, row->image, x, y + (MENU_ROW_H - 16) / 2, 16);
            x += 22;
        }
        if (row->label[0])
            gdraw_text_ellipsis(s_win, font, x, y + baseline, s_w - x - MENU_PAD_X - 12,
                                row->label, row->enabled ? text : dim);
        if (row->submenu)
            gdraw_text(s_win, font, s_w - MENU_PAD_X - 10, y + baseline,
                       (const char *)u8"›", dim);
    }
    gdraw_flush(s_win);
}

/*
 * menu_show() — map the page that was just loaded: place, paint, map,
 * raise and grab the pointer.  Without the grab the popup is withdrawn
 * again rather than left dangling.
 */
static void menu_show(void)
{
    if (!s_win) {
        GalaxySurfaceDesc desc = surface_desc(0, 0, MENU_MIN_W, MENU_ROW_H,
                                               GEM_EXPOSE | GEM_PRESS | GEM_MOTION,
                                               true, true);
        s_win = backend_surface_create(&desc);
        if (!s_win) {
            sni_menu_close();
            return;
        }
    }
    menu_place();
    s_mapped = true;
    menu_paint();
    backend_surface_map(s_win);
    backend_surface_raise(s_win);
    if (!backend->grab_pointer(s_win, GEM_PRESS | GEM_RELEASE | GEM_MOTION)) {
        backend_surface_unmap(s_win);
        s_mapped = false;
        fprintf(stderr, GALAXY_NAME ": tray menu pointer grab failed\n");
        sni_menu_close();
    }
}

/* ------------------------------------------------------------------ */
/* DBusMenu round trips                                                */
/* ------------------------------------------------------------------ */

/*
 * menu_layout_done() — GetLayout answered: replace the page with the
 * rows it carried.  While loading (nothing on screen yet) an answer
 * that never came, or carried no rows, leaves the popup closed; while a
 * page is on screen the old rows stay.  The new page is built aside and
 * swapped in, so a malformed answer half way through changes nothing.
 */
static void menu_layout_done(DBusMessage *reply, void *user)
{
    (void)user;
    s_request = nullptr;
    if (!s_open)
        return;                       /* closed while we were waiting  */
    s_loading = false;

    /* The signature is (u(ia{sv}av)): the revision is a uint32.  Some
     * StatusNotifier implementations sign it, so both are taken. */
    DBusMessageIter iter, node, children;
    int revision_type;
    if (!reply || dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN ||
            !dbus_message_iter_init(reply, &iter) ||
            ((revision_type = dbus_message_iter_get_arg_type(&iter)) != DBUS_TYPE_UINT32 &&
                    revision_type != DBUS_TYPE_INT32) ||
            !dbus_message_iter_next(&iter))
        goto keep_old;
    int wrapped = dbus_message_iter_get_arg_type(&iter);
    if (wrapped != DBUS_TYPE_STRUCT && wrapped != DBUS_TYPE_VARIANT)
        goto keep_old;                /* (ia{sv}av), bare or wrapped      */
    dbus_message_iter_recurse(&iter, &node);
    if (dbus_message_iter_get_arg_type(&node) == DBUS_TYPE_STRUCT) {
        /* a client wrapped the node in a variant.  libdbus puts a
         * recursed variant on its container, but a recursed struct on
         * the struct's first field. */
        DBusMessageIter outer = node;
        dbus_message_iter_recurse(&outer, &node);
    }
    if (dbus_message_iter_get_arg_type(&node) != DBUS_TYPE_INT32 ||   /* the node id */
            !dbus_message_iter_next(&node) || !dbus_message_iter_next(&node) ||
            dbus_message_iter_get_arg_type(&node) != DBUS_TYPE_ARRAY)
        goto keep_old;

    MenuRow *old_rows = s_rows;
    int old_nrows = s_nrows, old_cap = s_rows_cap;
    s_rows = nullptr;
    s_nrows = s_rows_cap = 0;
    dbus_message_iter_recurse(&node, &children);
    for (; dbus_message_iter_get_arg_type(&children) == DBUS_TYPE_VARIANT;
            dbus_message_iter_next(&children))
        menu_add_row(&children);
    if (!s_nrows) {                   /* nothing came of it: keep the old */
        free(s_rows);
        s_rows = old_rows;
        s_nrows = old_nrows;
        s_rows_cap = old_cap;
        goto keep_old;
    }
    for (int i = 0; i < old_nrows; i++)
        if (old_rows[i].image)
            cairo_surface_destroy(old_rows[i].image);
    free(old_rows);

    s_scroll = 0;
    s_hover = -1;
    if (!s_mapped) {                  /* the page we were opened for   */
        menu_show();
        return;
    }
    menu_place();
    menu_paint();
    return;

keep_old:
    if (!s_mapped)
        sni_menu_close();
}

static void menu_about_done(DBusMessage *reply, void *user)
{
    (void)user;
    s_request = nullptr;
    if (!s_open)
        return;
    (void)reply;                     /* a refusal changes nothing      */
    s_loading = true;
    s_request = sni_request(menu_layout_call(s_stack[s_depth]), MENU_CALL_TIMEOUT,
                           menu_layout_done, nullptr);
    if (!s_request)
        s_loading = false;
    if (!s_request && !s_mapped)
        sni_menu_close();
}

/*
 * menu_load() — fetch the page of parent <s_stack[s_depth]>: the
 * AboutToShow round trip, then the layout.  A submenu page is told it is
 * on screen; the page left behind is told it is not (menu_go_back).
 */
static void menu_load(void)
{
    if (!sni_bus()) {
        sni_menu_close();
        return;
    }
    if (s_stack[s_depth])
        menu_event(s_stack[s_depth], "opened", CurrentTime);
    s_loading = true;
    s_request = sni_request(menu_about_call(s_stack[s_depth]), MENU_CALL_TIMEOUT,
                           menu_about_done, nullptr);
    if (!s_request) {
        s_loading = false;
        sni_menu_close();
    }
}

/* Leave the sub page: tell the client, drop a level, fetch the parent. */
static void menu_go_back(void)
{
    if (s_depth <= 0)
        return;
    menu_event(s_stack[s_depth], "closed", CurrentTime);
    s_stack[s_depth--] = 0;
    s_hover = -1;
    s_scroll = 0;
    menu_load();
}

/* ------------------------------------------------------------------ */
/* Public interface (Include/galaxy/galaxy.h)                          */
/* ------------------------------------------------------------------ */

void sni_menu_open(int slot, int anchor_x, int anchor_w)
{
    sni_menu_close();                /* only one menu at a time        */
    if (!sni_bus() ||
            !sni_item_menu(slot, s_service, sizeof s_service,
                           s_path, sizeof s_path) || !s_path[0])
        return;
    s_slot = slot;
    s_anchor_x = anchor_x;
    s_anchor_w = anchor_w;
    s_depth = 0;
    s_stack[0] = 0;
    s_open = true;
    menu_load();
}

void sni_menu_close(void)
{
    if (!s_open && !s_mapped)
        return;
    s_open = false;                  /* first: the cancellation below
                                      * delivers a null reply        */
    if (s_request)
        sni_request_cancel(s_request);
    s_request = nullptr;
    for (int i = s_depth; i > 0; i--) /* no page of ours is on screen */
        menu_event(s_stack[i], "closed", CurrentTime);
    s_depth = 0;
    if (s_mapped) {
        backend->ungrab_pointer();
        backend_surface_unmap(s_win);
        s_mapped = false;
    }
    s_loading = false;
    s_dirty = false;
    s_hover = -1;
}

bool sni_menu_is_open(void)
{
    return s_open;
}

bool sni_menu_is_window(GWindow window)
{
    return s_win != None && window == s_win;
}

/*
 * sni_menu_button() — the popup acts on presses only.  Any press
 * outside closes it; the wheel scrolls a page taller than the screen;
 * the first row of a sub page goes back up; a submenu row opens that
 * page; any other enabled row is sent to the client as "clicked" and
 * the menu closes.
 */
void sni_menu_button(const GalaxyPointerEvent *event, Time time)
{
    if (!s_mapped)
        return;
    bool wheel = event->button == GBUTTON_WHEEL_UP ||
            event->button == GBUTTON_WHEEL_DN;
    int row = menu_row_at(event->x, event->y);
    if (row < 0) {
        if (!wheel)
            sni_menu_close();        /* click anywhere else dismisses */
        return;
    }
    if (wheel) {
        int max = menu_max_scroll();
        if (!max)
            return;
        s_scroll += event->button == GBUTTON_WHEEL_UP ? -MENU_SCROLL_STEP
                                                     : MENU_SCROLL_STEP;
        if (s_scroll < 0)
            s_scroll = 0;
        if (s_scroll > max)
            s_scroll = max;
        s_hover = -1;
        menu_paint();
        return;
    }
    if (event->button != GBUTTON_LEFT)
        return;
    if (s_depth > 0 && row == 0) {   /* the "Back" row              */
        menu_go_back();
        return;
    }
    int index = row - (s_depth > 0 ? 1 : 0);
    if (index < 0 || index >= s_nrows)
        return;
    MenuRow *item = &s_rows[index];
    if (!item->enabled || item->separator)
        return;
    if (item->submenu) {
        if (s_depth >= MENU_DEPTH || s_stack[s_depth] == item->id)
            return;                  /* too deep, or a cycle         */
        s_stack[++s_depth] = item->id;
        s_hover = -1;
        s_scroll = 0;
        menu_load();
        return;
    }
    menu_event(item->id, "clicked", time);
    sni_menu_close();
}

void sni_menu_motion(const GalaxyPointerEvent *event)
{
    if (!s_mapped)
        return;
    int row = menu_row_at(event->x, event->y);
    if (row != s_hover) {
        s_hover = row;
        menu_paint();
    }
}

void sni_menu_expose(GWindow window)
{
    if (sni_menu_is_window(window))
        menu_paint();
}

/* The item behind the menu vanished or changed its menu path. */
void sni_menu_item_gone(int slot)
{
    if (s_open && slot == s_slot)
        sni_menu_close();
}

/* Any DBusMenu signal from the item: the page may be stale. */
void sni_menu_dispatch(DBusMessage *msg)
{
    if (!s_open)
        return;
    const char *path = dbus_message_get_path(msg);
    if (path && strcmp(path, s_path) == 0)
        s_dirty = true;
}

/*
 * sni_menu_tick() — once per main-loop pass: a page on screen whose
 * client signalled a change is fetched again, straight to GetLayout
 * (no AboutToShow, no "opened" echo: the page never left the screen).
 */
void sni_menu_tick(void)
{
    if (!s_open || !s_dirty || s_loading || !sni_bus())
        return;
    s_dirty = false;
    s_loading = true;
    s_request = sni_request(menu_layout_call(s_stack[s_depth]), MENU_CALL_TIMEOUT,
                           menu_layout_done, nullptr);
    if (!s_request)
        s_loading = false;
}

void sni_menu_shutdown(void)
{
    sni_menu_close();
    if (s_win) {
        gdraw_forget(s_win);
        backend_surface_destroy(s_win);
        s_win = None;
    }
    menu_rows_free();
}
