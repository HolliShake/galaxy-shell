/*
 * notify.c — the notification-center applet (Applets/, Sec 6).
 *
 * The bell chip on the panel shows the recent-notification count (or a
 * struck-through bell while do-not-disturb is on); a left click opens
 * the notification center.
 *
 * This round the center was redesigned after noctalia-shell / macOS
 * Catalina's notification center:
 *
 *   - a tall frost-glass card hanging from the panel's right end,
 *     fading in like a macOS popover (compositor_fade_in)
 *   - a header row with a Material three-state DND pill (the same
 *     notifications.dnd source of truth galaxyctl and Settings drive)
 *     and a "Clear all" chip that empties the view
 *   - one row per record: a 34 px round app badge (themed app icon,
 *     letter tile fallback), app name + relative time ("now", "2 m",
 *     "1 h"…) on the first line, the title on the second, the body
 *     (ellipsized) on the third — no rail, no border effect
 *   - rows are card-styled translucent chips like noctalia's list
 *     entries; a click on a row dismisses it from the list
 *
 * The panel chip follows the notify-bell rule: painted box, hit region
 * and reported width all derive from ONE measure.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include "galaxy/components.h"
#include "applets.h"
#include <ctype.h>

#define NOTIFY_POPUP_W 336
#define NOTIFY_HDR_H   56            /* header (title + controls)          */
#define NOTIFY_ROW_H   64            /* one history row                    */
#define NOTIFY_ROW_PAD 10            /* row card inset                     */
#define NOTIFY_MAX_ROWS 7
#define NOTIFY_POPUP_H (NOTIFY_HDR_H + NOTIFY_ROW_PAD + NOTIFY_MAX_ROWS * NOTIFY_ROW_H + 12)

/* Row geometry (recomputed every paint, used by the click routing). */
#define NOTIFY_ROWS_Y (NOTIFY_HDR_H + NOTIFY_ROW_PAD)

static Window s_window;
static bool   s_mapped;

/* Row geometry of the last paint, for hit testing (like the bell). */
static int  s_dnd_x, s_dnd_w;        /* the DND pill                       */
static int  s_clear_x, s_clear_w;   /* the Clear-all chip                 */
static int  s_clear_y, s_clear_h;

static void notify_popup_paint(void);

/* ------------------------------------------------------------------ */
/* The bell glyph                                                      */
/* ------------------------------------------------------------------ */

/*
 * bell_path() — the 16x16 bell outline as one Cairo path on <cr>,
 * scaled to <size>.  Shared by the filled and the struck variants.
 */
static void bell_path(cairo_t *cr, int x, int y, int size, bool strike)
{
    double s = size / 16.0;
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, s, s);
    /* the cup */
    cairo_move_to(cr, 3.5, 11.5);
    cairo_curve_to(cr, 3.5, 11.5, 4.5, 10.8, 4.5, 7.5);
    cairo_curve_to(cr, 4.5, 5.0, 6.0, 3.0, 8.0, 3.0);
    cairo_curve_to(cr, 10.0, 3.0, 11.5, 5.0, 11.5, 7.5);
    cairo_curve_to(cr, 11.5, 10.8, 12.5, 11.5, 12.5, 11.5);
    cairo_close_path(cr);
    /* the clapper */
    cairo_move_to(cr, 6.6, 12.6);
    cairo_arc(cr, 8.0, 12.6, 1.4, M_PI, 0.0);
    cairo_restore(cr);
    (void)strike;
}

/*
 * draw_bell() — the chip glyph: a filled bell (with an unread dot when
 * history is non-empty), or a dim struck-through bell in DND mode.
 */
