/*
 * applets.c — the panel applet registry (Applets/).
 *
 * This table is the single source of truth for what sits on the top
 * panel: which segment each applet belongs to and the order inside
 * that segment.  Panel/panel.c measures every applet, packs the two
 * segments (left / right) into non-overlapping boxes and moves
 * anything that does not fit into the overflow popover.
 *
 *   left    logo   the shared 3x3 launcher button
 *           pills  one workspace pill per desktop
 *   right   sysmon    CPU/RAM readout          (status modules)
 *           audio     volume glyph + percent, wheel-adjustable
 *           battery   battery capsule + percent
           brightness backlight percent + wheel/click
 *           tray      XEmbed system-tray icons (nm-applet, pasystray)
 *           fps       measured compositor tick rate
 *           clock     weekday + time
 *           settings the Settings gear (pinned, beside session)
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
    { "sysmon",    SEG_RIGHT,  false, true, applet_sysmon_width,    applet_sysmon_draw,
      applet_sysmon_click,    nullptr             },
    { "audio",     SEG_RIGHT,  false, true, applet_audio_width,     applet_audio_draw,
      applet_audio_click,     applet_audio_wheel  },
    { "battery",   SEG_RIGHT,  false, true, applet_battery_width,   applet_battery_draw,
      applet_battery_click,   nullptr             },
    { "brightness", SEG_RIGHT,  false, true, applet_brightness_width,
      applet_brightness_draw,    applet_brightness_click,
      applet_brightness_wheel    },
    { "network",   SEG_RIGHT,  false, true, applet_network_width,
      applet_network_draw,    applet_network_click,
      nullptr             },
    { "bluetooth", SEG_RIGHT,  false, true, applet_bluetooth_width,
      applet_bluetooth_draw,    applet_bluetooth_click,
      nullptr             },
    { "mpris",     SEG_RIGHT,  false, true, applet_mpris_width,
      applet_mpris_draw,     applet_mpris_click,
      applet_mpris_wheel    },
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
    { "settings", SEG_RIGHT, true, false, applet_settings_width, applet_settings_draw,
      applet_settings_click,  nullptr             },
    { "session", SEG_RIGHT, true, false, applet_session_width,    applet_session_draw,
      applet_session_click,   nullptr             },
};
/* How many applets are registered — derived so the count can never
 * drift from the table above. */
const int g_panel_applet_count =
    (int)(sizeof g_panel_applets / sizeof g_panel_applets[0]);

static int s_ordered_count;

/*
 * The effective layout table: g_panel_applets reordered by [panel]
 * order (a comma list of applet names, e.g. "logo,pills,clock,audio").
 * Unknown names are ignored; applets not mentioned keep their registry
 * order behind the mentioned ones.  panel.c consumes this view, so the
 * user can re-arrange the bar without touching code.  Reloaded live
 * from config on SIGHUP (panel_update re-measures through it).
 */
/* GALAXY_PANEL_MAX mirrors Panel/panel.c's MAX_APPLETS (the layout
 * state capacity); kept literal so Applets/ does not depend on Panel/.
 * The registry has 17 entries — a capacity of 16 silently DROPPED the
 * LAST one ("session"), so the rightmost pinned button was the Settings
 * gear and clicking it opened GalaxySettings instead of the session
 * menu.  24 leaves room to grow.
 */
#define GALAXY_PANEL_MAX 24
static const PanelApplet *ordered[GALAXY_PANEL_MAX];
static bool ordered_ready;

const PanelApplet *const *panel_applets_ordered(int *count)
{
    if (!ordered_ready) {
        const PanelApplet *src = g_panel_applets;
        int n = g_panel_applet_count;
        if (n > GALAXY_PANEL_MAX)
            n = GALAXY_PANEL_MAX;
        int used[GALAXY_PANEL_MAX] = {0};
        int n_ordered = 0;

        const char *spec = cfg_str("panel.order", "");
        if (spec && *spec) {
            char list[192];
            snprintf(list, sizeof list, "%s", spec);
            char *save = nullptr;
            for (char *tok = strtok_r(list, ", \t", &save); tok;
                 tok = strtok_r(nullptr, ", \t", &save)) {
                if (n_ordered >= n)
                    break;
                for (int i = 0; i < n; i++) {
                    if (used[i] || strcmp(g_panel_applets[i].name, tok))
                        continue;
                    used[i] = true;
                    ordered[n_ordered++] = &src[i];
                    break;              /* first match wins           */
                }
            }
        }
        for (int i = 0; i < n; i++)     /* the unmentioned follow     */
            if (!used[i])
                ordered[n_ordered++] = &src[i];
        for (int i = n_ordered; i < GALAXY_PANEL_MAX; i++)
            ordered[i] = nullptr;
        s_ordered_count = n_ordered;
        ordered_ready = true;
    }
    if (count)
        *count = s_ordered_count;
    return ordered;
}

/* Config reload: [panel] order may have changed. */
void panel_applets_order_refresh(void)
{
    ordered_ready = false;
}

/* View accessor used by Panel/panel.c (index into the ordered view). */
const PanelApplet *panel_applets_view_at(int index)
{
    int n = 0;
    panel_applets_ordered(&n);
    if (index < 0 || index >= n || index >= GALAXY_PANEL_MAX)
        return nullptr;
    return ordered[index];
}
