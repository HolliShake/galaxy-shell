/*
 * session.c — the panel's session-menu button.
 *
 * Alignment (this round's fix, same as the settings gear): the chip
 * box, the glyph inside it and the hit rectangle all derive from ONE
 * measure; the glyph is centred on the CHIP's own box (the old
 * (height - icon)/2 centred it on the panel, which is 4 px lower than
 * the chip's visual centre when chip_h 24 < panel 56).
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

    int cy = (height - chip_h) / 2;         /* the chip box's top */
    gdraw_panel_module(w, x, cy, wd, chip_h, PAL_PRIMARY);
    /* the glyph centred inside the chip box (cy), not the panel */
    icon_session_draw(w, x + (wd - icon_size) / 2,
                       cy + (chip_h - icon_size) / 2, icon_size,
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