static void draw_bell(Window w, int x, int y, int size, bool dnd,
                       int unread, bool ink)
{
    cairo_t *cr = gdraw_context(w);
    if (!cr)
        return;
    GalaxyColor c = ink ? applet_status_dark()
                  : dnd ? theme_color(PAL_TEXT_DIM)
                        : theme_color(PAL_TEXT);
    bell_path(cr, x, y, size, dnd);
    gdraw_source(cr, c);
    cairo_fill(cr);
    if (dnd) {
        /* the strike-through: a diagonal bar across the bell */
        cairo_save(cr);
        cairo_set_line_width(cr, size / 10.0);
        cairo_move_to(cr, x + size * 0.12, y + size * 0.88);
        cairo_line_to(cr, x + size * 0.88, y + size * 0.12);
        gdraw_source(cr, ink ? theme_color(PAL_ON_PRIMARY)
                             : theme_color(PAL_DANGER));
        cairo_stroke(cr);
        cairo_restore(cr);
    } else if (unread > 0) {
        int r = size / 5;
        gdraw_fill(w, ink ? theme_color(PAL_ON_PRIMARY)
                          : theme_color(PAL_PRIMARY),
                   x + size * 4 / 5, y, r * 2, r * 2);
    }
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/*
 * rel_time() — "now" / "3 m" / "2 h" for a record's at_ms, the compact
 * relative stamp noctalia-style centers use.
 */
static void rel_time(unsigned long at_ms, char *out, size_t cap)
{
    unsigned long dt = now_ms() > at_ms ? (now_ms() - at_ms) / 1000 : 0;
    if (dt < 45)        snprintf(out, cap, "now");
    else if (dt < 3600) snprintf(out, cap, "%lum", (dt + 30) / 60);
    else if (dt < 86400) snprintf(out, cap, "%luh", (dt + 1800) / 3600);
    else                 snprintf(out, cap, "%lud", (dt + 43200) / 86400);
}

/* ------------------------------------------------------------------ */
/* The panel chip                                                      */
/* ------------------------------------------------------------------ */

int applet_notify_width(void)
{
    if (!cfg_bool("notifications.show_applet",
                  DEFAULT_CONFIG_NOTIFICATIONS_SHOW_APPLET))
        return 0;
    return 2 * applet_status_pad() + 16;
}

int applet_notify_draw(Window w, int x)
{
    int H = panel_height();
    bool dnd = notifications_dnd();
    GalaxyNotificationHistoryEntry h[1];
    int unread = notifications_history(h, 0);   /* count only */

    /* Both styles occupy exactly the width applet_notify_width()
     * reported — the layout packs the next applet (the clock) at
     * x + wd, so a wider paint here would collide with it. */
    int wd = 2 * applet_status_pad() + 16;

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, wd, dnd ? PAL_FRAME : PAL_PRIMARY,
                              true, true);
        draw_bell(w, x + applet_status_pad(), (H - 16) / 2, 16, dnd,
                  unread, true);
    } else {
        int cy = (H - 24) / 2;                 /* the chip box's top */
        gdraw_panel_module(w, x, cy, wd, 24,
                           dnd ? PAL_TEXT_DIM : PAL_PRIMARY);
        /* the bell centred inside the chip box (cy), not the panel —
         * the same alignment fix as the settings gear and session glyph */
        draw_bell(w, x + (wd - 16) / 2, cy + (24 - 16) / 2, 16, dnd, unread,
                  false);
    }
    panel_region_add(x, wd, 0);
    return x + wd;
}

void applet_notify_click(void)
{
    notify_popup_toggle();
}

/* ------------------------------------------------------------------ */
/* The notification-center popup                                       */
/* ------------------------------------------------------------------ */

static void notify_popup_close(void)
{
    if (!s_mapped)
        return;
    backend->ungrab_pointer();
    compositor_clear_glass(s_window);     /* drop the frosted backdrop */
    backend_surface_unmap(s_window);
    s_mapped = false;
}

void notify_popup_toggle(void)
{
    if (s_mapped) {
        notify_popup_close();
        return;
    }
    if (!s_window) {
        GalaxySurfaceDesc desc = surface_desc(0, 0, NOTIFY_POPUP_W,
                                               NOTIFY_POPUP_H,
                                               GEM_EXPOSE | GEM_PRESS,
                                               true, true);
        s_window = backend_surface_create(&desc);
    }
    /* anchor at the panel's right edge, like the session menu */
    int x = sw - NOTIFY_POPUP_W - 12;
    int y = panel_height() + 4;
    if (y + NOTIFY_POPUP_H > sh - 8)
        y = sh - NOTIFY_POPUP_H - 8;
    if (y < 8)
        y = 8;
    backend_surface_move(s_window, x, y);
    backend_surface_raise(s_window);
    backend_surface_map(s_window);
    s_mapped = true;
    /* the frosted backdrop (macOS/Hyprland glass) behind the center,
     * clipped to the card's own 16 px corner radius */
    if (g_composite && g_have_argb)
        compositor_set_glass_radius(s_window, x, y, NOTIFY_POPUP_W,
                                   NOTIFY_POPUP_H, 16);
    /* open animation: materialize like a macOS popover */
    if (g_composite)
        compositor_fade_in(s_window, 0.0, 1.0);
    if (!backend->grab_pointer(s_window,
                               GEM_PRESS | GEM_RELEASE | GEM_MOTION)) {
        backend_surface_unmap(s_window);
        s_mapped = false;
        fprintf(stderr, GALAXY_NAME
                ": notification center pointer grab failed\n");
        return;
    }
    notify_popup_paint();
}

bool notify_popup_is_window(GWindow window)
{
    return s_window != None && window == s_window;
}

/*
 * paint_row() — one history row as a noctalia-style card: app badge,
 * app name + relative time, title, body.  <y> is the
 * row's top edge; returns the next row's y.
 */
