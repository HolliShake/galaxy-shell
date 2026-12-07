/*
 * applets.h — internal contract of the panel applets.
 *
 * Each applet lives in its own file inside Applets/ and registers itself
 * in applets.c.  The struct and semantics are documented in
 * include/galaxy/galaxy.h (PanelApplet); this header only declares the
 * per-applet hooks so applets.c can build the registry.
 */
#ifndef GALAXY_APPLETS_H
#define GALAXY_APPLETS_H

#include "galaxy/galaxy.h"

/* Applets/logo.c — GALAXY logo, doubles as the launcher button. */
int  applet_logo_draw(Window w, int x);
bool applet_logo_hit(int px);
void applet_logo_click(void);

/* Applets/pills.c — one pill per workspace, click to switch. */
int  applet_pills_draw(Window w, int x);
bool applet_pills_hit(int px);
void applet_pills_click(void);

/* Applets/title.c — centered focused-window title (display only). */
int  applet_title_draw(Window w, int x);

/* Applets/tray.c — decorative tray stars (display only). */
int  applet_tray_draw(Window w, int x);

/* Applets/clock.c — date + clock, click for a full-date OSD popup. */
int  applet_clock_draw(Window w, int x);
bool applet_clock_hit(int px);
void applet_clock_click(void);

#endif /* GALAXY_APPLETS_H */
