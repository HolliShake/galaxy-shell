/*
 * session.c — the panel's session-menu button.
 */
#include "applets.h"
#include "../Icons/internal/icons.h"

/* Screen x of the button, remembered by draw() so the dropdown can be
 * anchored under it. */
static int s_hit_x, s_hit_w;

int applet_session_width(void)
{
    return 2 * applet_status_pad() + 16;
}

int applet_session_draw(Window w, int x)
{
    int height = panel_height();
    int wd = applet_session_width();
    int icon_size = 16;
    int chip_h = 24;

    /* One geometry: chip box, icon and hit rect all derive from the
     * same measure, so the button is centered in its slot and never
     * overhangs into a neighbour (the notify-bell rule). */
    gdraw_panel_module(w, x, (height - chip_h) / 2, wd, chip_h,
                       PAL_PRIMARY);
    icon_session_draw(w, x + (wd - icon_size) / 2,
                      (height - icon_size) / 2, icon_size,
                      theme_color(PAL_TEXT));

    s_hit_x = x;
    s_hit_w = wd;
    panel_region_add(x, wd, 0);
    return x + wd;
}

void applet_session_click(void)
{
    session_menu_toggle(s_hit_x, s_hit_w);
}
