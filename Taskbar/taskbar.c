/*
 * taskbar.c — the floating dock (Taskbar/): a centered glass
 * shelf with a launcher button and one icon per app group.
 *
 * Icons magnify on hover and running windows show a small state dot.
 * Clicking focuses a window or minimizes/restores it with the compositor's
 * genie warp; the launcher button opens the shell app launcher.
 *
 * The bar is a repaint-the-whole-thing surface like the panel: it is
 * small, and partial redraws would cost more than they save.
 */
#include "galaxy/galaxy.h"
#include "galaxy/wayland_internal.h"
#include "galaxy/cairo_draw.h"
#include "galaxy/draw.h"
#include "../Icons/internal/icons.h"
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>

/* Dock geometry constants (px). */
#define TB_PAD           8
#define TB_GAP           8
#define TB_ICON_MIN     35
#define TB_ICON_MAX    100
#define TB_ICON_HOVER_DELTA 12
#define TB_ICON_DOT      4
#define TB_ICON_DOT_GAP  4
#define TB_ICON_VPAD     6
#define TB_BOTTOM_GAP   12
#define TB_CORNER_RADIUS 18
#define TB_MAX_CLIENTS 128
#define TB_MAX_PINS 32
#define TB_MAX_BUTTONS (TB_MAX_CLIENTS + TB_MAX_PINS + 1)
#define TB_PREVIEW_VISIBLE_MAX 5
#define TB_PREVIEW_THUMB_W 150
#define TB_PREVIEW_THUMB_H 84
#define TB_PREVIEW_GAP 8
#define TB_PREVIEW_PAD 8
#define TB_PREVIEW_LABEL_H 20
#define TB_PREVIEW_FOOTER_H 16
#define TB_PREVIEW_BOTTOM_GAP 8

/*
 * btn — the hit rectangles of dock items currently on screen, in dock
 * coordinates. Entry zero is the GalaxyShell launcher.
 */
static struct {
    Client *c;
    bool    launcher;
    bool    pinned;
    char    app_id[96];
    int     x, w;
    int     icon_size;
    bool    icon_checked;
    cairo_surface_t *desktop_icon;
    double  scale, target_scale;
    double  scale_vel;         /* the spring's velocity (anim_spring) */
    Client *members[TB_MAX_CLIENTS];
    int     member_count;
} s_btn[TB_MAX_BUTTONS];
static int s_btn_n = 0;
static int s_pointer_x;
static bool s_pointer_active;
static int s_hover_index = -1;
static Window s_hover_frame = None;

static Window tb_win = None;
static Window tb_preview_win = None;
static int tb_x, tb_y, tb_home_y, tb_w, tb_h;
static int tb_preview_x, tb_preview_y, tb_preview_w, tb_preview_h;
static int tb_gap = TB_GAP;
static double tb_slide;
static double tb_slide_vel;        /* the slide spring's velocity */
static unsigned long tb_last_tick, tb_force_visible_until;
static bool tb_hidden;
static cairo_surface_t *s_preview_images[TB_MAX_CLIENTS];
static Client *s_preview_clients[TB_MAX_CLIENTS];
static bool s_preview_retry[TB_MAX_CLIENTS];
static int s_preview_n;
static int s_preview_offset;
static char s_pins[TB_MAX_PINS][96];
static int s_pin_n;


/*
 * s_prev — a copy of the previous rebuild's buttons, taken before
 * taskbar_update() overwrites s_btn.  The client list is MRU-ordered,
 * so a plain walk reshuffles the dock on every focus change: a button
 * that trades places while the user aims at it delivers the click to
 * a different application — the classic "clicked the minimized
 * window's button and the wrong app came up".  taskbar_update()
 * therefore reuses the previous button and member order and appends
 * anything new, keeping the buttons where the user last saw them.
 *
 * The member pointers are only ever compared (never dereferenced), so
 * a client that unmanaged between rebuilds cannot crash the lookup.
 */
static struct {
    char    app_id[96];
    bool    launcher;
    bool    pinned;
    Client *members[TB_MAX_CLIENTS];
    int     member_count;
} s_prev[TB_MAX_BUTTONS];
static int s_prev_n = 0;

static void taskbar_preview_hide(void);

/* prev_button_for() — the previous button that represented <app_id>
 * (or the id-less solo client <solo>), or -1.  Pinned and unpinned
 * buttons are both searched: members keep their relative order when a
 * group moves between the pinned and the free area of the dock. */
static int taskbar_prev_button_for(const char *app_id, Client *solo)
{
    for (int p = 1; p < s_prev_n; p++) {
        if (s_prev[p].launcher)
            continue;
        if (app_id[0]) {
            if (s_prev[p].app_id[0] &&
                    strcmp(s_prev[p].app_id, app_id) == 0)
                return p;
        } else if (!s_prev[p].app_id[0] && s_prev[p].member_count == 1 &&
                   s_prev[p].members[0] == solo) {
            return p;
        }
    }
    return -1;
}

/*
 * taskbar_stable_members() — reorder <members>/<count> so windows the
 * previous rebuild already showed keep their slots (and with them
 * their place in the group preview and the click cycle); windows new
 * to the group append, in the order the MRU walk found them.  The
 * group is identified by its <app_id>, or — for an id-less group of
 * one — by the client itself.
 */
static void taskbar_stable_members(const char *app_id, Client *members[],
                                   int count)
{
    if (count < 2)
        return;
    int prev = taskbar_prev_button_for(app_id ? app_id : "", members[0]);
    if (prev < 0)
        return;                       /* nothing remembered for this group */
    Client *ordered[TB_MAX_CLIENTS];
    int n = 0;
    /* previous order first, oldest slot first */
    for (int m = 0; m < s_prev[prev].member_count && n < count; m++) {
        Client *old = s_prev[prev].members[m];
        for (int i = 0; i < count; i++)
            if (members[i] == old) {
                ordered[n++] = old;
                members[i] = nullptr;         /* taken */
                break;
            }
    }
    /* then the windows new to the group, in walk order */
    for (int i = 0; i < count; i++)
        if (members[i])
            ordered[n++] = members[i];
    for (int i = 0; i < n; i++)
        members[i] = ordered[i];
}

/*
 * taskbar_client_alive() — true while <client> is still on the managed
 * list.  The preview arrays keep raw Client pointers between dock
 * rebuilds, so anything that dereferences them checks this first.
 */
static bool taskbar_client_alive(const Client *client)
{
    if (!client)
        return false;
    for (Client *c = g_clients; c; c = c->next)
        if (c == client)
            return true;
    return false;
}

static bool taskbar_pin_path(char *out, int size)
{
    const char *home = getenv("XDG_CONFIG_HOME");
    if (home && *home == '/')
        return snprintf(out, (size_t)size,
                        "%s/galaxyshell/pinned-apps", home) < size;
    home = getenv("HOME");
    if (!home || !*home)
        return false;
    return snprintf(out, (size_t)size,
                    "%s/.config/galaxyshell/pinned-apps", home) < size;
}

static void taskbar_load_pins(void)
{
    char path[1024];
    if (!taskbar_pin_path(path, sizeof path))
        return;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[128];
    while (s_pin_n < TB_MAX_PINS && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!*line || !launcher_app_info(line, nullptr, 0))
            continue;
        bool duplicate = false;
        for (int i = 0; i < s_pin_n; i++)
            if (strcmp(s_pins[i], line) == 0)
                duplicate = true;
        if (!duplicate)
            snprintf(s_pins[s_pin_n++], sizeof s_pins[0], "%.95s", line);
    }
    fclose(f);
}

