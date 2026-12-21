/*
 * applets.h — internal contract of the panel applets.
 *
 * Each applet lives in its own file inside Applets/ and registers itself
 * in applets.c.  The struct and semantics are documented in
 * Include/galaxy/galaxy.h (PanelApplet); this header only declares the
 * per-applet hooks so applets.c can build the registry.
 *
 * Every applet provides width() (desired on-bar width, 0 = hidden) and
 * draw(w, x) (paint at the layout-assigned cursor, through the Cairo
 * canvas; the same hook paints onto the panel window and onto the
 * overflow popover window, and registers its clickable rectangles with
 * panel_region_add()).
 */
#ifndef GALAXY_APPLETS_H
#define GALAXY_APPLETS_H

#include "galaxy/galaxy.h"
#include "galaxy/draw.h"

/* Applets/logo.c — shared 3x3 icon, doubles as the launcher button. */
int  applet_logo_width(void);
int  applet_logo_draw(Window w, int x);
void applet_logo_click(void);

/* Applets/pills.c — one pill per workspace, click to switch. */
int  applet_pills_width(void);
int  applet_pills_draw(Window w, int x);
void applet_pills_click(void);

/* Applets/tray.c — XEmbed system-tray host. */
int  applet_tray_width(void);
int  applet_tray_draw(Window w, int x);

/* Applets/clock.c — date + clock, click for the calendar popup (or the
 * full-date OSD popup when [clock] calendar = false). */
int  applet_clock_width(void);
int  applet_clock_draw(Window w, int x);
void applet_clock_click(void);

/* Applets/notify.c — notification center: bell chip + DND toggle +
 * notification history popup (Sec 6). */
int  applet_notify_width(void);
int  applet_notify_draw(Window w, int x);
void applet_notify_click(void);
void notify_popup_toggle(void);
bool notify_popup_is_window(GWindow w);
void notify_popup_button(const GalaxyPointerEvent *event);
void notify_popup_expose(GWindow w);
void notify_applet_shutdown(void);

/* Applets/calendar.c — the month-calendar popup on the clock applet. */
void calendar_toggle(int anchor_x, int anchor_w);
bool calendar_is_window(GWindow w);
void calendar_button(const GalaxyPointerEvent *event);
void calendar_expose(GWindow w);
void calendar_shutdown(void);

/* Applets/kbd.c — keyboard layout indicator (XKB group badge). */
int  applet_kbd_width(void);
int  applet_kbd_draw(Window w, int x);
void applet_kbd_click(void);

/* Applets/sysmon.c — CPU/RAM readout from /proc; click for details. */
int  applet_sysmon_width(void);
int  applet_sysmon_draw(Window w, int x);
void applet_sysmon_click(void);

/* Applets/fps.c — measured compositor frame rate. */
int  applet_fps_width(void);
int  applet_fps_draw(Window w, int x);

/* Applets/audio.c — volume over pactl (Pulse/PipeWire) or amixer
 * (ALSA); click toggles mute, wheel steps the volume. */
int  applet_audio_width(void);
int  applet_audio_draw(Window w, int x);
void applet_audio_click(void);
void applet_audio_wheel(int up);

/* Applets/displays.c — multiple display monitor applet. */
int  applet_displays_width(void);
int  applet_displays_draw(Window w, int x);
void applet_displays_click(void);

/* Applets/battery.c — battery capsule from sysfs; click for details. */
int  applet_battery_width(void);
int  applet_battery_draw(Window w, int x);
void applet_battery_click(void);

/* Applets/status.c — shared styling of the right-segment status
 * modules (module chips vs powerline chevron segments). */
bool applet_status_powerline(void);       /* [panel] status_style on?  */
int  applet_status_chevron_depth(void);   /* head/tail slant, 10..16   */
int  applet_status_pad(void);             /* inner horizontal padding  */
GalaxyColor applet_status_dark(void);     /* ink on bright fills       */
int  applet_status_chevron(Window w, int x, int wd, PalId accent,
                           bool first, bool last);  /* one segment    */
void applet_status_chevron_overlay(Window w, int x, int wd,
                                   GalaxyColor color, bool first, bool last);
int  applet_status_baseline(GFont *font, int y, int height);
int  applet_status_gap(int a, int b);     /* layout gap between two    */
void applet_status_run_first(bool first); /* draw ctx: run opener?     */
void applet_status_run_last(bool last);   /* draw ctx: run closer?     */
bool applet_status_is_first(void);        /* read the draw ctx flag    */

/* Applets/session.c — the session menu button (rightmost, pinned). */
int  applet_session_width(void);
int  applet_session_draw(Window w, int x);
void applet_session_click(void);

/* Applets/settings.c — the Settings gear button, pinned beside the
 * session button (opens the Settings GUI). */
int  applet_settings_width(void);
int  applet_settings_draw(Window w, int x);
void applet_settings_click(void);

#endif

/* Applets/brightness.c — backlight percent; wheel/± and click tiers. */
int  applet_brightness_width(void);
int  applet_brightness_draw(Window w, int x);
void applet_brightness_click(void);
void applet_brightness_wheel(int up);

/* Applets/network.c — NetworkManager state + Wi-Fi strength. */
int  applet_network_width(void);
int  applet_network_draw(Window w, int x);
void applet_network_click(void);

/* Applets/bluetooth.c — BlueZ powered + connected count. */
int  applet_bluetooth_width(void);
int  applet_bluetooth_draw(Window w, int x);
void applet_bluetooth_click(void);

/* Applets/mpris.c — media transport (MPRIS over the session bus). */
int  applet_mpris_width(void);
int  applet_mpris_draw(Window w, int x);
void applet_mpris_click(void);
void applet_mpris_wheel(int up);
void mpris_refresh(void);