static int paint_row(int i, const GalaxyNotificationHistoryEntry *e, int y)
{
    GFont *body_font = gfont_get(FONT_OSD_BODY);
    GFont *title_font = gfont_get(FONT_OSD_TITLE);

    /* the card — a quiet translucent chip, no border, no rail (the
     * old urgency rail read as a stray stripe; urgency stays in the
     * data, it just does not paint a border effect any more) */
    gdraw_round_rect(s_window, theme_color_alpha(PAL_PRIMARY_CONTAINER, 0x30),
                     (GalaxyColor){0}, 10, y,
                     NOTIFY_POPUP_W - 20, NOTIFY_ROW_H - 6, 10);

    /* the app badge: themed icon by app name, letter tile fallback */
    int badge = 34;
    int bx = 20, by = y + (NOTIFY_ROW_H - 6 - badge) / 2;
    char icon_name[64];
    snprintf(icon_name, sizeof icon_name, "%.60s", e->app_name);
    for (char *p = icon_name; *p; p++)      /* lowercase, spaces -> - */
        if (*p == ' ')
            *p = '-';
        else
            *p = (char)tolower((unsigned char)*p);
    cairo_surface_t *icon = icon_surface(icon_name, badge);
    if (icon) {
        /* a quiet tile behind the icon so translucent PNGs read well */
        gdraw_round_rect(s_window, theme_color_alpha(PAL_FRAME_BG, 0x90),
                         (GalaxyColor){0}, bx, by, badge, badge, 10);
        gdraw_blit_surface(s_window, icon, bx, by, badge);
        cairo_surface_destroy(icon);
    } else {
        gdraw_round_rect(s_window, theme_color_alpha(PAL_PRIMARY, 0x30),
                         theme_color_alpha(PAL_FRAME, 0x80),
                         bx, by, badge, badge, 10);
        char letter[2] = { e->app_name[0] ? e->app_name[0] : '?', 0 };
        gdraw_text(s_window, title_font,
                   bx + (badge - gfont_text_width(title_font, letter)) / 2,
                   by + (badge + gfont_height(title_font)) / 2 - 4,
                   letter, theme_color(PAL_TEXT));
    }

    /* line 1: app name (dim) + relative time (further right, dimmer) */
    int tx = bx + badge + 10;
    int tw = NOTIFY_POPUP_W - 20 - (tx - 10) - 12;
    char stamp[16];
    rel_time(e->at_ms, stamp, sizeof stamp);
    gdraw_text_ellipsis(s_window, body_font, tx, y + 18, tw - 40,
                        e->app_name, theme_color(PAL_TEXT_DIM));
    gdraw_text_ellipsis(s_window, body_font,
                        NOTIFY_POPUP_W - 16 - gfont_text_width(body_font, stamp),
                        y + 18, 40, stamp,
                        theme_color_alpha(PAL_TEXT_DIM, 0x80));

    /* line 2: the title (bright); line 3: the body (dim, ellipsized) */
    gdraw_text_ellipsis(s_window, title_font, tx, y + 36, tw,
                        e->title, theme_color(PAL_TEXT));
    if (e->body[0])
        gdraw_text_ellipsis(s_window, body_font, tx, y + 52, tw,
                            e->body, theme_color(PAL_TEXT_DIM));
    (void)i;
    return y + NOTIFY_ROW_H;
}

/*
 * notify_popup_paint() — the card: frost-glass frame, header ("You
 * have N notifications" or "No notifications"), the DND pill and the
 * Clear-all chip on the right, then the rows newest-first.
 */