static bool taskbar_save_pins(void)
{
    char path[1024];
    if (!taskbar_pin_path(path, sizeof path))
        return false;
    char *slash = strrchr(path, '/');
    if (!slash)
        return false;
    *slash = '\0';
    if (mkdir(path, 0755) < 0 && errno != EEXIST)
        return false;
    *slash = '/';
    FILE *f = fopen(path, "w");
    if (!f)
        return false;
    for (int i = 0; i < s_pin_n; i++)
        fprintf(f, "%s\n", s_pins[i]);
    return fclose(f) == 0;
}

static void taskbar_toggle_pin(const char *id)
{
    if (!id || !*id || !launcher_app_info(id, nullptr, 0))
        return;
    for (int i = 0; i < s_pin_n; i++) {
        if (strcmp(s_pins[i], id) != 0)
            continue;
        memmove(&s_pins[i], &s_pins[i + 1],
                (size_t)(s_pin_n - i - 1) * sizeof s_pins[0]);
        s_pin_n--;
        if (!taskbar_save_pins())
            osd_message("Dock", "Could not save the pinned apps");
        taskbar_update();
        return;
    }
    if (s_pin_n >= TB_MAX_PINS) {
        osd_message("Dock", "The pinned app limit was reached");
        return;
    }
    snprintf(s_pins[s_pin_n++], sizeof s_pins[0], "%s", id);
    if (!taskbar_save_pins())
        osd_message("Dock", "Could not save the pinned apps");
    else {
        char name[96];
        if (launcher_app_info(id, name, sizeof name))
            osd_message("Dock", name);
    }
    taskbar_update();
}

static int taskbar_icon_size(void)
{
    static int size = 0;
    static unsigned gen = 0;
    if (!size || gen != config_generation()) {
        size = cfg_int("taskbar.icon_size", DEFAULT_CONFIG_TASKBAR_ICON_SIZE,
                       TB_ICON_MIN, TB_ICON_MAX);
        gen = config_generation();
    }
    return size;
}

static int taskbar_max_icon_size(void)
{
    int size = taskbar_icon_size() + TB_ICON_HOVER_DELTA;
    return size > TB_ICON_MAX ? TB_ICON_MAX : size;
}

static int taskbar_icon_area_height(void)
{
    return taskbar_max_icon_size() + TB_ICON_DOT_GAP + TB_ICON_DOT;
}

static void taskbar_update_targets(void)
{
    double max_scale = (double)taskbar_max_icon_size() / taskbar_icon_size();
    for (int i = 0; i < s_btn_n; i++) {
        if (!s_pointer_active) {
            s_btn[i].target_scale = 1.0;
            continue;
        }
        int center = s_btn[i].x + s_btn[i].w / 2;
        double distance = fabs((double)s_pointer_x - center);
        double spread = fmax(1.0, s_btn[i].w * 0.9);
        double influence = exp(-(distance * distance) /
                               (2.0 * spread * spread));
        s_btn[i].target_scale = 1.0 + (max_scale - 1.0) * influence;
    }
}

static bool taskbar_client_app_id(Client *c, char *id, int id_size)
{
    if (!c || !id || id_size < 1)
        return false;
    for (int i = 0; i < s_btn_n; i++) {
        if (s_btn[i].c == c && s_btn[i].app_id[0]) {
            snprintf(id, (size_t)id_size, "%s", s_btn[i].app_id);
            return true;
        }
    }
    if (launcher_app_id_for_client(c, id, id_size))
        return true;

    /* the Wayland identity: the xdg app_id, or the XWayland class */
    const char *app_id = c->gal ? galaxy_client_app_id(c->gal) : nullptr;
    if (!app_id && c->gal)
        app_id = galaxy_client_class(c->gal);
    if (!app_id || !*app_id)
        return false;
    int written = snprintf(id, (size_t)id_size, "wmclass:%s", app_id);
    if (written < 0 || written >= id_size)
        return false;
    for (char *p = id; *p; p++)
        *p = (char)tolower((unsigned char)*p);
    return true;
}

static void taskbar_button_add_member(int index, Client *c)
{
    if (!c || s_btn[index].member_count >= TB_MAX_CLIENTS)
        return;
    s_btn[index].members[s_btn[index].member_count++] = c;
}

static void taskbar_set_button(int index, Client *c, bool launcher,
                               const char *app_id, bool pinned, int x, int w)
{
    if (s_btn[index].c != c || s_btn[index].launcher != launcher ||
            s_btn[index].pinned != pinned ||
            strcmp(s_btn[index].app_id, app_id ? app_id : "") != 0 ||
            s_btn[index].scale <= 0.0) {
        s_btn[index].scale = 1.0;
        s_btn[index].target_scale = 1.0;
        s_btn[index].scale_vel = 0.0;   /* a new occupant starts at rest */
    }
    int icon_size = taskbar_max_icon_size();
    if (strcmp(s_btn[index].app_id, app_id ? app_id : "") != 0 ||
            s_btn[index].icon_size != icon_size) {
        if (s_btn[index].desktop_icon)
            cairo_surface_destroy(s_btn[index].desktop_icon);
        s_btn[index].desktop_icon = nullptr;
        s_btn[index].icon_checked = false;
        s_btn[index].icon_size = icon_size;
    }
    s_btn[index].c = c;
    s_btn[index].launcher = launcher;
    s_btn[index].pinned = pinned;
    s_btn[index].member_count = 0;
    snprintf(s_btn[index].app_id, sizeof s_btn[index].app_id,
             "%s", app_id ? app_id : "");
    if (!s_btn[index].icon_checked && s_btn[index].app_id[0]) {
        s_btn[index].desktop_icon =
            launcher_app_icon_surface(s_btn[index].app_id, icon_size);
        s_btn[index].icon_checked = true;
    }
    s_btn[index].x = x;
    s_btn[index].w = w;
}

/*
 * taskbar_height() — derive the dock extent from its largest icon,
 * indicator, vertical padding, and bottom clearance. The floating
 * intellihide dock does not reserve work area.
 */
int taskbar_height(void)
{
    return taskbar_icon_area_height() + 2 * TB_ICON_VPAD + TB_BOTTOM_GAP;
}

int taskbar_corner_radius(void)
{
    return TB_CORNER_RADIUS;
}

/*
 * taskbar_workarea_height() — how much of the screen's bottom edge the
 * dock keeps for itself. With [taskbar] reserve_area = true, the WM's
 * tiling, snapping and maximize geometry leave the strip free: windows
 * never cover the dock again ("tiling window
 * covers half of it").  With reserve_area = false the dock keeps the
 * old intellihide behaviour — it reserves nothing and slides out of
 * the way on overlap.
 */
int taskbar_workarea_height(void)
{
    if (!tb_win)
        return 0;
    if (!cfg_bool("taskbar.reserve_area", DEFAULT_CONFIG_TASKBAR_RESERVE_AREA))
        return 0;                       /* intellihide: no area reserved */
    return taskbar_height() + 4;        /* the strip plus a small gap   */
}

/*
 * taskbar_window() — the bar's window (None before taskbar_init).
 */
Window taskbar_window(void)
{
    return tb_win;
}

/*
 * taskbar_animating() — true while the dock's slide spring (or any
 * icon-magnify spring) is still in flight.  The main loop consults
 * this to keep repainting at the display frame rate during the
 * slide; without it the loop could stall in select() up to 200 ms
 * whenever the XMoveWindow's ConfigureNotify round trip had not
 * landed yet — the dock visibly stuttered mid-glide.
 */
bool taskbar_animating(void)
{
    if (!tb_win)
        return false;
    if (fabs(tb_slide) > 0.5 || fabs(tb_slide_vel) > 0.5)
        return true;
    for (int i = 0; i < s_btn_n; i++)
        if (fabs(s_btn[i].scale - s_btn[i].target_scale) > 0.003)
            return true;
    return false;
}

