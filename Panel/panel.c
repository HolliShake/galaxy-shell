/*
 * panel.c — the top panel bar (Panel/).
 *
 * The panel is a full-width, 36 px tall override-redirect strip at the
 * top of the screen.  This file owns only the bar itself: creating the
 * window, painting its glass background, and routing clicks.  Every
 * piece of content on the bar lives in its own applet file under
 * Applets/ (logo, workspace pills, focused title, tray, clock) and is
 * composed through the g_panel_applets registry in Applets/applets.c.
 *
 * panel_update() is called whenever something changes (focus, clock
 * tick, workspace switch, window title) and repaints everything from
 * scratch — the panel is small enough that partial redraws cost more
 * than they save.
 */
#include "galaxy/galaxy.h"

/*
 * panel_init() — create and map the panel window.
 *
 * The window is override-redirect (no WM manages it — we position and
 * restack it ourselves) and painted entirely by us (background_pixmap
 * None).  When the compositor runs and a 32-bit visual exists it is an
 * ARGB window in composited mode; the panel surface itself stays opaque.
 * Otherwise it inherits the parent visual and also renders opaque.
 */
void panel_init(void)
{
    XSetWindowAttributes attrs;
    attrs.override_redirect = True;          /* unmanaged strip           */
    attrs.event_mask = ExposureMask | ButtonPressMask;   /* redraw + clicks */
    attrs.background_pixmap = None;          /* we paint every pixel ourselves */
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    if (g_composite && g_have_argb) {
        /* composited path: ARGB visual, painted with an opaque surface */
        g_panel_win = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, panel_height(), 0,
                                    32, InputOutput, g_argb_visual,
                                    CWEventMask | CWBackPixmap | CWOverrideRedirect |
                                    CWColormap | CWBorderPixel, &attrs);
    } else {
        /* software path: inherit the screen visual */
        g_panel_win = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, panel_height(), 0,
                                    CopyFromParent, InputOutput, CopyFromParent,
                                    CWEventMask | CWBackPixmap | CWOverrideRedirect,
                                    &attrs);
    }
    XMapWindow(dpy, g_panel_win);
    panel_update();                          /* first full paint */
}

/*
 * panel_resize() — apply a new [panel] height live: move/resize the
 * strip to the new extent and repaint.  The tray host and every
 * applet re-read panel_height() on their next layout pass.
 */
void panel_resize(void)
{
    if (!g_panel_win)
        return;
    XMoveResizeWindow(dpy, g_panel_win, 0, 0, (unsigned)sw,
                      (unsigned)panel_height());
    tray_panel_update();                 /* the tray host follows suit */
    panel_update();
}

/*
 * panel_update() — repaint the whole panel.
 *
 * 1. paints the opaque panel background;
 * 2. walks the applet registry in order, threading a left-to-right
 *    cursor through every draw hook (each applet returns the cursor
 *    where the next one starts).
 */
void panel_update(void)
{
    if (!g_panel_win)
        return;                              /* not created yet */
    Window w = g_panel_win;
    int H = panel_height();

    /* solid surface prevents content behind the panel showing through */
    win_fill(w, pal(PAL_PANEL), 0, 0, sw, H);

    /* lay out every applet left to right; each draw returns the next
     * cursor (centered/right-aligned applets pass it through) */
    int x = 0;
    for (int i = 0; i < g_panel_applet_count; i++)
        x = g_panel_applets[i].draw(w, x);
}

/*
 * panel_click() — route a button press on the panel.
 *
 * Only the left button is interactive.  The applet registry is walked
 * in on-screen order; the first applet whose hit() claims the x
 * coordinate gets its click() run.  Applets without hit hooks (title,
 * tray) are skipped by the null check.
 */
void panel_click(XButtonEvent *ev)
{
    int x = ev->x;                           /* panel-local x coordinate  */
    (void)ev->y;                             /* y is irrelevant on a strip */

    /* buttons 4/5 are wheel scrolls: routed to the hovered applet's
     * wheel hook (the audio applet steps the volume with them). */
    if (ev->button == 4 || ev->button == 5) {
        for (int i = 0; i < g_panel_applet_count; i++) {
            const PanelApplet *a = &g_panel_applets[i];
            if (a->hit && a->wheel && a->hit(x)) {
                a->wheel(ev->button == 4 ? 1 : -1);
                return;
            }
        }
        return;
    }
    if (ev->button != 1)                     /* only the left button acts */
        return;

    for (int i = 0; i < g_panel_applet_count; i++) {
        const PanelApplet *a = &g_panel_applets[i];
        if (a->hit && a->hit(x)) {
            a->click();                      /* run the applet's action */
            return;
        }
    }
}
