/*
 * applets.c — the panel applet registry (Applets/).
 *
 * This table is the single source of truth for what sits on the top
 * panel: which segment each applet belongs to and the order inside
 * that segment.  Panel/panel.c measures every applet, packs the three
 * segments (left / center / right) into non-overlapping boxes and
 * moves anything that does not fit into the overflow popover.
 *
 *   left    logo   the shared 3x3 launcher button
 *           pills  one workspace pill per desktop
 *   center  title  the focused window's title (display only)
 *   right   sysmon    CPU/RAM readout          (status group)
 *           netstatus LAN/WIFI/BT chips
 *           audio     volume glyph + percent, wheel-adjustable
 *           battery   battery capsule + percent
 *           tray      XEmbed system-tray icons (never overflows)
 *           clock     weekday + time, rightmost
 *
 * Order inside a segment is the on-screen order.  When the right
 * segment must shed applets into the popover it sheds from the front
 * of this list (sysmon first), so the tray and the clock — the parts
 * every user expects at the right edge — stay on the bar.
 */
#include "applets.h"

/* See include/galaxy/galaxy.h for the PanelApplet contract.  Each
 * applet can be hidden with its [applets] key (its width hook then
 * reports 0 and it drops out of the layout). */
const PanelApplet g_panel_applets[] = {
    { "logo",      SEG_LEFT,   false, applet_logo_width,      applet_logo_draw,
      applet_logo_hit,         applet_logo_click,      nullptr             },
    { "pills",     SEG_LEFT,   false, applet_pills_width,     applet_pills_draw,
      applet_pills_hit,        applet_pills_click,     nullptr             },
    { "title",     SEG_CENTER, false, applet_title_width,     applet_title_draw,
      nullptr,                 nullptr,                nullptr             },
    { "sysmon",    SEG_RIGHT,  false, applet_sysmon_width,    applet_sysmon_draw,
      applet_sysmon_hit,       applet_sysmon_click,    nullptr             },
    { "netstatus", SEG_RIGHT,  false, applet_netstatus_width, applet_netstatus_draw,
      applet_netstatus_hit,    applet_netstatus_click, nullptr             },
    { "audio",     SEG_RIGHT,  false, applet_audio_width,     applet_audio_draw,
      applet_audio_hit,        applet_audio_click,     applet_audio_wheel  },
    { "battery",   SEG_RIGHT,  false, applet_battery_width,   applet_battery_draw,
      applet_battery_hit,      applet_battery_click,   nullptr             },
    { "tray",      SEG_RIGHT,  true,  applet_tray_width,      applet_tray_draw,
      nullptr,                 nullptr,                nullptr             },
    { "clock",     SEG_RIGHT,  false, applet_clock_width,     applet_clock_draw,
      applet_clock_hit,        applet_clock_click,     nullptr             },
};

/* How many applets are registered — derived so the count can never
 * drift from the table above. */
const int g_panel_applet_count =
    (int)(sizeof g_panel_applets / sizeof g_panel_applets[0]);
