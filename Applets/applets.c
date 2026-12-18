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
 *   right   sysmon    CPU/RAM readout          (status modules)
 *           audio     volume glyph + percent, wheel-adjustable
 *           battery   battery capsule + percent
 *           tray      XEmbed system-tray icons (nm-applet, pasystray)
 *           fps       measured compositor tick rate
 *           clock     weekday + time
 *           session   sleep / logout / shutdown menu, rightmost
 *
 * Order inside a segment is the on-screen order.  When the right
 * segment must shed applets into the popover it sheds from the front
 * of this list (sysmon first), so the tray, clock and FPS — the parts
 * every user expects at the right edge — stay on the bar.
 */
#include "applets.h"

/* See Include/galaxy/galaxy.h for the PanelApplet contract.  Status
 * applets can be hidden with their [applets] key (their width hook
 * then reports 0 and they drop out of the layout). */
const PanelApplet g_panel_applets[] = {
    { "logo", SEG_LEFT, false, false, applet_logo_width,      applet_logo_draw,
      applet_logo_click,      nullptr             },
    { "pills", SEG_LEFT, false, false, applet_pills_width,     applet_pills_draw,
      applet_pills_click,     nullptr             },
    { "title", SEG_CENTER, false, false, applet_title_width,     applet_title_draw,
      nullptr,                nullptr             },
    { "sysmon",    SEG_RIGHT,  false, true, applet_sysmon_width,    applet_sysmon_draw,
      applet_sysmon_click,    nullptr             },
    { "audio",     SEG_RIGHT,  false, true, applet_audio_width,     applet_audio_draw,
      applet_audio_click,     applet_audio_wheel  },
    { "battery",   SEG_RIGHT,  false, true, applet_battery_width,   applet_battery_draw,
      applet_battery_click,   nullptr             },
    { "displays",  SEG_RIGHT,  false, true, applet_displays_width,  applet_displays_draw,
      applet_displays_click,  nullptr             },
    { "tray", SEG_RIGHT, true, false, applet_tray_width,      applet_tray_draw,
      nullptr,                nullptr             },
    { "fps",       SEG_RIGHT,  false, true, applet_fps_width,       applet_fps_draw,
      nullptr,                nullptr             },
    { "kbd",       SEG_RIGHT,  false, true, applet_kbd_width,       applet_kbd_draw,
      applet_kbd_click,       nullptr             },
    { "notify",    SEG_RIGHT,  true,  true, applet_notify_width,    applet_notify_draw,
      applet_notify_click,    nullptr             },
    { "clock",     SEG_RIGHT,  false, true, applet_clock_width,     applet_clock_draw,
      applet_clock_click,     nullptr             },
    { "session", SEG_RIGHT, true, false, applet_session_width,    applet_session_draw,
      applet_session_click,   nullptr             },
};

/* How many applets are registered — derived so the count can never
 * drift from the table above. */
const int g_panel_applet_count =
    (int)(sizeof g_panel_applets / sizeof g_panel_applets[0]);
