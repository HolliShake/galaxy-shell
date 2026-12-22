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
 * Two fixes over the original:
 *   - the Cairo canvas is resized (gdraw_resize) to the strip's real
 *     extent on every (re)show; a canvas still sized 1x1 never
 *     painted the applets, which is why an overflowed nm-applet zone
 *     looked empty (bug [1]: "not properly rendered").
 *   - hover feedback: while the pointer is inside the strip, the
 *     hovered applet gets the same eased glow the bar gives it, kept
 *     in the popover's own window-local coordinates so the chip draws
 *     exactly under the applet it belongs to (bug [2]: the old
 *     popover-local rectangles leaked into the bar's hover table and
 *     the button/glow drew misaligned).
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
#include "../Applets/applets.h"

#define POPOVER_PAD  12     /* horizontal padding around the applets */
#define POPOVER_DROP  4     /* gap between the bar and the open strip */

/* State. */
static Window s_win;              /* the strip window (ARGB glass)    */
static bool   s_open;             /* sliding out or fully out?        */
static bool   s_mapped;           /* window mapped?                   */
static double s_pos;              /* 0 = tucked behind the bar, 1 = out */
static int    s_x, s_w, s_h;      /* current geometry                 */
static unsigned long s_last_tick; /* animation clock                  */

/* Per-applet popover hover state (window-local coordinates). */
#define POPOVER_MAX 16
static double s_hover[POPOVER_MAX];       /* eased glow 0..1         */
static double s_hover_target[POPOVER_MAX];
static int    s_hover_x0[POPOVER_MAX];    /* on-strip glow rect      */
static int    s_hover_x1[POPOVER_MAX];
static double s_glow[POPOVER_MAX];       /* the paint-time value     */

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
    int w = 0, n = 0, prev = -1;
    for (int i = 0; i < g_panel_applet_count; i++) {
        if (!panel_applet_overflows(i))
            continue;
        int ww = g_panel_applets[i].width ? g_panel_applets[i].width() : 0;
        if (!ww)
            continue;                        /* hidden by config        */
        if (n)
            w += applet_status_gap(prev, i);
        w += ww;
        n++;
        prev = i;
    }
    if (!n)
        return 0;
    return w + 2 * POPOVER_PAD;
}

/* Clamp a registry index into the per-applet popover arrays. */
static int pidx(int i)
{
    return i >= 0 && i < POPOVER_MAX ? i : -1;
}

/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

/*
 * popover_paint() — repaint the strip into its Cairo double buffer
 * and blit once: a rounded glass surface (the compositor frosts the
 * backdrop behind it) with the overflowed applets at their cursor,
 * exactly like a slice of the bar.  The applets register their hit
 * rectangles into the shared region table for this window, and the
 * per-applet glow rectangles are collected from those registrations
 * (window-local, so the hover chip lands under the applet itself).
 */