Window taskbar_preview_window(void)
{
    return tb_preview_win;
}

bool taskbar_geometry(int *x, int *y, int *w, int *h)
{
    if (!tb_win || tb_w < 1 || tb_h < 1)
        return false;
    if (x) *x = tb_x;
    if (y) *y = tb_y;
    if (w) *w = tb_w;
    if (h) *h = tb_h;
    return true;
}

/*
 * taskbar_init() — create and map the floating dock.
 *
 * Same recipe as the top panel: an override-redirect strip we paint
 * entirely ourselves — ARGB glass when the compositor runs, parent
 * visual otherwise — centered above the bottom screen edge.
 */
void taskbar_init(void)
{
    taskbar_load_pins();
    int H = taskbar_height() - TB_BOTTOM_GAP;
    GalaxySurfaceDesc desc = surface_desc((sw - 64) / 2,
                                          sh - taskbar_height(), 64, H,
                                          GEM_EXPOSE | GEM_PRESS |
                                          GEM_RELEASE | GEM_MOTION |
                                          GEM_LEAVE | GEM_ENTER,
                                          true, true);
    tb_win = backend_surface_create(&desc);
    taskbar_update();
    backend_surface_map(tb_win);
}

void taskbar_shutdown(void)
{
    taskbar_preview_hide();
    compositor_clear_glass(tb_win);   /* drop the dock's frost first */
    if (tb_preview_win) {
        backend_surface_destroy(tb_preview_win);
        tb_preview_win = None;
    }
    for (int i = 0; i < TB_MAX_BUTTONS; i++) {
        if (s_btn[i].desktop_icon)
            cairo_surface_destroy(s_btn[i].desktop_icon);
        s_btn[i].desktop_icon = nullptr;
    }
}

/*
 * load_client_icon() — decode the client's _NET_WM_ICON property into a
 * premultiplied Cairo image surface stored on the Client.  This is the
 * (b) step of client_icon()'s resolution below; the read-at-most-once
 * gate now lives there, so this may only be called through it.
 *
 * The property is a concatenation of [width, height, ARGB pixels...]
 * icons. Prefer the smallest image at least as large as the dock icon,
 * falling back to the largest available, then convert it to Cairo's
 * premultiplied BGRA layout. A missing property leaves the caller's
 * later fallbacks in play.
 */
static cairo_surface_t *load_client_icon(Client *c)
{
    /* the xdg-toplevel icon / XWayland _NET_WM_ICON, decoded by the
     * backend into a ready Cairo surface */
    cairo_surface_t *icon = c->gal
        ? galaxy_client_icon(c->gal, taskbar_max_icon_size()) : nullptr;
    if (!icon)
        return nullptr;                      /* no usable icon */
    int best_w = cairo_image_surface_get_width(icon);
    int best_h = cairo_image_surface_get_height(icon);
    if (best_w < 1 || best_h < 1) {
        cairo_surface_destroy(icon);
        return nullptr;
    }
    c->icon_surface = icon;
    c->icon_w = best_w;
    c->icon_h = best_h;
    return icon;
}

#if 0                          /* the X11 property walker, kept for reference
                              * until the xdg toplevel icon protocol carries
                              * multi-size icon lists everywhere */
static void __unused_load_client_icon_tail(Client *c)
{
    unsigned long pos = 0;
    int best_w = 0, best_h = 0, best_off = 0;
    int target = taskbar_max_icon_size();
    int best_edge = 0;
    unsigned long *d = nullptr;
    bool best_large_enough = false;
    while (pos + 2 < nitems) {               /* walk every icon in the list */
        /* Range-check as unsigned long before narrowing: the values come
         * from an untrusted client and a truncating cast could let a huge
         * value slip past the limits. */
        unsigned long uw = d[pos], uh = d[pos + 1];
        if (uw == 0 || uh == 0 || uw > 512 || uh > 512)
            break;                           /* malformed: stop */
        int w = (int)uw, h = (int)uh;
        if (pos + 2 + uw * uh > nitems)
            break;                           /* truncated: stop */
        int edge = w < h ? w : h;
        bool large_enough = edge >= target;
        if (!best_w || (large_enough && !best_large_enough) ||
                (large_enough == best_large_enough &&
                 (large_enough ? edge < best_edge : edge > best_edge))) {
            best_w = w; best_h = h; best_off = (int)(pos + 2);
            best_edge = edge;
            best_large_enough = large_enough;
        }
        pos += 2 + uw * uh;
    }
    if (best_w) {                            /* convert ARGB → BGRA */
        uint8_t *bgra = xmalloc((size_t)best_w * best_h * 4);
        for (int i = 0; i < best_w * best_h; i++) {
            unsigned long px = d[best_off + i];
            uint8_t a = (uint8_t)(px >> 24);
            /* the spec's pixels are straight alpha; pictures are
             * premultiplied — scale the channels on the way in.  The
             * ZPixmap byte order is [B, G, R, A] on LSB-first. */
            bgra[i * 4 + 0] = (uint8_t)((px & 0xff) * a / 255);
            bgra[i * 4 + 1] = (uint8_t)(((px >> 8) & 0xff) * a / 255);
            bgra[i * 4 + 2] = (uint8_t)(((px >> 16) & 0xff) * a / 255);
            bgra[i * 4 + 3] = a;
        }
        cairo_surface_t *surface = cairo_image_surface_create_for_data(
            bgra, CAIRO_FORMAT_ARGB32, best_w, best_h, best_w * 4);
        if (cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS &&
                cairo_surface_set_user_data(surface, &s_client_icon_data_key,
                                            bgra, free) == CAIRO_STATUS_SUCCESS) {
            c->icon_surface = surface;
            c->icon_w = best_w;
            c->icon_h = best_h;
        } else {
            cairo_surface_destroy(surface);
            free(bgra);
        }
    }
    XFree(data);
    return c->icon_surface;
}
#endif

/*
 * client_icon() — resolve a client's icon once, in the order the dock
 * and the window decorations must agree on:
 *
 *   (a) the desktop-entry themed icon through the launcher's app-id
 *       machinery (StartupWMClass / WM_CLASS matching against the
 *       scanned desktop entries) — the very source a dock button uses,
 *       so a frame's title-bar icon and its dock icon can never differ;
 *   (b) the client's own _NET_WM_ICON pixels (load_client_icon above);
 *   (c) a themed-icon lookup by the client's WM_CLASS, as-is and then
 *       lowercased, for clients that ship no icon property but whose
 *       class names an installed theme icon;
 *
 * only when all three fail does the caller fall back to the colored
 * letter tile. The result is cached on the Client and gated by
 * icon_loaded, so hot paths like frame_draw() decode at most once per
 * client; taskbar_icon_free() drops the cache and re-arms resolution
 * when a fresh _NET_WM_ICON arrives or the client unmanages.
 */
