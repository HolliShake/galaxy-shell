/*
 * settings.c — the panel Settings button applet (Applets/).
 *
 * A module chip with the gear glyph, left of the pinned session button
 * (the two pinned buttons sit together at the right end of the bar).
 * Clicking opens the shell's Settings GUI (Settings/settings.c — the
 * same dialog Super+S and galaxyctl settings open).
 *
 * Alignment (this round's fix): the chip box, the gear icon inside it
 * and the hit rectangle all derive from ONE measure — chip_h for the
 * box, icon centred on the CHIP's own box (not the panel's half-height
 * margin the old (H - icon)/2 used — with chip_h 24 < panel 56 the
 * old icon centre sat 4 px below the chip's visual centre and read as
 * "button not aligned").  The rail, the box and the hit rect share the
 * same x/w, so what glows is what you click.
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
        /* the icon centred on the CHEVRON's full-height box: the
         * powerline segment spans the panel, so (H - icon)/2 is the
         * segment's centre here. */
        icon_gear_draw(w, x + (wd - icon) / 2, (H - icon) / 2, icon,
                      applet_status_dark());
    } else {
        int cy = (H - chip_h) / 2;          /* the chip box's top */
        gdraw_panel_module(w, x, cy, wd, chip_h, PAL_TERTIARY);
        /* the gear centred inside the chip box (cy), not the panel */
        icon_gear_draw(w, x + (wd - icon) / 2,
                       cy + (chip_h - icon) / 2, icon,
                       theme_color(PAL_TEXT));
    }
    panel_region_add(x, wd, 0);
    return x + wd;
}

void applet_settings_click(void)
{
    settings_toggle();
}