void popover_paint(void)
{
    if (!s_mapped)
        return;

    int H = panel_height();
    s_h = H;                                 /* same row height as bar */

    for (int i = 0; i < POPOVER_MAX; i++)
        s_hover_x0[i] = s_hover_x1[i] = 0;    /* reseeded per paint */

    panel_region_begin(s_win);
    /* the frosted-blur backdrop rides under the strip's glass — the
     * [2] fix: the strip was ARGB glass with no frost, so on a bright
     * desktop it read as a flat bar.  The rect follows the strip's
     * current open position (the slide moves it every tick). */
    if (g_composite && g_have_argb) {
        int fy = (int)(0.5 + s_pos * (double)(H + POPOVER_DROP));
        /* the strip's own 12 px corner radius, so the frost behind it
         * is clipped to the same rounded shape */
        compositor_set_glass_radius(s_win, s_x, fy, s_w, s_h, 12);
    }
    /* the strip's glass is the UNIFIED veil (theme_glass_veil): the
     * sheet's panel colour at the one shared 0xb4 level, same as the
     * bar, the dock and every popover. */
    gdraw_round_rect(s_win, theme_glass_veil(),
                     theme_color_alpha(PAL_PRIMARY, 0x80),
                     0, 0, s_w, s_h, 12);

    int cursor = POPOVER_PAD;
    int prev = -1;
    bool run_open = true;                   /* any status applet yet? */
    for (int i = 0; i < g_panel_applet_count; i++) {
        if (!panel_applet_overflows(i))
            continue;
        if (prev >= 0)                       /* gap before every later  */
            cursor += applet_status_gap(prev, i);
        if (g_panel_applets[i].status_applet) {
            applet_status_run_first(run_open);
            /* the run continues only when the very next overflowed
             * applet is also a status applet */
            bool closer = true;
            for (int j = i + 1; j < g_panel_applet_count; j++) {
                if (!panel_applet_overflows(j))
                    continue;
                closer = !g_panel_applets[j].status_applet;
                break;
            }
            applet_status_run_last(closer);
            run_open = false;
        } else {
            run_open = true;                /* module broke the run   */
        }
        panel_region_applet(i);
        int p = pidx(i);
        int x0 = cursor - 2;
        cursor = g_panel_applets[i].draw(s_win, cursor);
        prev = i;
        if (p >= 0) {                        /* glow rect for the applet */
            s_hover_x0[p] = x0 < cursor - 10 ? x0 : cursor - 12;
            s_hover_x1[p] = cursor - 8;
        }
    }
    /* hover glow over the strip's own applets (the bar's paint uses
     * the same recipe in Panel/panel.c) */
    for (int p = 0; p < POPOVER_MAX; p++) {
        double glow = s_glow[p];
        if (glow <= 0.02 || s_hover_x1[p] <= s_hover_x0[p])
            continue;
        GalaxyColor tint = gcolor(255, 255, 255, (int)(0x20 * glow));
        gdraw_round_rect(s_win, tint, (GalaxyColor){0},
                         s_hover_x0[p], 2, s_hover_x1[p] - s_hover_x0[p],
                         H - 4, 6);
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
                                          GEM_EXPOSE | GEM_PRESS |
                                          GEM_MOTION | GEM_LEAVE,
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

    /*
     * The canvas must match the window: a 1x1 creation-time canvas
     * never grows on its own, so the applets painted into a buffer
     * smaller than the strip and the popover rendered empty (bug [1]).
     */
    backend_surface_configure(s_win, s_x, 0, (unsigned)s_w, (unsigned)s_h);
    gdraw_resize(s_win, s_w, s_h);
    gdraw_clear(s_win);

    for (int i = 0; i < POPOVER_MAX; i++) {   /* fresh hover state */
        s_hover[i] = 0.0;
        s_hover_target[i] = 0.0;
        s_glow[i] = 0.0;
    }

    s_pos = 0.0;                             /* tucked behind the bar  */
    backend_surface_map(s_win);
    backend_surface_raise(s_win);
    wm_restack_panel();                      /* the bar and the tray host
                                              * stay above the strip      */
    s_mapped = true;
    s_open = true;

    /* menu-style grab: outside presses dismiss, inside ones act */
    backend->grab_pointer(s_win, GEM_PRESS | GEM_RELEASE | GEM_MOTION);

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
        compositor_clear_glass(s_win);       /* drop the frost too    */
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

/*
 * popover_motion() — the pointer moved inside the strip while it
 * holds the grab: retarget the per-applet hover glow and repaint the
 * old and new applets' rectangles only.  All coordinates are
 * window-local, so the glow draws under the applet the pointer is
 * actually over (bug [2]).
 */
void popover_motion(const GalaxyPointerEvent *ev)
{
    if (!s_mapped || ev->window != s_win)
        return;

    int applet = -1, action = 0;
    if (panel_region_lookup(s_win, ev->x, ev->y, &applet, &action) &&
            applet >= 0 && g_panel_applets[applet].click == nullptr)
        applet = -1;                 /* display-only: no glow either */

    int previous = -1;
    for (int i = 0; i < g_panel_applet_count; i++) {
        int p = pidx(i);
        if (p < 0)
            continue;
        if (s_hover_target[p] > 0.0)
            previous = p;
        s_hover_target[p] = (i == applet) ? 1.0 : 0.0;
    }
    int target = pidx(applet);
    if (target != previous) {
        if (target >= 0 && s_hover[target] < 0.15)
            s_hover[target] = 0.15;          /* instantly perceivable */
        popover_paint();                     /* full repaint: cheap, and
                                              * the glow is a fresh rect */
    }
}

/* The pointer left the strip (grab still held): fade the glows out. */
void popover_leave(void)
{
    for (int p = 0; p < POPOVER_MAX; p++)
        s_hover_target[p] = 0.0;
}

/* ------------------------------------------------------------------ */
/* Animation + lifecycle hooks                                         */
/* ------------------------------------------------------------------ */

/*
 * popover_tick() — advance the slide every main-loop pass: the window
 * glides between y=0 (fully tucked behind the bar) and its open
 * position just below the bar, with the shared exponential approach
 * so the speed is frame-rate independent and the stop is soft.  The
 * hover glow eases with the same clock; a moved glow repaints the
 * strip (it is one row tall).
 */
void popover_tick(void)
{
    if (s_mapped) {
        unsigned long now = now_ms();
        unsigned long elapsed = s_last_tick ? now - s_last_tick : 16;
        s_last_tick = now;
        if (elapsed > 100)
            elapsed = 100;

        double target = s_open ? 1.0 : 0.0;
        if (fabs(target - s_pos) < 0.004) {
            s_pos = target;
            if (!s_open) {                   /* glide home: unmap      */
                compositor_clear_glass(s_win);   /* and drop the frost */
                backend_surface_unmap(s_win);
                s_mapped = false;
                s_last_tick = 0;
            }
        } else {
            s_pos = anim_exp_approach(s_pos, target, 90.0,
                                      (double)elapsed);
            int H = panel_height();
            int y = (int)(0.5 + s_pos * (double)(H + POPOVER_DROP));
            backend_surface_move(s_win, s_x, y);
        }

        /* hover glow easing, same recipe as the bar's panel_tick() */
        if (s_mapped) {
            bool glowed = false;
            for (int p = 0; p < POPOVER_MAX; p++) {
                if (fabs(s_hover[p] - s_hover_target[p]) < 0.01) {
                    s_hover[p] = s_hover_target[p];
                } else {
                    s_hover[p] = anim_exp_approach(
                        s_hover[p], s_hover_target[p], 120.0,
                        (double)elapsed);
                    glowed = true;
                }
                s_glow[p] = s_hover[p];
            }
            if (glowed)
                popover_paint();
        }
        return;
    }

    /* not mapped: still advance the clock so a re-show starts clean */
    s_last_tick = 0;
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
        gdraw_resize(s_win, s_w, s_h);       /* canvas follows the window */
        gdraw_clear(s_win);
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
    compositor_clear_glass(s_win);       /* drop the strip's frost */
    backend_surface_unmap(s_win);
    backend_surface_destroy(s_win);
    gdraw_forget(s_win);
    s_win = None;
    s_mapped = s_open = false;
    s_pos = 0.0;
}