static void notify_popup_paint(void)
{
    if (!s_mapped)
        return;
    gdraw_round_rect(s_window, theme_glass_veil(),
                     theme_color_alpha(PAL_FRAME, 0x80), 0, 0,
                     NOTIFY_POPUP_W, NOTIFY_POPUP_H, 16);
    GFont *title_font = gfont_get(FONT_PANEL_BOLD);
    GFont *body_font = gfont_get(FONT_OSD_BODY);
    bool dnd = notifications_dnd();
    const char *dlabel = "Do not disturb";
    int dy = 12;

    /* the header */
    gdraw_text(s_window, title_font, 16, 30, "Notifications",
               theme_color(PAL_TEXT));

    /* gdraw_* (the header) paints into the offscreen double buffer;
     * hand it to the backend BEFORE the component buttons draw — they
     * paint straight onto the surface canvas (galaxy_cairo_begin), so
     * any LATER gdraw_flush() would copy the buffer over them. */
    gdraw_flush(s_window);

    /* the rows */
    GalaxyNotificationHistoryEntry h[NOTIFY_MAX_ROWS];
    int total = notifications_history(h, NOTIFY_MAX_ROWS);
    int rows = total < NOTIFY_MAX_ROWS ? total : NOTIFY_MAX_ROWS;
    if (!rows) {
        gdraw_text(s_window, body_font, 16, NOTIFY_ROWS_Y + 22,
                   "No notifications", theme_color(PAL_TEXT_DIM));
        gdraw_flush(s_window);
        goto buttons;      /* the header pills paint on every view */
    }
    int y = NOTIFY_ROWS_Y;
    for (int i = 0; i < rows; i++)
        y = paint_row(i, &h[i], y);
    gdraw_flush(s_window);

buttons:
    /* UNIFORM BUTTONS: the DND pill and the Clear-all chip draw
     * through the shared component — one recipe, radius, state layer
     * and FONT_PANEL_BOLD label as every other button in the shell.
     * DND ON = the emphasized look (PRIMARY, the Save-button recipe);
     * OFF = outlined.  Clear-all is always outlined (destructive is
     * expressed by position and label, not a red fill). */
    {
        GFont *bfont = gfont_get(FONT_PANEL_BOLD);
        int dw = gfont_text_width(bfont, dlabel) + 44;   /* component padding */
        int dx = NOTIFY_POPUP_W - dw - 12;
        s_dnd_x = dx;
        s_dnd_w = dw;
        if (dnd) {
            /* the crescent glyph drawn after the pill, ON_PRIMARY on
             * the PRIMARY fill — same as the component's own text color */
            GalaxyButton dndbtn = {
                .x = dx, .y = dy, .w = dw, .h = 28,
                .label = dlabel,
                .variant = GALAXY_BUTTON_PRIMARY,
            };
            galaxy_button_draw(s_window, &dndbtn);
            cairo_t *cr = gdraw_context(s_window);
            if (cr) {
                int cx = dx + 16, cy = dy + 14, r = 6;
                cairo_save(cr);
                cairo_new_path(cr);
                cairo_arc(cr, cx, cy, r, 0.55 * M_PI, 1.45 * M_PI);
                cairo_arc_negative(cr, cx + r * 0.62, cy, r * 0.82,
                                   1.45 * M_PI, 0.55 * M_PI);
                cairo_close_path(cr);
                gdraw_source(cr, theme_color(PAL_BG));
                cairo_fill(cr);
                cairo_restore(cr);
            }
        } else {
            GalaxyButton dndbtn = {
                .x = dx, .y = dy, .w = dw, .h = 28,
                .label = dlabel,
                .variant = GALAXY_BUTTON_OUTLINED,
            };
            galaxy_button_draw(s_window, &dndbtn);
        }

        /* the Clear-all chip, left of the DND pill */
        s_clear_w = gfont_text_width(bfont, "Clear all") + 32;
        s_clear_y = dy;
        s_clear_h = 28;
        s_clear_x = dx - s_clear_w - 8;
        GalaxyButton clrbtn = {
            .x = s_clear_x, .y = s_clear_y, .w = s_clear_w, .h = s_clear_h,
            .label = "Clear all",
            .variant = GALAXY_BUTTON_OUTLINED,
        };
        galaxy_button_draw(s_window, &clrbtn);
    }

}

void notify_popup_button(const GalaxyPointerEvent *event)
{
    if (!s_mapped)
        return;
    if (event->button != GBUTTON_LEFT ||
            event->x < 0 || event->x >= NOTIFY_POPUP_W ||
            event->y < 0 || event->y >= NOTIFY_POPUP_H) {
        notify_popup_close();
        return;
    }
    /* the DND pill (geometry mirrors paint) */
    bool dnd = notifications_dnd();
    if (event->y >= 12 && event->y < 40 &&
            event->x >= s_dnd_x && event->x < s_dnd_x + s_dnd_w) {
        notifications_set_dnd(!dnd);
        notify_popup_paint();
        panel_update();          /* the chip restyles with the switch */
        return;
    }
    /* the Clear-all chip: wipe the view (the ring keeps recording;
     * the empty view reads as cleared for this session) */
    if (event->y >= s_clear_y && event->y < s_clear_y + s_clear_h &&
            event->x >= s_clear_x && event->x < s_clear_x + s_clear_w) {
        notifications_clear_view();
        notify_popup_paint();
        panel_update();
        return;
    }
    /* a history row: informational for now (no activation callback
     * exists in the history type today); any click inside closes */
    if (event->y >= NOTIFY_ROWS_Y) {
        (void)event;
        notify_popup_close();
    }
}

void notify_popup_expose(GWindow window)
{
    if (window == s_window)
        notify_popup_paint();
}

void notify_applet_shutdown(void)
{
    if (!s_window)
        return;
    if (s_mapped)
        backend->ungrab_pointer();
    backend_surface_unmap(s_window);
    gdraw_forget(s_window);
    backend_surface_destroy(s_window);
    s_window = None;
    s_mapped = false;
}
