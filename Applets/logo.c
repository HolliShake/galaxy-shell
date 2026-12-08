/*
 * logo.c — the panel launcher applet (Applets/).
 *
 * The leftmost element of the panel: the same 3x3 grid launcher button
 * used in the taskbar. A left click opens/closes the run dialog.
 * Lays out at whatever cursor the segment layout hands it.
 */
#include "applets.h"
#include "../Icons/internal/icons.h"

/* Hit rectangle in window-local coordinates; refreshed by every draw
 * so clicks always match what is on screen. */
static int s_hit_x, s_hit_w;

int applet_logo_width(void)
{
    return 28;                                /* the icon square          */
}

/*
 * applet_logo_draw() — paint the shared grid icon at the incoming
 * cursor and reserve its hit target around it.
 */
int applet_logo_draw(Window w, int x)
{
    int H = panel_height();                  /* panel height, for centering */
    int size = applet_logo_width();
    int y = (H - size) / 2;
    icon_launcher_draw(w, x, y, size, size / 4);

    s_hit_x = x - 4;                          /* a little slop either side */
    s_hit_w = size + 8;
    return x + size;
}

/*
 * applet_logo_hit() — did a click land on the launcher button?
 * px is the window-local x coordinate of the press.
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
