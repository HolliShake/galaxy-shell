/*
 * applets.c — the panel applet registry (Applets/).
 *
 * This table is the single source of truth for what sits on the top
 * panel and in which order: Panel/panel.c walks it to draw the bar and
 * to route clicks.  Order here == left-to-right order on screen.
 *
 *   logo   the shared 3x3 launcher button (leftmost)
 *   pills  one workspace pill per desktop
 *   title  the focused window's title, centered (display only)
 *   sysmon    CPU/RAM readout       (right-hand status group)
 *   netstatus LAN/WIFI/BT chips
 *   audio     volume glyph + percent, wheel-adjustable
 *   battery   battery capsule + percent
 *   tray   XEmbed system-tray icons near the right edge
 *   clock  weekday + time, rightmost
 */
#include "applets.h"

/* See include/galaxy/galaxy.h for the PanelApplet contract.  The
 * status applets (sysmon, netstatus, audio, battery) place themselves
 * in the right-hand group, left of the XEmbed tray zone; each can be
 * hidden with its [applets] key. */
const PanelApplet g_panel_applets[] = {
    { "logo",      applet_logo_draw,      applet_logo_hit,
      applet_logo_click,                 nullptr             },
    { "pills",     applet_pills_draw,     applet_pills_hit,
      applet_pills_click,                nullptr             },
    { "title",     applet_title_draw,     nullptr,
      nullptr,                            nullptr             },
    { "sysmon",    applet_sysmon_draw,    applet_sysmon_hit,
      applet_sysmon_click,               nullptr             },
    { "netstatus", applet_netstatus_draw, applet_netstatus_hit,
      applet_netstatus_click,            nullptr             },
    { "audio",     applet_audio_draw,     applet_audio_hit,
      applet_audio_click,                applet_audio_wheel  },
    { "battery",   applet_battery_draw,   applet_battery_hit,
      applet_battery_click,              nullptr             },
    { "tray",      applet_tray_draw,      nullptr,
      nullptr,                            nullptr             },
    { "clock",     applet_clock_draw,     applet_clock_hit,
      applet_clock_click,                nullptr             },
};

/* How many applets are registered — derived so the count can never
 * drift from the table above. */
const int g_panel_applet_count =
    (int)(sizeof g_panel_applets / sizeof g_panel_applets[0]);