static cairo_surface_t *client_icon(Client *c)
{
    if (c->icon_loaded)
        return c->icon_surface;              /* resolved at most once */

    char id[96];
    if (launcher_app_id_for_client(c, id, sizeof id)) {
        cairo_surface_t *themed =
            launcher_app_icon_surface(id, taskbar_max_icon_size());
        if (themed) {
            c->icon_surface = themed;
            c->icon_w = cairo_image_surface_get_width(themed);
            c->icon_h = cairo_image_surface_get_height(themed);
        }
    }

    if (!c->icon_surface)
        load_client_icon(c);   /* (b): _NET_WM_ICON fills the fields */

    if (!c->icon_surface) {                /* (c): theme by app identity */
        const char *names[2] = {
            c->gal ? galaxy_client_class(c->gal) : nullptr,
            c->gal ? galaxy_client_app_id(c->gal) : nullptr,
        };
        for (int i = 0; i < 2 && !c->icon_surface; i++) {
            if (!names[i] || !*names[i])
                continue;
            c->icon_surface = icon_surface(names[i],
                                            taskbar_max_icon_size());
            if (!c->icon_surface) {  /* theme names are lowercase */
                char lower[96];
                if (snprintf(lower, sizeof lower, "%s", names[i]) > 0) {
                    for (char *p = lower; *p; p++)
                        *p = (char)tolower((unsigned char)*p);
                    c->icon_surface = icon_surface(lower,
                                                    taskbar_max_icon_size());
                }
            }
        }
    }

    c->icon_loaded = true;                 /* negative results cache too */
    return c->icon_surface;
}

static void paint_icon_surface(cairo_t *cr, cairo_surface_t *surface,
                               double x, double y, double size)
{
    if (!surface || size <= 0.0)
        return;
    int source_w = cairo_image_surface_get_width(surface);
    int source_h = cairo_image_surface_get_height(surface);
    if (source_w < 1 || source_h < 1)
        return;

    double scale = fmin(size / source_w, size / source_h);
    double width = source_w * scale;
    double height = source_h * scale;
    double dx = x + (size - width) / 2.0;
    double dy = y + (size - height) / 2.0;
    cairo_save(cr);
    galaxy_cairo_rounded_path(cr, x, y, size, size, size / 7.0);
    cairo_clip(cr);
    cairo_translate(cr, dx, dy);
    cairo_scale(cr, width / source_w, height / source_h);
    cairo_set_source_surface(cr, surface, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_restore(cr);
}

static void taskbar_fill_rounded(cairo_t *cr, GalaxyColor color,
                                 double x, double y, double width,
                                 double height, double radius);

static void taskbar_preview_clear(void)
{
    for (int i = 0; i < TB_MAX_CLIENTS; i++) {
        if (s_preview_images[i])
            cairo_surface_destroy(s_preview_images[i]);
        s_preview_images[i] = nullptr;
        s_preview_clients[i] = nullptr;
        s_preview_retry[i] = false;
    }
    s_preview_n = 0;
    s_preview_offset = 0;
}

static void taskbar_preview_hide(void)
{
    if (tb_preview_win)
        backend_surface_unmap(tb_preview_win);
    taskbar_preview_clear();
    tb_preview_w = tb_preview_h = 0;
}

static int taskbar_preview_capacity(void)
{
    int capacity = (sw - 24 - 2 * TB_PREVIEW_PAD + TB_PREVIEW_GAP) /
                   (TB_PREVIEW_THUMB_W + TB_PREVIEW_GAP);
    if (capacity > TB_PREVIEW_VISIBLE_MAX)
        capacity = TB_PREVIEW_VISIBLE_MAX;
    return capacity < 1 ? 1 : capacity;
}

static void taskbar_preview_paint(void)
{
    if (!tb_preview_win || s_preview_n < 1)
        return;
    gdraw_clear(tb_preview_win);
    gdraw_round_rect(tb_preview_win, theme_color_alpha(PAL_PANEL, 0xee),
                     theme_color_alpha(PAL_FRAME, 0x90),
                     0, 0, tb_preview_w, tb_preview_h, 12);

    cairo_t *cr = gdraw_context(tb_preview_win);
    if (!cr)
        return;
    GFont *font = gfont_get(FONT_LAUNCH_TINY);
    int visible = s_preview_n - s_preview_offset;
    int capacity = taskbar_preview_capacity();
    if (visible > capacity)
        visible = capacity;
    for (int i = 0; i < visible; i++) {
        int member = s_preview_offset + i;
        double x = TB_PREVIEW_PAD + i * (TB_PREVIEW_THUMB_W + TB_PREVIEW_GAP);
        taskbar_fill_rounded(cr, theme_color(PAL_BG), x, TB_PREVIEW_PAD,
                             TB_PREVIEW_THUMB_W, TB_PREVIEW_THUMB_H, 8);
        if (s_preview_images[member]) {
            int iw = cairo_image_surface_get_width(s_preview_images[member]);
            int ih = cairo_image_surface_get_height(s_preview_images[member]);
            if (iw > 0 && ih > 0) {
                double scale = fmin((double)TB_PREVIEW_THUMB_W / iw,
                                    (double)TB_PREVIEW_THUMB_H / ih);
                double dw = iw * scale, dh = ih * scale;
                double dx = x + (TB_PREVIEW_THUMB_W - dw) / 2.0;
                double dy = TB_PREVIEW_PAD + (TB_PREVIEW_THUMB_H - dh) / 2.0;
                cairo_save(cr);
                galaxy_cairo_rounded_path(cr, x, TB_PREVIEW_PAD,
                                          TB_PREVIEW_THUMB_W,
                                          TB_PREVIEW_THUMB_H, 8);
                cairo_clip(cr);
                cairo_translate(cr, dx, dy);
                cairo_scale(cr, scale, scale);
                cairo_set_source_surface(cr, s_preview_images[member], 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr),
                                         CAIRO_FILTER_BEST);
                cairo_paint(cr);
                cairo_restore(cr);
            }
        }
        /* The client may have unmanaged since the last dock rebuild. */
        Client *previewed = s_preview_clients[member];
        const char *label = taskbar_client_alive(previewed)
            ? previewed->name : "";
        gdraw_text_ellipsis(tb_preview_win, font, (int)x,
                            TB_PREVIEW_PAD + TB_PREVIEW_THUMB_H + 15,
                            TB_PREVIEW_THUMB_W, label,
                            theme_color(PAL_TEXT));
    }
    char status[48];
    snprintf(status, sizeof status, "Windows %d-%d of %d - scroll",
             s_preview_offset + 1, s_preview_offset + visible, s_preview_n);
    gdraw_text_ellipsis(tb_preview_win, font, TB_PREVIEW_PAD,
                        TB_PREVIEW_PAD + TB_PREVIEW_THUMB_H +
                            TB_PREVIEW_LABEL_H + 12,
                        tb_preview_w - 2 * TB_PREVIEW_PAD, status,
                        theme_color(PAL_TEXT_DIM));
    gdraw_flush(tb_preview_win);
}

