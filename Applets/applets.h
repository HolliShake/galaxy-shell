/*
 * applets.h — internal contract of the panel applets.
 *
 * Each applet lives in its own file inside Applets/ and registers itself
 * in applets.c.  The struct and semantics are documented in
 * include/galaxy/galaxy.h (PanelApplet); this header only declares the
 * per-applet hooks so applets.c can build the registry.
 *
 * Every applet provides width() (desired on-bar width, 0 = hidden) and
 * draw(w, x) (paint at the layout-assigned cursor; the same hook paints
 * onto the panel window and onto the overflow popover window).
 */
#ifndef GALAXY_APPLETS_H
#define GALAXY_APPLETS_H

#include "galaxy/galaxy.h"

/* Applets/logo.c — shared 3x3 icon, doubles as the launcher button. */
int  applet_logo_width(void);
int  applet_logo_draw(Window w, int x);
bool applet_logo_hit(int px);
void applet_logo_click(void);

/* Applets/pills.c — one pill per workspace, click to switch. */
int  applet_pills_width(void);
int  applet_pills_draw(Window w, int x);
bool applet_pills_hit(int px);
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
bool applet_clock_hit(int px);
void applet_clock_click(void);

/* Applets/sysmon.c — CPU/RAM readout from /proc; click for details. */
int  applet_sysmon_width(void);
int  applet_sysmon_draw(Window w, int x);
bool applet_sysmon_hit(int px);
void applet_sysmon_click(void);

/* Applets/netstatus.c — LAN/WIFI/BT chips from sysfs; click for details. */
int  applet_netstatus_width(void);
int  applet_netstatus_draw(Window w, int x);
bool applet_netstatus_hit(int px);
void applet_netstatus_click(void);

/* Applets/audio.c — volume over pactl (Pulse/PipeWire) or amixer
 * (ALSA); click toggles mute, wheel steps the volume. */
int  applet_audio_width(void);
int  applet_audio_draw(Window w, int x);
bool applet_audio_hit(int px);
void applet_audio_click(void);
void applet_audio_wheel(int up);

/* Applets/battery.c — battery capsule from sysfs; click for details. */
int  applet_battery_width(void);
int  applet_battery_draw(Window w, int x);
bool applet_battery_hit(int px);
void applet_battery_click(void);

#endif /* GALAXY_APPLETS_H */
