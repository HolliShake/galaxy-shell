/*
 * popover.c — the panel overflow popover (Panel/).
 *
 * When a panel segment cannot fit all of its applets the layout
 * engine (Panel/panel.c) moves the innermost ones here, system-tray
 * style: the bar shows a small chevron chip and this popover renders
 * the hidden applets in a glass strip that slides out below the bar.
 *
 * The same applet hooks serve both surfaces — draw(w, x) paints onto
 * whichever window hands it a cursor (through the shared Cairo
 * canvas), so an applet in the popover is fully interactive (clicks,
 * the audio applet's wheel) exactly as it would be on the bar.  The
 * applets register their hit rectangles into the same per-panel
 * region table (panel_region_begin/add), and popover_button() routes
 * presses through it — one list, two windows.
 *
 * Animation: the window starts exactly behind the panel (the panel is
 * kept raised above it) and glides down into place with the shared
 * exponential-approach easing — frame-rate independent, the same
 * curve family as the dock slide.  Closing reverses the glide and
 * unmaps the window when it settles.  While open, an active pointer
 * grab routes every real press either to the applets (inside) or to
 * dismissal (outside) — the classic menu/grab UX, so one click
 * anywhere else dismisses it.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"

#define POPOVER_PAD  12     /* horizontal padding around the applets */
#define POPOVER_DROP  4     /* gap between the bar and the open strip */

/* State. */
static Window s_win;              /* the strip window (ARGB glass)    */
static bool   s_open;             /* sliding out or fully out?        */
static bool   s_mapped;           /* window mapped?                   */
static double s_pos;              /* 0 = tucked behind the bar, 1 = out */
static int    s_x, s_w, s_h;      /* current geometry                 */
static unsigned long s_last_tick; /* animation clock                  */

/* ------------------------------------------------------------------ */
/* Content measurement                                                 */
/* ------------------------------------------------------------------ */

/*
 * content_width() — the strip's inner width: every overflowed applet
 * at its desired width plus the same 8 px gaps the bar uses, plus
 * padding.  Returns 0 when nothing currently overflows.
 */
static int content_width(void)
{
    int w = 0, n = 0;
    for (int i = 0; i < g_panel_applet_count; i++) {
        if (!panel_applet_overflows(i))
            continue;
        int ww = g_panel_applets[i].width ? g_panel_applets[i].width() : 0;
        if (!ww)
            continue;                        /* hidden by config        */
        w += ww;
        n++;
    }
    if (!n)
        return 0;
    return w + 8 * (n - 1) + 2 * POPOVER_PAD;
}

/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

/*
 * popover_paint() — repaint the strip into its Cairo double buffer
 * and blit once: a rounded glass surface (the compositor frosts the
 * backdrop behind it) with the overflowed applets at their cursor,
 * exactly like a slice of the bar.  The applets register their hit
 * rectangles into the shared region table for this window.
 */
void popover_paint(void)
{
    if (!s_mapped)
        return;

    int H = panel_height();
    s_h = H;                                 /* same row height as bar */

    panel_region_begin(s_win);
    gdraw_round_rect(s_win, theme_color_alpha(PAL_PANEL, 0xf2),
                     theme_color_alpha(PAL_PRIMARY, 0xb4),
                     0, 0, s_w, s_h, 12);

    int cursor = POPOVER_PAD;
    for (int i = 0; i < g_panel_applet_count; i++) {
        if (!panel_applet_overflows(i))
            continue;
        panel_region_applet(i);
        cursor = g_panel_applets[i].draw(s_win, cursor) + 8;
    }
    gdraw_flush(s_win);
}

/* ------------------------------------------------------------------ */
/* Window lifecycle                                                    */
/* ------------------------------------------------------------------ */

/*
 * create_window() — (re)create the strip through the backend surface
 * interface (a glass unmanaged surface when a compositor allows the
 * ARGB visual).  Created once, resized to the content on every open.
 */
static void create_window(void)
{
    if (s_win)
        return;
    GalaxySurfaceDesc desc = surface_desc(0, 0, 1, 1,
                                          GEM_EXPOSE | GEM_PRESS,
                                          true, true);
    s_win = backend_surface_create(&desc);
}

/*
 * popover_show() — map the strip tucked exactly behind the bar and
 * start the slide-out.  The panel is raised above it, so the strip
 * appears to grow out of the bar's bottom edge.  The pointer grab
 * turns any press outside the strip into a dismissal.
 */
static void popover_show(void)
{
    int w = content_width();
    if (w <= 0)
        return;                              /* nothing overflows      */

    create_window();
    s_w = w;
    s_h = panel_height();

    /* anchor below the overflowing segment's chevron, clamp on-screen */
    int ax = panel_overflow_anchor();
    s_x = (ax >= 0 ? ax : sw / 2 - s_w / 2) - POPOVER_PAD;
    if (s_x + s_w > sw - 8)
        s_x = sw - 8 - s_w;
    if (s_x < 8)
        s_x = 8;

    s_pos = 0.0;                             /* tucked behind the bar  */
    backend_surface_configure(s_win, s_x, 0, (unsigned)s_w, (unsigned)s_h);
    backend_surface_map(s_win);
    backend_surface_raise(s_win);
    wm_restack_panel();                      /* the bar and the tray host
                                              * stay above the strip      */
    s_mapped = true;
    s_open = true;

    /* menu-style grab: outside presses dismiss, inside ones act */
    backend->grab_pointer(s_win, GEM_PRESS | GEM_RELEASE);

    popover_paint();
}

