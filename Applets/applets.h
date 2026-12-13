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

/* Applets/title.c — centered focused-window title (display only). */
int  applet_title_width(void);
int  applet_title_draw(Window w, int x);

/* Applets/tray.c — XEmbed system-tray host. */
int  applet_tray_width(void);
int  applet_tray_draw(Window w, int x);

/* Applets/clock.c — date + clock, click for a full-date OSD popup. */
int  applet_clock_width(void);
int  applet_clock_draw(Window w, int x);
void applet_clock_click(void);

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

/* Applets/session.c — the session menu button (rightmost, pinned). */
int  applet_session_width(void);
int  applet_session_draw(Window w, int x);
void applet_session_click(void);

#endif
