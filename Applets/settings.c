/*
 * settings.c — the panel Settings button applet (Applets/).
 *
 * A module chip with the gear glyph, left of the pinned session button
 * (the two pinned buttons sit together at the right end of the bar).
 * Clicking opens the shell's Settings GUI (Settings/settings.c — the
 * same dialog Super+S and galaxyctl settings open).
 *
 * Geometry follows the notify-bell rule: the painted chip, the hit
 * rectangle and the reported width all derive from ONE measure, so the
 * chip can never overhang its slot into a neighbour again.
 */
#include "applets.h"
#include "../Icons/internal/icons.h"

/* One measure for the painted chip, the hit region and the slot. */
static int chip_w(void)
{
    return 2 * applet_status_pad() + 16;
}

int applet_settings_width(void)
{
    return chip_w();
}

int applet_settings_draw(Window w, int x)
{
    int H = panel_height();
    int wd = chip_w();
    int icon = 16;
    int chip_h = 24;

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, wd, PAL_TERTIARY, true, true);
        icon_gear_draw(w, x + (wd - icon) / 2, (H - icon) / 2, icon,
                      applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - chip_h) / 2, wd, chip_h,
                           PAL_TERTIARY);
        icon_gear_draw(w, x + (wd - icon) / 2, (H - icon) / 2, icon,
                       theme_color(PAL_TEXT));
    }
    panel_region_add(x, wd, 0);
    return x + wd;
}

void applet_settings_click(void)
{
    settings_toggle();
}
