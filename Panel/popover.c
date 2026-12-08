/*
 * popover.c — the panel overflow popover (Panel/).
 *
 * When a panel segment cannot fit all of its applets the layout
 * engine (Panel/panel.c) moves the innermost ones here, system-tray
 * style: the bar shows a small chevron chip and this popover renders
 * the hidden applets in a glass strip that slides out below the bar.
 *
 * The same applet hooks serve both surfaces — draw(w, x) paints onto
 * whichever window hands it a cursor, so an applet in the popover is
 * fully interactive (clicks, the audio applet's wheel) exactly as it
 * would be on the bar.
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
 * popover_paint() — repaint the strip: a rounded glass surface (the
 * compositor frosts the backdrop behind it) with the overflowed
 * applets at their cursor, exactly like a slice of the bar.
 */
void popover_paint(void)
{
    if (!s_mapped)
        return;

    int H = panel_height();
    s_h = H;                                 /* same row height as bar */

    win_rounded(s_win, pal_alpha(PAL_PANEL, 0xf2), pal_alpha(PAL_PRIMARY, 0xb4),
                0, 0, s_w, s_h, 12);

    int cursor = POPOVER_PAD;
    for (int i = 0; i < g_panel_applet_count; i++) {
        if (!panel_applet_overflows(i))
            continue;
        cursor = g_panel_applets[i].draw(s_win, cursor) + 8;
    }
}

/* ------------------------------------------------------------------ */
/* Window lifecycle                                                    */
/* ------------------------------------------------------------------ */

/*
 * create_window() — (re)create the strip as an ARGB override-redirect
 * window when a compositor is available, or a plain visual otherwise.
 * Created once, resized to the content on every open.
 */
static void create_window(void)
{
    if (s_win)
        return;

    XSetWindowAttributes attrs;
    attrs.override_redirect = True;
    attrs.event_mask = ExposureMask | ButtonPressMask;
    attrs.background_pixmap = None;
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    if (g_composite && g_have_argb) {
        s_win = XCreateWindow(dpy, root, 0, 0, 1, 1, 0, 32, InputOutput,
                              g_argb_visual,
                              CWEventMask | CWBackPixmap | CWOverrideRedirect |
                              CWColormap | CWBorderPixel, &attrs);
    } else {
        s_win = XCreateWindow(dpy, root, 0, 0, 1, 1, 0, CopyFromParent,
                              InputOutput, CopyFromParent,
                              CWEventMask | CWBackPixmap | CWOverrideRedirect,
                              &attrs);
    }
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
    XMoveResizeWindow(dpy, s_win, s_x, 0, (unsigned)s_w, (unsigned)s_h);
    XMapWindow(dpy, s_win);
    XRaiseWindow(dpy, s_win);
    if (g_panel_win)
        XRaiseWindow(dpy, g_panel_win);      /* the bar stays on top   */
    s_mapped = true;
    s_open = true;

    /* menu-style grab: outside presses dismiss, inside ones act */
    XGrabPointer(dpy, s_win, False,
                 ButtonPressMask | ButtonReleaseMask,
                 GrabModeAsync, GrabModeAsync, None, None, CurrentTime);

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
    XUngrabPointer(dpy, CurrentTime);
    if (!g_composite) {                      /* no smooth path: snap   */
        XUnmapWindow(dpy, s_win);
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
 * popover_button() — route a press while the popover holds the grab.
 * Releases are ignored: the release of the very click that opened the
 * popover also arrives here (with coordinates above the strip) and
 * must not dismiss it.  Wheel events (buttons 4/5) go to the hovered
 * applet's wheel hook; a left press inside the strip goes to the
 * applet whose hit() matches (and then dismisses, like a tray menu);
 * any press outside the strip dismisses without acting.
 */
void popover_button(XButtonEvent *ev)
{
    if (!s_mapped || ev->type != ButtonPress)
        return;
    int x = ev->x;

    if (ev->button == 4 || ev->button == 5) {
        for (int i = 0; i < g_panel_applet_count; i++) {
            const PanelApplet *a = &g_panel_applets[i];
            if (!panel_applet_overflows(i) || !a->hit || !a->wheel)
                continue;
            if (a->hit(x)) {
                a->wheel(ev->button == 4 ? 1 : -1);
                return;
            }
        }
        return;
    }
    if (ev->button != 1)
        return;

    /* outside the strip (or above it, i.e. on the bar): dismiss */
    if (x < 0 || x >= s_w || ev->y < 0 || ev->y >= s_h) {
        popover_hide();
        return;
    }

    for (int i = 0; i < g_panel_applet_count; i++) {
        const PanelApplet *a = &g_panel_applets[i];
        if (!panel_applet_overflows(i) || !a->hit)
            continue;
        if (a->hit(x)) {
            a->click();
            popover_hide();                  /* tray menus close on act */
            return;
        }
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
            XUnmapWindow(dpy, s_win);
            s_mapped = false;
            s_last_tick = 0;
        }
        return;
    }
    s_pos = anim_exp_approach(s_pos, target, 90.0, (double)elapsed);

    int H = panel_height();
    int y = (int)(0.5 + s_pos * (double)(H + POPOVER_DROP));
    XMoveWindow(dpy, s_win, s_x, y);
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
        XMoveResizeWindow(dpy, s_win, s_x,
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
        XUngrabPointer(dpy, CurrentTime);
    XUnmapWindow(dpy, s_win);
    XDestroyWindow(dpy, s_win);
    s_win = None;
    s_mapped = s_open = false;
    s_pos = 0.0;
}