static void taskbar_preview_show(int button)
{
    if (button < 1 || button >= s_btn_n ||
            s_btn[button].member_count < 1) {
        taskbar_preview_hide();
        return;
    }

    int capacity = taskbar_preview_capacity();
    int count = s_btn[button].member_count;
    if (count > TB_MAX_CLIENTS)
        count = TB_MAX_CLIENTS;

    bool same = count == s_preview_n;
    for (int i = 0; same && i < count; i++)
        same = s_preview_clients[i] == s_btn[button].members[i];
    if (!same) {
        taskbar_preview_clear();
        s_preview_n = count;
        for (int i = 0; i < count; i++) {
            s_preview_clients[i] = s_btn[button].members[i];
            s_preview_images[i] = compositor_client_preview(
                s_preview_clients[i], TB_PREVIEW_THUMB_W,
                TB_PREVIEW_THUMB_H);
            if (!s_preview_images[i]) {
                s_preview_retry[i] = true;
                cairo_surface_t *fallback =
                    client_icon(s_preview_clients[i]);
                if (!fallback)
                    fallback = s_btn[button].desktop_icon;
                if (fallback) {
                    s_preview_images[i] = cairo_surface_reference(fallback);
                }
            }
        }
    } else {
        for (int i = 0; i < count; i++) {
            if (!s_preview_retry[i])
                continue;
            cairo_surface_t *preview = compositor_client_preview(
                s_preview_clients[i], TB_PREVIEW_THUMB_W,
                TB_PREVIEW_THUMB_H);
            if (preview) {
                if (s_preview_images[i])
                    cairo_surface_destroy(s_preview_images[i]);
                s_preview_images[i] = preview;
                s_preview_retry[i] = false;
            }
        }
    }
    int max_offset = count - capacity;
    if (max_offset < 0)
        max_offset = 0;
    if (s_preview_offset > max_offset)
        s_preview_offset = max_offset;
    int visible = count - s_preview_offset;
    if (visible > capacity)
        visible = capacity;

    tb_preview_w = 2 * TB_PREVIEW_PAD +
                   visible * TB_PREVIEW_THUMB_W +
                   (visible - 1) * TB_PREVIEW_GAP;
    tb_preview_h = 2 * TB_PREVIEW_PAD + TB_PREVIEW_THUMB_H +
                   TB_PREVIEW_LABEL_H + TB_PREVIEW_FOOTER_H;
    tb_preview_x = tb_x + s_btn[button].x + s_btn[button].w / 2 -
                   tb_preview_w / 2;
    if (tb_preview_x < 12)
        tb_preview_x = 12;
    if (tb_preview_x + tb_preview_w > sw - 12)
        tb_preview_x = sw - 12 - tb_preview_w;
    tb_preview_y = tb_home_y - tb_preview_h - TB_PREVIEW_BOTTOM_GAP;
    if (tb_preview_y < panel_height() + 4)
        tb_preview_y = panel_height() + 4;

    if (!tb_preview_win) {
        GalaxySurfaceDesc desc = {
            .x = tb_preview_x,
            .y = tb_preview_y,
            .width = tb_preview_w,
            .height = tb_preview_h,
            .events = GEM_EXPOSE | GEM_PRESS | GEM_MOTION | GEM_LEAVE,
            .glass = true,
            .unmanaged = true,
        };
        tb_preview_win = backend_surface_create(&desc);
        if (!tb_preview_win) {
            taskbar_preview_clear();
            return;
        }
    } else {
        backend_surface_configure(tb_preview_win, tb_preview_x, tb_preview_y,
                                  tb_preview_w, tb_preview_h);
        gdraw_resize(tb_preview_win, tb_preview_w, tb_preview_h);
        galaxy_cairo_resize(tb_preview_win, tb_preview_w, tb_preview_h);
    }
    taskbar_preview_paint();
    backend_surface_map(tb_preview_win);
    backend_surface_raise(tb_preview_win);
}

static void taskbar_fill_rounded(cairo_t *cr, GalaxyColor color,
                                 double x, double y, double width,
                                 double height, double radius)
{
    if (color.a <= 0.0)
        return;
    galaxy_cairo_rounded_path(cr, x, y, width, height, radius);
    gdraw_source(cr, color);
    cairo_fill(cr);
}

static void taskbar_stroke_rounded(cairo_t *cr, GalaxyColor color,
                                  double x, double y, double width,
                                  double height, double radius,
                                  double line_width)
{
    if (color.a <= 0.0 || line_width <= 0.0)
        return;
    galaxy_cairo_rounded_path(cr, x + line_width / 2.0,
                              y + line_width / 2.0,
                              width - line_width, height - line_width,
                              radius - line_width / 2.0);
    gdraw_source(cr, color);
    cairo_set_line_width(cr, line_width);
    cairo_stroke(cr);
}

/*
 * taskbar_icon_draw() — draw a client's resolved icon in a rounded
 * clip, preserving its aspect ratio. Shared by the dock and the window
 * decorations (frames.c calls it for the title-bar icon at both
 * titlebar positions), so client_icon()'s desktop-entry →
 * _NET_WM_ICON → WM_CLASS theme resolution keeps every consumer in
 * agreement and caches the decode for repaints.
 */
bool taskbar_icon_draw(Window w, Client *c, int x, int y, int size)
{
    if (!c || size < 1)
        return false;
    cairo_surface_t *surface = client_icon(c);
    if (!surface || c->icon_w < 1 || c->icon_h < 1)
        return false;
    GalaxyCairo canvas;
    if (!galaxy_cairo_begin(&canvas, w))
        return false;
    paint_icon_surface(canvas.context, surface, x, y, size);
    galaxy_cairo_end(&canvas);
    return true;
}

/*
 * taskbar_icon_free() — drop the cached icon picture (called when the
 * client unmanages or a fresh _NET_WM_ICON arrives).
 */
void taskbar_icon_free(Client *c)
{
    if (c->icon_surface)
        cairo_surface_destroy(c->icon_surface);
    c->icon_surface = nullptr;
    c->icon_w = c->icon_h = 0;
    c->icon_loaded = false;                  /* may re-read later */
}

/*
 * draw_button() — paint a smoothly magnified launcher/app icon and its
 * fixed-position macOS-style running dot in one dock cell.
 */
static void draw_button(Window w, Client *c, bool launcher,
                        int bx, int cell, int dock_h, int index)
{
    double icon_size = taskbar_icon_size() * s_btn[index].scale;
    if (icon_size > TB_ICON_MAX)
        icon_size = TB_ICON_MAX;
    if (icon_size > cell)
        icon_size = cell;
    if (icon_size < 1)
        return;

    double center_x = bx + cell / 2.0;
    double ix = center_x - icon_size / 2.0;
    int max_icon_size = taskbar_max_icon_size();
    double max_icon_y = (dock_h - max_icon_size) / 2.0;
    double iy = max_icon_y + (max_icon_size - icon_size) / 2.0;
    cairo_t *cr = gdraw_context(w);
    if (!cr)
        return;

    if (launcher) {
        icon_launcher_draw(w, (int)ix, (int)iy,
                           (int)(icon_size + 0.5), (int)(icon_size / 4.0));
        return;
    }

    double radius = icon_size / 4.0;
    taskbar_fill_rounded(cr, theme_color(PAL_FRAME_BG),
                         ix, iy, icon_size, icon_size, radius);
    taskbar_stroke_rounded(cr, theme_color_alpha(PAL_FRAME, 0x60),
                           ix, iy, icon_size, icon_size, radius, 1.0);
    if (c)
        taskbar_fill_rounded(cr, theme_color(PAL_TEXT_DIM),
                             center_x - TB_ICON_DOT / 2.0,
                             max_icon_y + max_icon_size + TB_ICON_DOT_GAP,
                             TB_ICON_DOT, TB_ICON_DOT, TB_ICON_DOT / 2.0);

    double inset = fmax(3.0, icon_size / 8.0);
    double inner_size = fmax(1.0, icon_size - 2.0 * inset);
    cairo_surface_t *image = nullptr;
    if (s_btn[index].pinned)
        image = s_btn[index].desktop_icon;
    if (!image && c)
        image = client_icon(c);
    if (!image)
        image = s_btn[index].desktop_icon;
    bool drawn = image != nullptr;
    if (drawn)
        paint_icon_surface(cr, image, ix + inset, iy + inset, inner_size);
    if (!drawn) {
        taskbar_fill_rounded(cr, theme_icon_fallback((unsigned)index),
                             ix + inset, iy + inset,
                             inner_size, inner_size, inner_size / 4.0);
        taskbar_stroke_rounded(cr, gcolor(0, 0, 0, 0x30),
                               ix + inset, iy + inset,
                               inner_size, inner_size,
                               inner_size / 4.0, 1.0);
        char app_name[96] = "";
        if (!c)
            launcher_app_info(s_btn[index].app_id, app_name, sizeof app_name);
        const char *name = c ? c->name : app_name;
        while (*name == ' ')
            name++;
        char initial[] = {
            (char)toupper((unsigned char)(*name ? *name : '?')), '\0'
        };
        GFont *font = gfont_get(FONT_LAUNCH_BOLD);
        if (font) {
            int tx = (int)(ix + inset +
                           (inner_size - gfont_text_width(font, initial)) / 2.0);
            int ty = (int)(iy + inset + inner_size / 2.0);
            gdraw_text(w, font, tx, ty, initial, theme_color(PAL_BG));
        }
    }
    if (s_btn[index].member_count > 1) {
        char count[12];                 /* an int never overflows this */
        if (s_btn[index].member_count > 9)
            snprintf(count, sizeof count, "9+");
        else
            snprintf(count, sizeof count, "%d", s_btn[index].member_count);
        double badge_w = strlen(count) > 1 ? 20.0 : 15.0;
        double badge_h = 15.0;
        double badge_x = ix + icon_size - badge_w + 2.0;
        double badge_y = iy - 2.0;
        taskbar_fill_rounded(cr, theme_color(PAL_PRIMARY),
                             badge_x, badge_y, badge_w, badge_h, badge_h / 2.0);
        GFont *font = gfont_get(FONT_LAUNCH_TINY);
        if (font) {
            int text_w = gfont_text_width(font, count);
            gdraw_text(w, font, (int)(badge_x + (badge_w - text_w) / 2.0),
                       (int)(badge_y + 11.0), count,
                       theme_color(PAL_ON_PRIMARY));
        }
    }
}

