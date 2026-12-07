/*
 * logo.c — the panel launcher applet (Applets/).
 *
 * The leftmost element of the panel: the same 3x3 grid launcher button
 * used in the taskbar. A left click opens/closes the run dialog.
 */
#include "applets.h"

/* Hit rectangle for the launcher button, in panel-local coordinates.
 * Refreshed by every draw so clicks always match what is on screen. */
static int s_hit_x, s_hit_w;

/*
 * applet_logo_draw() — paint the shared grid icon and reserve its hit target.
 *
 * The icon is vertically centered with a fixed left inset. The hit
 * rectangle starts at panel x = 0, and the workspace pills follow with
 * a compact gap after the button.
 */
int applet_logo_draw(Window w, int x)
{
    (void)x;                                 /* fixed left inset, see above */
    int H = GALAXY_PANEL_H;                  /* panel height, for centering */

    int size = 28;
    int lx = 14;
    int y = (H - size) / 2;
    win_launcher_icon(w, lx, y, size, size / 4);

    /* the entire logo zone (including the inset) is the launcher button */
    s_hit_x = 0;
    s_hit_w = lx + size;
    return s_hit_w + 8;
}

/*
 * applet_logo_hit() — did a click land on the launcher button?
 * px is the panel-local x coordinate of the press.
 */
bool applet_logo_hit(int px)
{
    return px >= s_hit_x && px <= s_hit_x + s_hit_w;
}

/*
 * applet_logo_click() — toggle the launcher overlay open/closed.
 */
void applet_logo_click(void)
{
    launcher_toggle();
}
