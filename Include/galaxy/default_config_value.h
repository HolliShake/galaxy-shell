/*
 * default_config_value.h — default values for galaxy.conf settings.
 */
#ifndef GALAXY_DEFAULT_CONFIG_VALUE_H
#define GALAXY_DEFAULT_CONFIG_VALUE_H

#define DEFAULT_CONFIG_MATERIAL_BLUR true
#define DEFAULT_CONFIG_MATERIAL_BLUR_STRENGTH 12
#define DEFAULT_CONFIG_MATERIAL_CORNER_RADIUS 16

#define DEFAULT_CONFIG_FONTS_FAMILY "DejaVu Sans"
#define DEFAULT_CONFIG_FONTS_MONO_FAMILY "DejaVu Sans Mono"
#define DEFAULT_CONFIG_FONTS_SIZE 10

#define DEFAULT_CONFIG_ICONS_THEME "MacTahoe-gruvbox"
#define DEFAULT_CONFIG_ICONS_SIZE 24
#define DEFAULT_CONFIG_GTK_THEME "Gruvbox-Orange-Dark"
#define DEFAULT_CONFIG_CURSOR_THEME "Gruvbox-Charcoal"

/* [gtk] — the theme the shell publishes and follows */
#define DEFAULT_CONFIG_GTK_FOLLOW_THEME true

/* [tray] — native GTK menus vs the shell's own canvas */
#define DEFAULT_CONFIG_TRAY_MENU "native"

#define DEFAULT_CONFIG_TASKBAR_ICON_SIZE 44
#define DEFAULT_CONFIG_TASKBAR_RESERVE_AREA false
#define DEFAULT_CONFIG_DISPLAYS_ASK_ON_CONNECT true
#define DEFAULT_CONFIG_DISPLAYS_DEFAULT_ACTION ""
#define DEFAULT_CONFIG_APPLETS_DISPLAYS true

#define DEFAULT_CONFIG_PANEL_HEIGHT 36
/* Glass-bar translucency percent (the macOS/Hyprland frosted bar);
 * with [material] blur on (default) the backdrop is frosted behind
 * it.  0 keeps the classic opaque solid bar. */
#define DEFAULT_CONFIG_PANEL_ALPHA 62

/* [xwayland] — run the XWayland server (legacy X apps + the XEmbed
 * tray island).  false = a pure-Wayland session: no XWayland process,
 * X11 tray/XSETTINGS code stays dormant (graceful no-ops). */
#define DEFAULT_CONFIG_XWAYLAND_ENABLED true
#define DEFAULT_CONFIG_TILING_INNER_GAP 8
#define DEFAULT_CONFIG_TILING_OUTER_GAP 8

/* [animation] */
#define DEFAULT_CONFIG_ANIMATION_ENABLED true
#define DEFAULT_CONFIG_ANIMATION_GENIE_MS 280
#define DEFAULT_CONFIG_ANIMATION_GENIE_BANDS 48
#define DEFAULT_CONFIG_ANIMATION_FADE_MS 200

/* [wallpaper] */
#define DEFAULT_CONFIG_WALLPAPER_MODE "tech"
#define DEFAULT_CONFIG_WALLPAPER_AURORA true
#define DEFAULT_CONFIG_WALLPAPER_STARS 170

/* [compositor] */
#define DEFAULT_CONFIG_COMPOSITOR_FPS_CAP 0
#define DEFAULT_CONFIG_COMPOSITOR_SHADOWS true

/* [panel] */
#define DEFAULT_CONFIG_PANEL_FULLSCREEN_SHOW true

/* [clock] */
#define DEFAULT_CONFIG_CLOCK_DATE_FORMAT "%a %d"
#define DEFAULT_CONFIG_CLOCK_TIME_FORMAT "%H:%M"
#define DEFAULT_CONFIG_CLOCK_CALENDAR true

/* [applets] toggles */
#define DEFAULT_CONFIG_APPLETS_SYSMON true
#define DEFAULT_CONFIG_APPLETS_AUDIO true
#define DEFAULT_CONFIG_APPLETS_BATTERY true

/* [notifications] — the notification-center applet (Sec 6) */
#define DEFAULT_CONFIG_NOTIFICATIONS_SHOW_APPLET true

/* [keyboard] — the layout-indicator applet (Sec 6) */
#define DEFAULT_CONFIG_KEYBOARD_SHOW_APPLET true

/* [wallpaper] custom image mode (Sec 8) */
#define DEFAULT_CONFIG_WALLPAPER_IMAGE ""
#define DEFAULT_CONFIG_WALLPAPER_FIT "cover"

/* [session] — idle lock/blank timeouts in minutes (0 = off) */
#define DEFAULT_CONFIG_SESSION_LOCK_MINUTES 10
#define DEFAULT_CONFIG_SESSION_BLANK_MINUTES 15

/* [audio] */
#define DEFAULT_CONFIG_AUDIO_STEP 5

/* [netpoll] */
#define DEFAULT_CONFIG_NETPOLL_MS 2000

#endif