/*
 * taskbar_update() — resize and repaint the floating dock, keeping its
 * fixed-size cells centered while hover magnification changes.
 */
void taskbar_update(void)
{
    if (!tb_win)
        return;
    Window w = tb_win;
    int dock_h = taskbar_height() - TB_BOTTOM_GAP;

    /* Snapshot the previous buttons before this rebuild overwrites
     * them, so the layout below can keep their order stable (s_prev).
     * A rebuild with no application buttons (the desktop went empty —
     * e.g. a workspace switch) has nothing new to remember and must
     * not wipe the memory: the remembered order has to survive a
     * round-trip through an empty workspace.  Dead member pointers
     * are safe here; the lookups compare them, they never follow. */
    if (s_btn_n > 1) {
        s_prev_n = s_btn_n;
        for (int i = 0; i < s_btn_n; i++) {
            snprintf(s_prev[i].app_id, sizeof s_prev[i].app_id, "%s",
                     s_btn[i].app_id);
            s_prev[i].launcher = s_btn[i].launcher;
            s_prev[i].pinned = s_btn[i].pinned;
            s_prev[i].member_count = s_btn[i].member_count;
            for (int m = 0; m < s_btn[i].member_count; m++)
                s_prev[i].members[m] = s_btn[i].members[m];
        }
    }

    Client *pinned_clients[TB_MAX_PINS][TB_MAX_CLIENTS] = {{0}};
    int pinned_counts[TB_MAX_PINS] = {0};
    bool pin_valid[TB_MAX_PINS] = {false};
    Client *list[TB_MAX_CLIENTS];
    char group_ids[TB_MAX_CLIENTS][96] = {{0}};
    int n_clients = 0, n_pins = 0;
    for (int i = 0; i < s_pin_n; i++) {
        /* Look each pin up once per rebuild instead of in every nested
         * loop below. */
        pin_valid[i] = launcher_app_info(s_pins[i], nullptr, 0);
        if (!pin_valid[i])
            continue;
        n_pins++;
        for (Client *c = g_clients; c; c = c->next) {
            if ((c->ws != ws_current && !c->sticky) || c->dock || c->hidden || c->skip_taskbar)
                continue;
            char id[96];
            if (taskbar_client_app_id(c, id, sizeof id) &&
                    strcmp(id, s_pins[i]) == 0) {
                if (pinned_counts[i] < TB_MAX_CLIENTS)
                    pinned_clients[i][pinned_counts[i]++] = c;
            }
        }
        /* keep the preview thumbs and the click cycle steady: the
         * MRU walk above reshuffles on every focus change */
        taskbar_stable_members(s_pins[i], pinned_clients[i],
                               pinned_counts[i]);
    }
    for (Client *c = g_clients; c && n_clients < TB_MAX_CLIENTS; c = c->next) {
        if ((c->ws != ws_current && !c->sticky) || c->dock || c->hidden || c->skip_taskbar)
            continue;
        char id[96] = "";
        bool has_id = taskbar_client_app_id(c, id, sizeof id);
        bool pinned = false;
        for (int i = 0; i < s_pin_n; i++)
            if (has_id && pin_valid[i] && strcmp(id, s_pins[i]) == 0) {
                pinned = true;
                break;
            }
        if (pinned)
            continue;

        int group = -1;
        if (has_id) {
            for (int i = 0; i < n_clients; i++)
                if (group_ids[i][0] && strcmp(group_ids[i], id) == 0) {
                    group = i;
                    break;
                }
        }
        if (group < 0) {
            group = n_clients++;
            list[group] = c;
            if (has_id)
                snprintf(group_ids[group], sizeof group_ids[group], "%s", id);
        }
    }

    /* Order the free groups the way the previous rebuild showed them:
     * the MRU walk above makes buttons trade places on every focus
     * change, and a button that moves while the user aims at it
     * delivers the click to the wrong application (the minimized
     * window then never comes back while the panel title reports the
     * wrong one active).  Groups the dock has never shown append at
     * the end, in the order they were found. */
    {
        int order[TB_MAX_CLIENTS];
        bool used[TB_MAX_CLIENTS] = {false};
        int ordered_n = 0;
        for (int p = 1; p < s_prev_n && ordered_n < n_clients; p++) {
            if (s_prev[p].launcher || s_prev[p].pinned)
                continue;
            for (int g = 0; g < n_clients; g++) {
                if (used[g])
                    continue;
                bool match;
                if (group_ids[g][0])
                    match = s_prev[p].app_id[0] &&
                            strcmp(s_prev[p].app_id, group_ids[g]) == 0;
                else
                    match = !s_prev[p].app_id[0] &&
                            s_prev[p].member_count == 1 &&
                            s_prev[p].members[0] == list[g];
                if (match) {
                    order[ordered_n++] = g;
                    used[g] = true;
                    break;
                }
            }
        }
        for (int g = 0; g < n_clients; g++)
            if (!used[g])
                order[ordered_n++] = g;
        Client *new_list[TB_MAX_CLIENTS];
        char new_ids[TB_MAX_CLIENTS][96] = {{0}};
        for (int g = 0; g < n_clients; g++) {
            new_list[g] = list[order[g]];
            snprintf(new_ids[g], sizeof new_ids[g], "%s", group_ids[order[g]]);
        }
        for (int g = 0; g < n_clients; g++) {
            list[g] = new_list[g];
            memcpy(group_ids[g], new_ids[g], sizeof group_ids[g]);
        }
    }

    int item_count = n_clients + n_pins + 1;
    int max_width = sw - 24;
    if (max_width < 1)
        max_width = sw;
    int pad = TB_PAD;
    if (max_width < 2 * pad + item_count)
        pad = (max_width - item_count) / 2;
    if (pad < 0)
        pad = 0;
    int available = max_width - 2 * pad;
    if (available < item_count)
        available = item_count;
    int gap = 0;
    if (item_count > 1) {
        int max_gap = (available - item_count) / (item_count - 1);
        if (max_gap > TB_GAP)
            max_gap = TB_GAP;
        if (max_gap > 0)
            gap = max_gap;
    }
    int cell_space = available - (item_count - 1) * gap;
    int cell = cell_space / item_count;
    if (cell > taskbar_max_icon_size())
        cell = taskbar_max_icon_size();
    if (cell < 1)
        cell = 1;
    tb_gap = gap;
    int content_w = item_count * cell + (item_count - 1) * tb_gap;
    tb_w = 2 * pad + content_w;
    int content_x = (tb_w - content_w) / 2;
    tb_h = dock_h;
    tb_x = (sw - tb_w) / 2;
    tb_home_y = sh - taskbar_height();
    tb_y = tb_home_y + (int)(tb_slide + 0.5);
    backend_surface_configure(w, tb_x, tb_y, tb_w, tb_h);
    gdraw_resize(w, tb_w, tb_h);
    galaxy_cairo_resize(w, tb_w, tb_h);

    gdraw_clear(w);
    if (g_composite && g_have_argb) {
        /* the frosted-blur backdrop rides under the dock's glass —
         * this round's [2] fix: the dock was ARGB glass with NO frost
         * behind it, so on a bright wallpaper it read as a flat pill.
         * [taskbar] blur (default on) gates it; blur_strength is the
         * shared [material] key. */
        if (cfg_bool("taskbar.blur", true))
            /* the dock's own corner radius, so the frost behind it is
             * clipped to the dock's rounded shape (no square blur
             * corners leaking past the pill) */
            compositor_set_glass_radius(w, tb_x, tb_home_y, tb_w, dock_h,
                                        taskbar_corner_radius());
        else
            compositor_clear_glass(w);
        /* the dock's glass is the UNIFIED veil (theme_glass_veil):
         * the sheet's panel colour at the one shared 0xb4 level —
         * the same recipe as every other frosted surface, so the
         * frost reads at the same strength shell-wide. */
        gdraw_round_rect(w, theme_glass_veil(),
                         theme_color_alpha(PAL_FRAME, 0x80),
                         0, 0, tb_w, tb_h, taskbar_corner_radius());
    } else {
        gdraw_fill(w, theme_color(PAL_PANEL), 0, 0, tb_w, tb_h);
    }

    s_btn_n = item_count;
    int x = content_x;
    taskbar_set_button(0, nullptr, true, nullptr, false, x, cell);
    x += cell + tb_gap;

    int index = 1;
    for (int i = 0; i < s_pin_n; i++) {
        if (!pin_valid[i])
            continue;
        taskbar_set_button(index, pinned_counts[i] ? pinned_clients[i][0] : nullptr,
                           false,
                           s_pins[i], true, x, cell);
        for (int member = 0; member < pinned_counts[i]; member++)
            taskbar_button_add_member(index, pinned_clients[i][member]);
        index++;
        x += cell + tb_gap;
    }
    for (int i = 0; i < n_clients; i++) {
        char *app_id = group_ids[i];
        Client *members[TB_MAX_CLIENTS];
        int member_count = 0;
        if (app_id[0]) {
            for (Client *c = g_clients; c; c = c->next) {
                if ((c->ws != ws_current && !c->sticky) || c->hidden || c->dock)
                    continue;
                char candidate[96];
                if (!taskbar_client_app_id(c, candidate, sizeof candidate) ||
                        strcmp(candidate, app_id) != 0)
                    continue;
                bool pinned = false;
                for (int p = 0; p < s_pin_n; p++)
                    if (pin_valid[p] &&
                            strcmp(candidate, s_pins[p]) == 0) {
                        pinned = true;
                        break;
                    }
                if (!pinned && member_count < TB_MAX_CLIENTS)
                    members[member_count++] = c;
            }
        } else {
            members[member_count++] = list[i];
        }
        /* steady preview thumbs / click cycle across focus changes */
        taskbar_stable_members(app_id[0] ? app_id : nullptr,
                               members, member_count);
        taskbar_set_button(index,
                           member_count ? members[0] : nullptr, false,
                           app_id[0] ? app_id : nullptr, false, x, cell);
        for (int member = 0; member < member_count; member++)
            taskbar_button_add_member(index, members[member]);
        index++;
        x += cell + tb_gap;
    }
    s_hover_index = -1;
    if (s_hover_frame != None) {
        for (int i = 1; i < s_btn_n && s_hover_index < 0; i++)
            for (int member = 0; member < s_btn[i].member_count; member++)
                if (s_btn[i].members[member]->frame == s_hover_frame) {
                    s_hover_index = i;
                    break;
                }
        if (s_hover_index >= 1)
            taskbar_preview_show(s_hover_index);
        else {
            s_hover_frame = None;
            taskbar_preview_hide();
        }
    }
    taskbar_update_targets();
    draw_button(w, nullptr, true, s_btn[0].x, s_btn[0].w, tb_h, 0);
    for (int i = 1; i < s_btn_n; i++)
        draw_button(w, s_btn[i].c, s_btn[i].launcher,
                    s_btn[i].x, s_btn[i].w, tb_h, i);
    gdraw_flush(w);
}

