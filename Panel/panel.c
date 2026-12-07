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
 * ARGB window so the glass background can be translucent; otherwise it
 * inherits the parent visual and renders opaque.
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
        /* composited path: 32-bit ARGB glass */
        g_panel_win = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, GALAXY_PANEL_H, 0,
                                    32, InputOutput, g_argb_visual,
                                    CWEventMask | CWBackPixmap | CWOverrideRedirect |
                                    CWColormap | CWBorderPixel, &attrs);
    } else {
        /* software path: inherit the screen visual */
        g_panel_win = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, GALAXY_PANEL_H, 0,
                                    CopyFromParent, InputOutput, CopyFromParent,
                                    CWEventMask | CWBackPixmap | CWOverrideRedirect,
                                    &attrs);
    }
    XMapWindow(dpy, g_panel_win);
    panel_update();                          /* first full paint */
}

/*
 * panel_update() — repaint the whole panel.
 *
 * 1. paints the glass background: translucent panel fill, the aurora
 *    hairline (cyan→violet) along the bottom edge and a subtle 1 px
 *    top highlight;
 * 2. walks the applet registry in order, threading a left-to-right
 *    cursor through every draw hook (each applet returns the cursor
 *    where the next one starts).
 */
void panel_update(void)
{
    if (!g_panel_win)
        return;                              /* not created yet */
    Window w = g_panel_win;
    int H = GALAXY_PANEL_H;

    /* panel glass background: translucent surfaceContainer so the
     * blurred backdrop shows through (frosted Material glass) */
    win_fill(w, pal_alpha(PAL_PANEL, 0xd8), 0, 0, sw, H);
    /* aurora hairline under the bar */
    win_grad(w, 0, H - 2, sw, 2, pal(PAL_CYAN), pal(PAL_VIOLET), true);
    /* faint top edge highlight (onSurface at ~8%) */
    win_fill(w, pal_alpha(PAL_TEXT, 0x14), 0, 0, sw, 1);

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
    if (ev->button != 1)                     /* only the left button acts */
        return;
    int x = ev->x;                           /* panel-local x coordinate  */
    (void)ev->y;                             /* y is irrelevant on a strip */

    for (int i = 0; i < g_panel_applet_count; i++) {
        const PanelApplet *a = &g_panel_applets[i];
        if (a->hit && a->hit(x)) {
            a->click();                      /* run the applet's action */
            return;
        }
    }
}
