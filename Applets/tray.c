/*
 * tray.c — the decorative tray applet (Applets/).
 *
 * A stand-in for a system tray: three tiny stars (violet, cyan, pink)
 * at the right end of the panel, just left of the clock.  Purely
 * decorative — no hit/click, no functionality yet.
 */
#include "applets.h"

/* Star radius in pixels; matches the historic TRAY_DOT_R constant. */
#define TRAY_DOT_R 3

/*
 * applet_tray_draw() — paint the three tray stars.
 *
 * Right-aligned: the group is pinned at (screen width - 176), a fixed
 * offset that leaves room for the clock to its right.  Ignores and
 * returns the incoming cursor unchanged — the tray reserves its space
 * from the right edge, not from the left one.
 */
int applet_tray_draw(Window w, int x)
{
    int H = GALAXY_PANEL_H;                  /* panel height, for centering */

    int dx = sw - 176;                       /* group anchor near right edge */
    win_diamond(w, dx, H / 2, TRAY_DOT_R, pal(PAL_SECONDARY));
    win_diamond(w, dx + 12, H / 2, TRAY_DOT_R, pal(PAL_PRIMARY));
    win_diamond(w, dx + 24, H / 2, TRAY_DOT_R, pal(PAL_TERTIARY));
    return x;                                /* consumes no left-side space */
}