/*
 * taskbar_click() — a button press on the bar.
 *
 * The launcher item opens the app launcher. Window items restore a
 * minimized client, minimize the focused client, or focus another one.
 */
void taskbar_click(const GalaxyPointerEvent *ev)
{
    if (ev->window == tb_preview_win) {
        if (ev->button == GBUTTON_WHEEL_UP || ev->button == GBUTTON_WHEEL_DN) {
            if (s_hover_index > 0) {
                int step = ev->button == GBUTTON_WHEEL_UP ? -1 : 1;
                int max_offset = s_preview_n - taskbar_preview_capacity();
                if (max_offset < 0)
                    max_offset = 0;
                s_preview_offset += step;
                if (s_preview_offset < 0)
                    s_preview_offset = 0;
                if (s_preview_offset > max_offset)
                    s_preview_offset = max_offset;
                taskbar_preview_show(s_hover_index);
            }
            return;
        }
        if (ev->button != GBUTTON_LEFT)
            return;
        if (ev->x < TB_PREVIEW_PAD)
            return;
        int slot = (ev->x - TB_PREVIEW_PAD) /
                   (TB_PREVIEW_THUMB_W + TB_PREVIEW_GAP);
        int within = (ev->x - TB_PREVIEW_PAD) %
                     (TB_PREVIEW_THUMB_W + TB_PREVIEW_GAP);
        /* Must match what taskbar_preview_paint() actually drew. */
        int visible = s_preview_n - s_preview_offset;
        int capacity = taskbar_preview_capacity();
        if (visible > capacity)
            visible = capacity;
        if (slot >= 0 && slot < visible &&
                within < TB_PREVIEW_THUMB_W) {
            Client *previewed = s_preview_clients[s_preview_offset + slot];
            if (!taskbar_client_alive(previewed))
                return;
            if (previewed->minimized)
                wm_restore(previewed);
            else
                wm_focus(previewed);
        }
        return;
    }
    if (ev->button != GBUTTON_LEFT && ev->button != GBUTTON_RIGHT)
        return;
    int x = ev->x;
    for (int i = 0; i < s_btn_n; i++) {
        if (x >= s_btn[i].x && x < s_btn[i].x + s_btn[i].w) {
            if (s_btn[i].launcher) {
                if (ev->button == GBUTTON_LEFT)
                    launcher_toggle();
                return;
            }
            if (ev->button == GBUTTON_RIGHT) {
                char id[96] = "";
                if (s_btn[i].pinned)
                    snprintf(id, sizeof id, "%s", s_btn[i].app_id);
                else if (!s_btn[i].c ||
                         !launcher_app_id_for_client(s_btn[i].c,
                                                     id, sizeof id)) {
                    osd_message("Dock", "No desktop application to pin");
                    return;
                }
                taskbar_toggle_pin(id);
                return;
            }
            if (s_btn[i].member_count > 1) {
                int current = -1;
                for (int member = 0; member < s_btn[i].member_count; member++)
                    if (s_btn[i].members[member] == g_focused) {
                        current = member;
                        break;
                    }
                int next = (current + 1) % s_btn[i].member_count;
                Client *candidate = s_btn[i].members[next];
                if (candidate->minimized)
                    wm_restore(candidate);
                else
                    wm_focus(candidate);
                return;
            }
            Client *c = s_btn[i].c;
            if (!c) {
                if (!launcher_launch_id(s_btn[i].app_id))
                    osd_message("Dock", "Could not launch the pinned app");
                return;
            }
            if (c->minimized)
                wm_restore(c);              /* pull it back out */
            else if (c == g_focused)
                wm_minimize(c);              /* funnel it in */
            else
                wm_focus(c);                 /* just focus it */
            return;
        }
    }
}

