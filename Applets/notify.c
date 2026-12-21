/*
 * notify.c — the notification-center applet (Applets/, Sec 6).
 *
 * The bell chip on the panel shows the recent-notification count (or
 * a struck-through bell while do-not-disturb is on); a left click
 * opens the notification center: the last NOTIFICATION_HISTORY
 * records from Common/notifications.c, newest first, with a
 * do-not-disturb toggle at the top.  Clicking the toggle flips
 * [notifications] dnd through notifications_set_dnd() — the same
 * switch galaxyctl and the Settings GUI drive, so there is exactly
 * one source of truth.  The popup itself is a rounded card drawn on
 * the Cairo canvas, exactly like the session menu.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include "applets.h"

#define NOTIFY_POPUP_W 320
#define NOTIFY_ROW_H   44
#define NOTIFY_POPUP_H (NOTIFY_ROW_H * 6 + 34)

/* The popup window (created on first open, like the session menu). */
static Window s_window;
static bool   s_mapped;

/* Row geometry (recomputed every paint, used by the click routing):
 * entries occupy [row0_y, row0_y + n * NOTIFY_ROW_H). */
#define NOTIFY_ROWS_Y   (72)
#define NOTIFY_MAX_ROWS 6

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
        /* the bell is drawn in ink on the bright fill (a helper hook
         * below re-colors it), DND keeps the struck bell */
        draw_bell(w, x + applet_status_pad(), (H - 16) / 2, 16, dnd,
                  unread, true);
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, wd, 24,
                           dnd ? PAL_TEXT_DIM : PAL_PRIMARY);
        /* the bell centered in the chip */
        draw_bell(w, x + (wd - 16) / 2, (H - 16) / 2, 16, dnd, unread,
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
    /* the frosted backdrop (macOS/Hyprland glass) behind the center */
    if (g_composite && g_have_argb)
        compositor_set_glass(s_window, x, y, NOTIFY_POPUP_W,
                             NOTIFY_POPUP_H);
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

static void notify_popup_paint(void)
{
    if (!s_mapped)
        return;
    gdraw_round_rect(s_window, theme_color(PAL_FRAME_BG),
                     theme_color(PAL_FRAME), 0, 0,
                     NOTIFY_POPUP_W, NOTIFY_POPUP_H, 12);
    GFont *title_font = gfont_get(FONT_PANEL_BOLD);
    GFont *body_font = gfont_get(FONT_OSD_BODY);

    gdraw_text(s_window, title_font, 16, 25, "Notifications",
               theme_color(PAL_TEXT));

    /* the DND toggle chip, top-right */
    bool dnd = notifications_dnd();
    const char *label = dnd ? "Do not disturb: on" : "Do not disturb: off";
    int tw = gfont_text_width(body_font, label) + 28;
    int tx = NOTIFY_POPUP_W - tw - 12;
    gdraw_round_rect(s_window,
                     dnd ? theme_color_alpha(PAL_PRIMARY, 0x46)
                         : theme_color_alpha(PAL_PRIMARY, 0x18),
                     dnd ? theme_color(PAL_PRIMARY) : theme_color(PAL_FRAME),
                     tx, 10, tw, 26, 8);
    gdraw_text(s_window, body_font, tx + 14, 27, label,
               theme_color(PAL_TEXT));

    /* the history, newest first, capped to the rows we can show */
    GalaxyNotificationHistoryEntry h[NOTIFY_MAX_ROWS];
    int total = notifications_history(h, NOTIFY_MAX_ROWS);
    int rows = total < NOTIFY_MAX_ROWS ? total : NOTIFY_MAX_ROWS;
    if (!rows) {
        gdraw_text(s_window, body_font, 16, NOTIFY_ROWS_Y + 16,
                   "No notifications yet", theme_color(PAL_TEXT_DIM));
        gdraw_flush(s_window);
        return;
    }
    for (int i = 0; i < rows; i++) {
        int y = NOTIFY_ROWS_Y + i * NOTIFY_ROW_H;
        gdraw_round_rect(s_window, theme_color_alpha(PAL_PRIMARY, 0x10),
                         (GalaxyColor){0}, 10, y,
                         NOTIFY_POPUP_W - 20, NOTIFY_ROW_H - 6, 8);
        /* app name, dim, then the title on the second line */
        gdraw_text(s_window, body_font, 18, y + 15, h[i].app_name,
                   theme_color(PAL_TEXT_DIM));
        gdraw_text_ellipsis(s_window, body_font, 18, y + 31,
                            NOTIFY_POPUP_W - 36, h[i].title,
                            theme_color(PAL_TEXT));
        /* urgency stripe on the left edge */
        PalId stripe = h[i].urgency >= 2 ? PAL_DANGER
                      : h[i].urgency == 1 ? PAL_PRIMARY : PAL_AQUA;
        gdraw_fill(s_window, theme_color(stripe), 10, y + 4, 3,
                   NOTIFY_ROW_H - 14);
    }
    gdraw_flush(s_window);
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
    /* the DND chip (painted top-right; its geometry mirrors paint) */
    bool dnd = notifications_dnd();
    const char *label = dnd ? "Do not disturb: on" : "Do not disturb: off";
    int tw = gfont_text_width(gfont_get(FONT_OSD_BODY), label) + 28;
    int tx = NOTIFY_POPUP_W - tw - 12;
    if (event->y >= 10 && event->y < 36 && event->x >= tx &&
            event->x < tx + tw) {
        notifications_set_dnd(!dnd);
        notify_popup_paint();
        panel_update();          /* the chip restyles with the switch */
        return;
    }
    /* a history row: dismiss that record from view (the ring keeps it;
     * clicking through is future work — no activation callback exists
     * in the history type today) */
    if (event->y >= NOTIFY_ROWS_Y) {
        int row = (event->y - NOTIFY_ROWS_Y) / NOTIFY_ROW_H;
        (void)row;               /* rows are informational for now */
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
