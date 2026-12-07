/*
 * applets.c — the panel applet registry (Applets/).
 *
 * This table is the single source of truth for what sits on the top
 * panel and in which order: Panel/panel.c walks it to draw the bar and
 * to route clicks.  Order here == left-to-right order on screen.
 *
 *   logo   the GALAXY wordmark / launcher button (leftmost)
 *   pills  one workspace pill per desktop
 *   title  the focused window's title, centered (display only)
 *   tray   three decorative stars near the right edge (display only)
 *   clock  weekday + time, rightmost
 */
#include "applets.h"

/* See include/galaxy/galaxy.h for the PanelApplet contract. */
const PanelApplet g_panel_applets[] = {
    { "logo",  applet_logo_draw,  applet_logo_hit,  applet_logo_click  },
    { "pills", applet_pills_draw, applet_pills_hit, applet_pills_click },
    { "title", applet_title_draw, nullptr,          nullptr            },
    { "tray",  applet_tray_draw,  nullptr,          nullptr            },
    { "clock", applet_clock_draw, applet_clock_hit, applet_clock_click },
};

/* How many applets are registered — derived so the count can never
 * drift from the table above. */
const int g_panel_applet_count =
    (int)(sizeof g_panel_applets / sizeof g_panel_applets[0]);