void taskbar_motion(const GalaxyPointerEvent *ev)
{
    if (!ev)
        return;
    if (ev->window == tb_preview_win)
        return;
    s_pointer_x = ev->x;
    s_pointer_active = true;
    taskbar_update_targets();

    int hovered = -1;
    for (int i = 1; i < s_btn_n; i++)
        if (ev->x >= s_btn[i].x && ev->x < s_btn[i].x + s_btn[i].w) {
            hovered = i;
            break;
        }
    if (hovered == s_hover_index)
        return;
    s_hover_index = hovered;
    if (hovered > 0 && s_btn[hovered].member_count > 0) {
        s_hover_frame = s_btn[hovered].members[0]->frame;
        taskbar_preview_show(hovered);
    } else {
        s_hover_frame = None;
        taskbar_preview_hide();
    }
}

void taskbar_tick(void)
{
    if (!tb_win)
        return;

    unsigned long now = now_ms();
    unsigned long elapsed = tb_last_tick ? now - tb_last_tick : 16;
    tb_last_tick = now;
    if (elapsed > 100)
        elapsed = 100;

    bool redraw_icons = false;
    double dt = (double)elapsed / 1000.0;
    for (int i = 0; i < s_btn_n; i++) {
        /* A spring, not a glide: the pointer crossing the dock retargets
         * every icon each time it moves, and a glide restarts at full
         * speed on every retarget; the spring keeps its velocity, so the
         * icons swell and relax instead of stepping.  Critically damped:
         * no overshoot past the magnified size; settled in ~0.30 s
         * (18 frames at 60 Hz, `make check-anim`). */
        if (!anim_spring(&s_btn[i].scale, &s_btn[i].scale_vel,
                         s_btn[i].target_scale, 0.20, 1.0, dt, 0.003))
            continue;
        redraw_icons = true;
    }
    if (redraw_icons)
        taskbar_update();

    int px, py;
    bool pointer = galaxy_pointer_position(&px, &py);
    /* Bottom-edge reveal: only within the dock's own width — a
     * pointer touching the bottom edge anywhere else on the screen
     * must not summon the dock (it used to trigger screen-wide). */
    bool reveal_edge = pointer && py >= sh - 3 &&
        px >= tb_x && px < tb_x + tb_w;
    bool pointer_on_dock = pointer &&
        px >= tb_x && px < tb_x + tb_w &&
        py >= tb_home_y && py < tb_home_y + tb_h;
    /*
     * The preview hit area extends down to the dock so the small gap
     * between them (TB_PREVIEW_BOTTOM_GAP) is not a dead zone that
     * dismisses the preview before the pointer can reach it.
     */
    int preview_bottom = tb_preview_y + tb_preview_h;
    if (preview_bottom < tb_home_y)
        preview_bottom = tb_home_y;
    bool pointer_on_preview = pointer && tb_preview_win &&
        s_preview_n > 0 && px >= tb_preview_x &&
        px < tb_preview_x + tb_preview_w && py >= tb_preview_y &&
        py < preview_bottom;
    if (pointer_on_preview) {
        s_pointer_x = px - tb_x;
        s_pointer_active = true;
        taskbar_update_targets();
    } else if (!pointer_on_dock &&
               (s_hover_index >= 0 || s_hover_frame != None ||
                s_pointer_active)) {
        /* Includes s_pointer_active: hovering the launcher or a gap
         * leaves s_hover_index at -1 but still magnifies icons. */
        s_hover_index = -1;
        s_hover_frame = None;
        s_pointer_active = false;
        taskbar_preview_hide();
        taskbar_update_targets();
        taskbar_update();
    }

    bool overlaps = false;
    bool animating = false;
    for (Client *c = g_clients; c; c = c->next) {
        if ((c->ws != ws_current && !c->sticky) || c->hidden || c->minimized || c->dock)
            continue;
        if (compositor_warp_active(c->frame)) {
            animating = true;
            continue;
        }
        if (c->x < tb_x + tb_w && c->x + c->w > tb_x &&
                c->y < tb_home_y + tb_h && c->y + c->h > tb_home_y) {
            overlaps = true;
            break;
        }
    }

    bool shell_overlay = settings_is_open() || launcher_is_open();
    bool show = (!overlaps && !shell_overlay) || animating ||
                reveal_edge || pointer_on_dock || pointer_on_preview ||
                now < tb_force_visible_until;
    bool hidden = !show;
    if (hidden != tb_hidden) {
        tb_hidden = hidden;
        if (show)
            backend_surface_raise(tb_win);
    }

    /* The dock slides on the same kind of spring: the glide that was
     * used here set off at top speed the moment the dock was summoned
     * and braked exponentially; the spring starts from rest and eases
     * in, then carries that speed into a soft stop.  Settled in ~0.45 s
     * (27 frames at 60 Hz), without swinging past the home position. */
    double target = show ? 0.0 : (double)taskbar_height();
    anim_spring(&tb_slide, &tb_slide_vel, target, 0.30, 1.0, dt, 0.5);

    int y = tb_home_y + (int)(tb_slide + 0.5);
    if (y != tb_y) {
        tb_y = y;
        backend_surface_move(tb_win, tb_x, tb_y);
        /* the frost follows the dock's slide (the glass rect tracks
         * the window, so the blur glides with it); once the dock has
         * fully retreated there is nothing on screen to frost — drop
         * it so an invisible dock leaves no frost shelf behind. */
        if (cfg_bool("taskbar.blur", true) && g_composite && g_have_argb) {
            if (show || tb_slide < (double)taskbar_height() - 2.0)
                compositor_set_glass_radius(tb_win, tb_x, tb_home_y, tb_w,
                                            taskbar_height() - TB_BOTTOM_GAP,
                                            taskbar_corner_radius());
            else
                compositor_clear_glass(tb_win);
        }
    }
}

void taskbar_leave(void)
{
    /* taskbar_tick checks whether the pointer entered the preview strip
     * before dismissing hover state. */
}

/*
 * taskbar_button_rect() — the on-screen rectangle of the button that
 * represents <frame>'s client, or false when it has none.  The
 * compositor aims the minimize genie at this rectangle's center.
 */
bool taskbar_button_rect(Window frame, int *x, int *y, int *w, int *h)
{
    for (int i = 0; i < s_btn_n; i++) {
        for (int member = 0; member < s_btn[i].member_count; member++)
            if (s_btn[i].members[member]->frame == frame) {
                *x = tb_x + s_btn[i].x;
                *w = s_btn[i].w;
                *y = tb_home_y;
                *h = tb_h;
                tb_force_visible_until = now_ms() + 900;
                return true;
            }
    }
    return false;
}