/*
 * popover_hide() — start the slide back up; the window is unmapped by
 * popover_tick() once the glide settles (or immediately when no
 * compositor can animate the slide).
 */
void popover_hide(void)
{
    if (!s_open)
        return;
    s_open = false;
    backend->ungrab_pointer();
    if (!g_composite) {                      /* no smooth path: snap   */
        backend_surface_unmap(s_win);
        s_mapped = false;
        s_pos = 0.0;
    }
}

void popover_toggle(PanelSegment seg)
{
    (void)seg;                               /* one popover serves both */
    if (s_open)
        popover_hide();
    else
        popover_show();
}

bool popover_is_open(void)
{
    return s_open;
}

bool popover_is_window(Window w)
{
    return w != None && w == s_win;
}

/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

/*
 * popover_button() — route a press while the popover holds the grab,
 * through the shared hit-region table (the applets' draw hooks
 * registered this window's regions during popover_paint).  Releases
 * are ignored: the release of the very click that opened the popover
 * also arrives here (with coordinates above the strip) and must not
 * dismiss it.  Wheel events (buttons 4/5) go to the hovered applet's
 * wheel hook; a left press inside the strip goes to the applet whose
 * region matches (and then dismisses, like a tray menu); any press
 * outside the strip dismisses without acting.
 */
void popover_button(const GalaxyPointerEvent *ev)
{
    if (!s_mapped)
        return;
    int x = ev->x, y = ev->y;

    if (ev->button == GBUTTON_WHEEL_UP || ev->button == GBUTTON_WHEEL_DN) {
        int applet, action;
        if (panel_region_lookup(s_win, x, y, &applet, &action) &&
                applet >= 0 && g_panel_applets[applet].wheel)
            g_panel_applets[applet].wheel(
                ev->button == GBUTTON_WHEEL_UP ? 1 : -1);
        return;
    }
    if (ev->button != 1)
        return;

    /* outside the strip (or above it, i.e. on the bar): dismiss */
    if (x < 0 || x >= s_w || y < 0 || y >= s_h) {
        popover_hide();
        return;
    }

    int applet, action;
    if (panel_region_lookup(s_win, x, y, &applet, &action) && applet >= 0) {
        g_panel_applets[applet].click();     /* panel_hit_action() = id */
        popover_hide();                      /* tray menus close on act */
        return;
    }
    /* padding or a display-only applet: keep the strip open */
}

/* ------------------------------------------------------------------ */
/* Animation + lifecycle hooks                                         */
/* ------------------------------------------------------------------ */

/*
 * popover_tick() — advance the slide every main-loop pass: the window
 * glides between y=0 (fully tucked behind the bar) and its open
 * position just below the bar, with the shared exponential approach
 * so the speed is frame-rate independent and the stop is soft.
 */
void popover_tick(void)
{
    if (!s_mapped)
        return;

    unsigned long now = now_ms();
    unsigned long elapsed = s_last_tick ? now - s_last_tick : 16;
    s_last_tick = now;
    if (elapsed > 100)
        elapsed = 100;

    double target = s_open ? 1.0 : 0.0;
    if (fabs(target - s_pos) < 0.004) {
        s_pos = target;
        if (!s_open) {                       /* glide home: unmap      */
            backend_surface_unmap(s_win);
            s_mapped = false;
            s_last_tick = 0;
        }
        return;
    }
    s_pos = anim_exp_approach(s_pos, target, 90.0, (double)elapsed);

    int H = panel_height();
    int y = (int)(0.5 + s_pos * (double)(H + POPOVER_DROP));
    backend_surface_move(s_win, s_x, y);
}

/*
 * popover_panel_changed() — the bar relaid out (icon docked, applet
 * hidden, screen changed) while we are open: follow the new overflow
 * set.  Nothing overflowing anymore closes the strip.
 */
void popover_panel_changed(void)
{
    if (!s_mapped)
        return;

    int w = content_width();
    if (w <= 0) {
        popover_hide();
        return;
    }
    if (w != s_w) {
        s_w = w;
        int ax = panel_overflow_anchor();
        s_x = (ax >= 0 ? ax : sw / 2 - s_w / 2) - POPOVER_PAD;
        if (s_x + s_w > sw - 8)
            s_x = sw - 8 - s_w;
        if (s_x < 8)
            s_x = 8;
        backend_surface_configure(s_win, s_x,
                          (int)(0.5 + s_pos * (double)(panel_height() + POPOVER_DROP)),
                          (unsigned)s_w, (unsigned)s_h);
    }
    popover_paint();
}

/*
 * popover_shutdown() — release the grab and destroy the strip.
 */
void popover_shutdown(void)
{
    if (!s_win)
        return;
    if (s_open)
        backend->ungrab_pointer();
    backend_surface_unmap(s_win);
    backend_surface_destroy(s_win);
    gdraw_forget(s_win);
    s_win = None;
    s_mapped = s_open = false;
    s_pos = 0.0;
}
