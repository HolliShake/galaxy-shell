/*
 * galaxy.h — GalaxyShell internal header: the module contract.
 *
 * GalaxyShell is a galaxy-themed desktop shell written from scratch in
 * C23 — a native Wayland compositor on wlroots (Backend/backend_wayland.c),
 * one process, one event loop, no GTK or Qt shell runtime.  The visual
 * identity is **Gruvbox colors with Material-inspired surfaces**: fixed
 * dark palette, typography and shapes, frosted-glass blur, plus the
 * procedural static nebula wallpaper and aurora curtains.
 *
 * XWayland (wlroots) keeps legacy X11 apps alive and hosts the XEmbed
 * system-tray protocol (Applets/tray.c), which is why a handful of X
 * types remain visible in shared signatures — the display server this
 * shell runs on, however, is pure wlroots.
 *
 * Configuration (galaxy.conf, XDG paths — see Common/config.c and
 * galaxy.conf.example) controls the fonts, color scheme, blur and window
 * corner radius. Application icons follow the
 * freedesktop.org Icon Theme Specification (Common/icontheme.c).
 *
 * Directory map:
 *   Include/galaxy/  this header — every cross-module type and function
 *   Common/          global state, theme engine, config, icon themes, util
 *   Compositor/      wlroots scene compositor + procedural wallpaper
 *   Window/          window manager core, frames, tiling
 *   Panel/           the top panel bar (window + layout container)
 *   Applets/         the individual panel applets (logo, pills, title,
 *                    tray, clock) and their registry
 *   Icons/internal/  pure-C reusable bitmap and panel/taskbar icon renderers
 *   Taskbar/         floating Material dock: app icons, hover scaling,
 *                    running indicators, minimize/restore animation
 *   Launcher/        .desktop scanner + full-screen run dialog
 *   OSD/             notification bubbles, workspace/alt-tab pills
 *   Tools/           galaxy-screenshot, galaxy-test (test harness)
 *   Tests/           smoke.sh — headless wlroots run with screenshots
 *
 * Include order note: this header includes the C runtime once so modules
 * stay lean; it is safe to include everywhere.
 */
#ifndef GALAXY_GALAXY_H
#define GALAXY_GALAXY_H

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>

#include "default_config_value.h"
#include "galaxy/backend.h"    /* GWindow, GalaxyEvent, surfaces, backend */

/* The XWayland connection's types stay visible in a few shared
 * signatures (XRenderColor is the palette type, Window/Time are
 * opaque handles on the tray path); the Xlib Display itself only
 * exists while XWayland runs (Applets/tray.c, Backend/xwayland.c). */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/extensions/Xrender.h>

/* The Pango font handle (Common/draw.c) — the Xft replacement. */
typedef struct GFont GFont;

/* Cairo image surfaces are passed around by reference; the tiny
 * forward declaration keeps this header free of <cairo.h>. */
typedef struct _cairo_surface cairo_surface_t;
typedef struct _cairo cairo_t;

#include <X11/cursorfont.h>     /* XC_* shape ids (galaxy_set_cursor) */

/* ------------------------------------------------------------------ */
/* Shell constants                                                     */
/* ------------------------------------------------------------------ */

#define GALAXY_NAME       "GalaxyShell"
/* Workspace capacity: the arrays are sized for the maximum, and the
 * live count is ws_count ([workspaces] count, 1..GALAXY_WS_MAX,
 * default 6) — see Common/state.c. */
#define GALAXY_WS_MAX     12
/* The panel's height is configured ([panel] height, 28..56) and read
 * through panel_height() (Common/theme.c) — no fixed constant. */
#define GALAXY_TITLE_H    30        /* frame title-bar height                 */
#define GALAXY_BORDER     8         /* frame resize hit area / border width     */
#define GALAXY_RESIZE_EDGE 8        /* pointer proximity for resize grabbing  */

/* ------------------------------------------------------------------ */
/* Global state (defined in Common/state.c)                             */
/* ------------------------------------------------------------------ */

/* The XWayland connection (null while XWayland is down — Applets/tray.c
 * owns it once it is up).  The screen box sw/sh is the wlroots output
 * layout's extent, cached for hot paths. */
extern Display *dpy;
extern int      nscreen;
extern Window   root;
extern int      sw, sh;

/* Lifecycle: the main loop runs while true; signal handlers clear it. */
extern bool     g_running;
extern bool     g_composite;      /* we are the compositor: always true   */
extern bool     g_have_argb;      /* ARGB canvases throughout               */

/* Workspaces: names for the pills/OSD, which desktop is visible, and
 * per-workspace tiling defaults and master-column ratio.  ws_count is
 * the live number of desktops ([workspaces] count); the arrays hold
 * GALAXY_WS_MAX entries but only [0, ws_count) are used. */
extern int  ws_count;
extern const char *ws_names[GALAXY_WS_MAX];
extern int  ws_current;
extern bool ws_tiling[GALAXY_WS_MAX];
extern double ws_master_ratio[GALAXY_WS_MAX];

/* Overlay [workspaces] names / tiling from galaxy.conf onto the
 * built-in tables; call once after config_load(). */
void state_apply_workspaces(void);

/* ------------------------------------------------------------------ */
/* Theme (Common/theme.c)                                              */
/* ------------------------------------------------------------------ */

/* Build a premultiplied XRenderColor from 8-bit channels.
 * XRender colors are stored premultiplied by alpha; every translucent
 * color in the shell must go through this. */
static inline XRenderColor rc8(int r, int g, int b, int a)
{
    if (a < 0)   a = 0;
    if (a > 255) a = 255;
    return (XRenderColor){
        (unsigned short)((r * 257 * a + 127) / 255),
        (unsigned short)((g * 257 * a + 127) / 255),
        (unsigned short)((b * 257 * a + 127) / 255),
        (unsigned short)(a * 257),
    };
}

/* Every logical font face used by the shell.  Loaded once by
 * theme_init() and fetched with font_get(); the ids keep call sites
 * from reaching into fontconfig patterns directly. */
enum GalaxyFont {
    FONT_PANEL_BOLD,       /* panel wordmark, pills                 */
    FONT_PANEL,            /* panel body: date, focused title       */
    FONT_CLOCK,            /* panel clock (mono)                    */
    FONT_TITLE,            /* frame title-bar text                  */
    FONT_LAUNCH_QUERY,     /* launcher query line                   */
    FONT_LAUNCH,           /* launcher rows                         */
    FONT_LAUNCH_BOLD,      /* launcher selected row / tile letter   */
    FONT_LAUNCH_TINY,      /* launcher footer hints                 */
    FONT_OSD_TITLE,        /* OSD bubble title                      */
    FONT_OSD_BODY,         /* OSD bubble body                       */
    FONT_OSD_BIG,          /* OSD pill (workspace / alt-tab)        */
    FONT_COUNT             /* sentinel: number of fonts             */
};

void theme_init(void);
void theme_shutdown(void);                     /* free fonts at exit          */
void theme_reapply(void);                      /* live palette/font reload    */
int  panel_height(void);                       /* [panel] height, live        */
GFont *font_get(enum GalaxyFont id);            /* never NULL on failure       */

int  text_width(GFont *f, const char *utf8);
/* Draw UTF-8 text with its baseline at (x, y) on a surface. */
void draw_text(GWindow w, GFont *f, int x, int y, const char *utf8, XRenderColor c);
int  font_ascent(GFont *f);                     /* baseline offset            */
int  font_height(GFont *f);                     /* line height                 */
/* Set the visible cursor (an XCursor shape name or an XC_* shape id). */
void galaxy_set_cursor(const char *name, int fallback_shape);

/* Window-backed XRender helpers.  Every drawing path in the shell goes
 * through these; they force opaque alpha when no compositor is running. */
Picture win_pic(Window w);
void    pic_forget(Window w);
void    win_fill(Window w, XRenderColor c, int x, int y, int wd, int ht);
void    win_fill_over(Window w, XRenderColor c, int x, int y, int wd, int ht);
/* 1-px strip linear gradient. */
void    win_grad(Window w, int x, int y, int wd, int ht,
                 XRenderColor c0, XRenderColor c1, bool horizontal);
/* Filled rounded rectangle with optional 1-px border ring. */
void    win_rounded(Window w, XRenderColor fill, XRenderColor border,
                    int x, int y, int wd, int ht, int r);
/* Small diamond glyph (four-pointed star) centered at (cx, cy). */
void    win_diamond(Window w, int cx, int cy, int r, XRenderColor c);
/* Semantic color roles of the design sheet (the dark/light palette
 * the sheet's "Dark Mode Design" panel defines; see Common/theme.c). */
typedef enum {
    PAL_BG,                /* desktop background                */
    PAL_PANEL,             /* panel glass surface               */
    PAL_PRIMARY,           /* sheet blue accent                  */
    PAL_SECONDARY,         /* sheet purple accent                */
    PAL_TERTIARY,          /* sheet amber accent                 */
    PAL_AQUA,              /* sheet cyan accent                  */
    PAL_GREEN,             /* sheet green accent                 */
    PAL_PINK,              /* sheet pink accent                  */
    PAL_LIME,              /* sheet lime accent                  */
    PAL_TEXT,              /* foreground                         */
    PAL_TEXT_DIM,          /* muted foreground (WCAG AA on both
                             sheet surfaces)                    */
    PAL_FRAME,             /* outline                            */
    PAL_FRAME_BG,          /* raised surface                     */
    PAL_DANGER,            /* semantic red (state only)         */
    PAL_PRIMARY_CONTAINER, /* selected-row surface               */
    PAL_ON_PRIMARY,        /* text on selected-row surface       */
    PAL_COUNT              /* sentinel: number of roles         */
} PalId;

/* Compact status module with a subtle surface and colored edge marker. */
void win_panel_module(Window w, int x, int y, int wd, int ht, PalId accent);

XRenderColor pal(PalId id);                       /* premultiplied, opaque */
XRenderColor pal_alpha(PalId id, int a);           /* same, custom alpha    */
XRenderColor pal_glass_veil(void);  /* the unified glass veil (PAL_PANEL
                                      * at 0xb4) in premultiplied form —
                                      * same recipe as theme_glass_veil()
                                      * (draw.h) for win_* call sites   */
XRenderColor pal_icon_fallback(unsigned int index); /* sheet tile colors */
const char *pal_name(PalId id);   /* CSS-style #rrggbb, for debugging/docs */

/* ------------------------------------------------------------------ */
/* GTK theme colors (Common/gtktheme.c)                                */
/* ------------------------------------------------------------------ */

/* The structural colors of a GTK3 theme, read from its gtk-3.0/gtk.css
 * @define-color block (0xRRGGBB each; 0 when the theme does not
 * define one).  Common/theme.c maps these onto the shell's PalId roles
 * so shell-drawn surfaces (popovers included) follow the active GTK
 * theme instead of the fixed Gruvbox palette. */
typedef struct {
    uint32_t bg;              /* theme_bg_color                          */
    uint32_t fg;              /* theme_fg_color                          */
    uint32_t base;            /* theme_base_color                        */
    uint32_t selected_bg;     /* theme_selected_bg_color                 */
    uint32_t selected_fg;     /* theme_selected_fg_color                 */
    uint32_t borders;         /* borders                                 */
    uint32_t insensitive_fg;  /* insensitive_fg_color                    */
} GtkThemeColors;

/* Resolve the theme named <theme> (see Common/gtktheme.c for the
 * search order); false when no gtk-3.0/gtk.css was found, in which
 * case the caller keeps the Gruvbox palette. */
bool gtktheme_load(const char *theme, GtkThemeColors *out);

/* Map a loaded GtkThemeColors onto the shell's PalId roles (with
 * lightened / mixed derivatives for the surface roles); Gruvbox is
 * used for the roles the theme left at 0.  theme.c calls this whenever
 * [gtk] follow_theme is on. */
void palette_apply_gtk(const GtkThemeColors *colors);

/* Re-read [gtk] follow_theme and re-apply the palette when the config
 * generation moved; the main loop calls this once per second so a
 * live theme switch (Settings GUI, SIGHUP) recolors the shell. */
void theme_palette_refresh(void);

/* ------------------------------------------------------------------ */
/* Util (Common/util.c)                                                */
/* ------------------------------------------------------------------ */

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
unsigned long now_ms(void);
unsigned long long now_us(void);
void spawn(const char *cmd);                 /* run via /bin/sh -c          */
int  recent_files_load(char out[][256], int cap, int max_age_days);
                                             /* ~/.local/share/recently-used.xbel,
                                              * newest first, file:// decoded */

/* ------------------------------------------------------------------ */
/* Easing curves (Common/anim.c)                                        */
/* ------------------------------------------------------------------ */

/* Shared interpolation helpers; every function clamps t into [0,1]. */
double anim_clamp01(double t);
double anim_linear(double t);
double anim_smoothstep(double t);
double anim_out_cubic(double t);
double anim_in_cubic(double t);
double anim_in_out_cubic(double t);
double anim_out_back(double t);
double anim_out_elastic(double t);
/* Frame-rate-independent glide: returns value moved toward target by
 * an exponential step covering ~63% per tau_ms of elapsed time. */
double anim_exp_approach(double value, double target, double tau_ms,
                         double elapsed_ms);
/* Second-order glide (a damped spring): moves <value> toward <target>
 * for a frame of <dt_s> seconds and carries <velocity> across frames,
 * so a moving target no longer makes the value lurch.  <response_s> is
 * about the time it settles in, <damping> 1.0 = no overshoot.  Returns
 * false (and snaps onto the target) once within <settle> and at rest. */
bool anim_spring(double *value, double *velocity, double target,
                 double response_s, double damping, double dt_s,
                 double settle);

/* ------------------------------------------------------------------ */
/* Async system queries (Common/syspoll.c)                              */
/* ------------------------------------------------------------------ */

/* Run <cmd> via /bin/sh -c and call <cb> with its complete stdout once
 * the child exits.  Non-blocking: the pipe is watched by the main
 * select() loop (syspoll_fill_fds / syspoll_dispatch). */
typedef void (*SyspollDone)(void *user, const char *output);

bool syspoll_start(const char *cmd, SyspollDone cb, void *user);
int  syspoll_fill_fds(fd_set *set);          /* returns max fd, -1 none */
void syspoll_dispatch(fd_set *set);          /* drain readable pipes    */
void syspoll_shutdown(void);                 /* abort at shell exit      */

/* org.galaxyshell.Control — the scriptable remote control
 * (Common/ipc.c); galaxyctl talks to it.  SIGHUP reloads too.  The
 * libdbus types are forward-declared here (again, for the sections
 * below) so the rest of the shell needs none of its headers. */
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef struct DBusPendingCall DBusPendingCall;

void ipc_init(void);
int  ipc_fill_fds(fd_set *set);
void ipc_dispatch(fd_set *readable);
void ipc_shutdown(void);

/* Event signals on org.galaxyshell.Control (section 9): external
 * bars and scripts subscribe and see workspace switches, lock-state
 * changes and shell events live, instead of polling GetState. */
void ipc_emit_workspace(int index);          /* WorkspaceChanged */
void ipc_emit_lock(bool locked);              /* LockChanged       */
void ipc_emit_event(const char *name);        /* generic ShellEvent*/

/* Shared SYSTEM bus connection (Common/systembus.c, section 4): one
 * private connection for the logind and UPower clients.  Register a
 * message consumer with sbus_add_handler(); the main select() loop
 * watches the single descriptor through sbus_fill_fds/dispatch.
 * Optional on purpose: without a system bus every caller falls back
 * to its legacy path (systemctl / sysfs). */
typedef bool (*SystemBusHandler)(DBusMessage *message, void *user);
bool          sbus_connected(void);
DBusConnection *sbus_connection(void);
bool          sbus_add_handler(SystemBusHandler handler, void *user);
void          sbus_init(void);
int           sbus_fill_fds(fd_set *set);
void          sbus_dispatch(fd_set *readable);
void          sbus_shutdown(void);

/* logind — org.freedesktop.login1 client (Common/logind.c, section 4).
 * Session power actions over D-Bus with the legacy systemctl commands
 * as the transparent fallback when login1 is not reachable; the
 * PrepareForSleep signal locks the screen while a delay inhibitor is
 * held (see OSD/lock.c).  <done> receives the async result: ok and the
 * error text to show through the OSD when it failed. */
typedef void (*LogindDone)(void *user, bool ok, const char *message);
bool  logind_available(void);
void  logind_init(void);
int   logind_fill_fds(fd_set *set);           /* the system-bus fd  */
void  logind_dispatch(fd_set *readable);
void  logind_shutdown(void);                  /* drop the inhibitor */
void  logind_suspend(LogindDone done, void *user);
void  logind_poweroff(LogindDone done, void *user);
void  logind_reboot(LogindDone done, void *user);
void  logind_hibernate(LogindDone done, void *user);
void  logind_logout(LogindDone done, void *user);

/* UPower — org.freedesktop.UPower battery feed (Common/upower.c,
 * section 4): the aggregated DisplayDevice through D-Bus with
 * PropertiesChanged pushes, sysfs polling stays the fallback. */
bool  upower_available(void);
bool  upower_battery(int *capacity, bool *charging, bool *full,
                     long *seconds_left);       /* false: use sysfs   */
void  upower_refresh(void);
void  upower_init(void);
void  upower_tick(void);           /* drain a PropertiesChanged push */
void  upower_shutdown(void);

/* Screen lock + idle timers (OSD/lock.c, section 4): one fullscreen
 * surface with keyboard/pointer grabs held until authentication
 * succeeds (PAM's unix_chkpwd, or the GALAXY_LOCK_HELPER override the
 * tests use).  Shown by the idle timer, the [keys] lock binding, the
 * Control.Lock method and logind's PrepareForSleep. */
void lock_screen_show(void);
void lock_screen_hide(void);
bool lock_screen_active(void);
bool lock_screen_is_window(GWindow w);
void lock_screen_expose(GWindow w);
bool lock_screen_key(const GalaxyKeyEvent *e);
void lock_screen_resume(void);          /* wake: re-raise + re-grab */
void lock_screen_shutdown(void);
/* Once a second with the user's idle time (main.c feeds
 * backend->idle_seconds()): [session] lock/blank minute timers. */
void session_idle_tick(unsigned idle_seconds);

/* Polkit authentication agent (Common/polkit.c, section 4):
 * org.freedesktop.PolicyKit1.AuthenticationAgent on the shared system
 * bus — registered with the authority over sbus_* exactly like the
 * logind/UPower clients, dormant when no authority answers.  Its
 * BeginAuthentication method (deferred until the interaction ends)
 * shows one modal themed password dialog (the OSD/lock.c pattern,
 * keyboard+pointer grabs); the password goes to the setuid root
 * polkit-agent-helper-1, or the GALAXY_POLKIT_HELPER override the
 * tests use, with the cookie and the password on stdin.  The main
 * loop routes the dialog's events: polkit_key()/polkit_button() while
 * it is open, polkit_expose() for repaints. */
void polkit_init(void);
int  polkit_fill_fds(fd_set *set);          /* the system-bus fd    */
void polkit_dispatch(fd_set *readable);
void polkit_shutdown(void);                 /* dismiss + drop surface */
bool polkit_is_window(GWindow w);
void polkit_button(const GalaxyPointerEvent *e);
bool polkit_key(const GalaxyKeyEvent *e);   /* true: the dialog ate it */
void polkit_expose(GWindow w);

/* Freedesktop Notifications service (Common/notifications.c). */
void notifications_init(void);
int  notifications_fill_fds(fd_set *set);
void notifications_dispatch(fd_set *readable);
void notifications_tick(void);
void notifications_shutdown(void);

/* Do-not-disturb (bubbles suppressed; history keeps recording) and
 * the notification history ring — consumed by galaxyctl (Sec 9) and
 * the notification center. */
typedef struct {
    char app_name[64];
    char title[96];
    char body[160];
    int  urgency;                     /* 0 low · 1 normal · 2 critical */
    unsigned long at_ms;              /* when it arrived                */
} GalaxyNotificationHistoryEntry;
bool notifications_dnd(void);
void notifications_set_dnd(bool on);
int  notifications_history(GalaxyNotificationHistoryEntry *out, int cap);
/* "Clear all" in the notification center: hides every record stamped
 * before now from the view (the ring itself keeps logging). */
void notifications_clear_view(void);

/* fd_set needs sys/select.h at the user's end: */
#include <sys/select.h>

/* Error traps around XWayland requests (no-ops with the X server
 * down; Applets/tray.c is the only user). */
void xtrap_push(void);
void xtrap_pop(void);
void util_install_error_handler(void);

/* ------------------------------------------------------------------ */
/* Config (Common/config.c)                                             */
/* ------------------------------------------------------------------ */

/* Callback shape of the generic INI parser (galaxy.conf files, icon
 * themes' index.theme).  Called once per "key = value" with the
 * current [section]. */
typedef void (*IniCallback)(void *user, const char *section,
                            const char *key, const char *value);

bool ini_parse(const char *path, IniCallback cb, void *user);
void config_load(void);        /* XDG paths, in override order        */

/* Typed getters with defaults; keys are "section.key". cfg_int clamps
 * into [lo, hi]. */
const char   *cfg_str(const char *key, const char *def);
int           cfg_int(const char *key, int def, int lo, int hi);
bool          cfg_bool(const char *key, bool def);

/* Live updates, used by the Settings GUI: change values at runtime
 * (same semantics as editing the file), bump a generation counter so
 * once-cached readers know to re-read, and enumerate the store when
 * persisting back to the user's galaxy.conf. */
bool     config_set_value(const char *key, const char *val);
unsigned config_generation(void);
void     cfg_touch(void);
void     config_foreach(void (*fn)(const char *key, const char *val,
                                    void *user), void *user);

/* ------------------------------------------------------------------ */
/* Icon themes (Common/icontheme.c, freedesktop.org Icon Theme Spec)    */
/* ------------------------------------------------------------------ */

void    icons_init(void);      /* build the spec's search paths        */
int     icon_size(void);       /* the configured icon size              */
/* An owned premultiplied ARGB32 surface for a name or an absolute
 * path; null if not loadable. */
cairo_surface_t *icon_surface(const char *name, int size);
/* The same for an icon an application ships in a private directory
 * (a StatusNotifierItem's IconThemePath): probed flat, in pixmaps/ and
 * in a hicolor tree under <dir>, before nothing.  <name> is a bare
 * file name; null when nothing is found or decodable. */
cairo_surface_t *icon_surface_in_dir(const char *dir, const char *name, int size);
void    icons_shutdown(void); /* free the icon cache                    */

/* ------------------------------------------------------------------ */
/* Client (Window/)                                                    */
/* ------------------------------------------------------------------ */

typedef struct Client Client;
struct Client {
    GWindow  win;                 /* the client's unique handle            */
    GWindow frame;               /* the frame decoration canvas surface   */
    struct GalaxyClientGal *gal; /* the wlroots side (wayland_internal.h)  */
    char     name[192];
    int      x, y, w, h;        /* frame geometry on screen                */
    int      frame_draw_w, frame_draw_h; /* last decorated frame size      */
    int      save_x, save_y, save_w, save_h;      /* pre-maximize geometry   */
    int      min_w, min_h, max_w, max_h;          /* size hints              */
    int      base_w, base_h, inc_w, inc_h;
    unsigned hint_flags;
    int      offx, offy;        /* client offset inside the frame          */
    int      decw, dech;        /* frame insets: borders and title bar     */
    int      ws;
    bool     sticky;            /* on every workspace                     */
    bool     shades;            /* hidden BY show-desktop (that mode alone  */
                                /* restores it)                            */
    bool     floating;
    bool     transient;
    bool     dock;               /* a dock-type window: unframed           */
    bool     fullscreen;
    bool     maximized;
    bool     hidden;             /* on a non-visible workspace             */
    bool     minimized;          /* iconified to the taskbar               */
    int      hovered_control;   /* -1 none, 0 close, 1 minimize, 2 maximize */
    bool     urgent;
    bool     skip_taskbar;     /* wants no taskbar button                  */
    cairo_surface_t *icon_surface; /* decoded client icon image            */
    int      icon_w, icon_h;     /* its native size (for aspect scaling)    */
    bool     icon_loaded;        /* icon read attempted?                   */
    void    *toplevel_export;    /* foreign-toplevel handles (backend)     */
    Client  *next, *prev;        /* g_clients: MRU order (focused first)    */
};

extern Client *g_clients;        /* MRU-ordered list of managed clients    */
extern Client *g_focused;

Client *wm_find_client(GWindow win);
Client *wm_find_frame(GWindow frame);

/* What a managed toplevel was born from (the WM's client glue). */
enum GalaxyClientKind {
    GALAXY_CLIENT_XDG = 0,
    GALAXY_CLIENT_XWAYLAND,
};

/* ------------------------------------------------------------------ */
/* Window manager (Window/wm.c, frames.c, tiling.c, rules.c)           */
/* ------------------------------------------------------------------ */

void wm_init(void);               /* key bindings, Super grabs             */
void wm_manage_toplevel(enum GalaxyClientKind kind, void *surface);
void wm_unmanage_toplevel(enum GalaxyClientKind kind, void *surface);
void wm_unmanage(Client *c, bool destroyed);
void wm_focus(Client *c);
void wm_activate(Client *c);       /* like focus, follows the workspace */
void wm_close(Client *c);
void wm_switch_ws(int target, bool show_osd);
void wm_send_to_ws(Client *c, int target);
void wm_arrange(void);            /* re-tile current workspace if tiled      */
void wm_toggle_tiling(void);
/* Snap zones for wm_snap(): the four halves and four quarters of
 * the work area — section 7. */
enum {
    SNAP_L, SNAP_R, SNAP_T, SNAP_B,
    SNAP_TL, SNAP_TR, SNAP_BL, SNAP_BR,
};
/* Snap a window to a half or quarter of the work area. */
void wm_snap(Client *c, int zone);
void wm_set_fullscreen(Client *c, bool on);
void wm_set_maximized(Client *c, bool on);
/* Sticky windows + show desktop (Sec 7): wm_set_sticky() pins a window
 * to every workspace; wm_show_desktop() toggles the show-desktop
 * mode — every visible window of the current workspace minimized,
 * toggling back restores exactly the windows the mode hid. */
void wm_set_sticky(Client *c, bool on);
void wm_show_desktop(bool on);
bool wm_showing_desktop(void);
/* Per-window rules from galaxy.conf [rules] (Window/rules.c): applied
 * at manage time, matched by app_id / class — workspace, floating,
 * size. */
void wm_apply_rules(Client *c);
void wm_update_title(Client *c);
void wm_cycle_focus(int dir);
void wm_minimize(Client *c);     /* genie-warp down into the taskbar      */
void wm_restore(Client *c);      /* genie-warp back out of the taskbar    */
void wm_on_warp_done(GWindow frame);  /* compositor: minimize anim finished */
void wm_interactive_move(Client *c);   /* a client asked for a move drag  */
void wm_interactive_resize(Client *c, int edges);
void wm_interactive_resize_dir(Client *c, int direction);
void wm_key_event(const GalaxyKeyEvent *e);
void wm_key_release_event(const GalaxyKeyEvent *e);

void compositor_damage_rect(int x, int y, int w, int h);
void wm_alt_tab_step(int dir);
void wm_alt_tab_commit(void);
void wm_alt_tab_abort(void);
bool wm_alt_tab_active(void);
void wm_quit_graceful(void);
void wm_restack_panel(void);

/* Frame decoration and pointer operations (frames.c)                    */
void frame_create(Client *c);
void frame_destroy(Client *c);
int  frame_corner_radius(void);
int  frame_client_corner_radius(const Client *c);
void frame_draw(Client *c);
void frame_set_geometry(Client *c, int x, int y, int w, int h);
void frame_sync_client(Client *c);           /* resize client into frame   */
/* Tell the client its real geometry (configure the surface). */
void frame_send_configure(Client *c);
/* CSD insets are a Wayland-internal matter: always zero here. */
void frame_effective_extents(const Client *c,
                              int *left, int *right,
                              int *top, int *bottom);
bool frame_client_extents_supported(const Client *c);
void frame_update_decoration(Client *c);
void frame_show(Client *c);                  /* map frame (fade-in)        */
void frame_hide(Client *c);                  /* unmap frame                */
void frame_iconify(Client *c);               /* unmap only the frame       */
void frame_pointer_hover(Client *c, int x, int y);
void frame_begin_super_drag(Client *c, unsigned button, int x_root, int y_root);
void frame_pointer_motion(int root_x, int root_y);
void frame_cancel_drag(Client *c);
void frame_pointer_release(void);
/* A button press landed on a client's frame decoration (frames.c). */
void frame_pointer_press(Client *c, unsigned button, unsigned mods,
                         int x, int y, int root_x, int root_y);
/* Begin an interactive move/resize the client itself requested
 * (xdg interactive-move / EDGE_T/B/L/R resize; 8 = move). */
void frame_begin_external_drag(Client *c, int direction,
                               int root_x, int root_y);
bool frame_dragging(void);
Client *frame_drag_client(void);   /* the frame the drag moves, or null */
void frame_reconfigure_all(void);
/* An xdg client asked for an edge-masked resize (EDGE_T/B/L/R). */
void frame_begin_edge_drag(Client *c, int edges, int root_x, int root_y);

/* Work area (the EWMH workarea port): screen minus panel and dock band. */
void wm_workarea(int *x, int *y, int *w, int *h);
/* Fullscreen geometry: the whole screen (per-output pinning arrives
 * with per-output panel support). */
void wm_fullscreen_geometry(Client *c, int *x, int *y, int *w, int *h);

/* ------------------------------------------------------------------ */
/* Taskbar (Taskbar/taskbar.c) — the floating Material dock              */
/* ------------------------------------------------------------------ */

void  taskbar_init(void);        /* create + map the floating dock         */
void  taskbar_shutdown(void);   /* release cached desktop icon surfaces   */
void  taskbar_update(void);     /* redraw dock items (call on any change) */
void  taskbar_click(const GalaxyPointerEvent *ev);
void  taskbar_motion(const GalaxyPointerEvent *ev);
void  taskbar_leave(void);
void  taskbar_tick(void);
GWindow taskbar_window(void);    /* dock window (0 before init)            */
GWindow taskbar_preview_window(void); /* hover preview strip, if created   */
int   taskbar_height(void);     /* automatic dock extent from icon + padding */
int   taskbar_corner_radius(void);
bool  taskbar_animating(void);  /* dock slide/magnify still in flight   */
int   taskbar_workarea_height(void); /* intellihide dock reserves no area */
bool  taskbar_geometry(int *x, int *y, int *w, int *h);
bool  taskbar_button_rect(GWindow frame, int *x, int *y, int *w, int *h);
                                /* on-screen rect of <frame>'s button     */
void  taskbar_icon_free(Client *c);   /* free the cached icon surface     */
bool  taskbar_icon_draw(GWindow w, Client *c, int x, int y, int size);
                                      /* fit the client icon inside a square */

/* ------------------------------------------------------------------ */
/* Compositor (Compositor/compositor.c)                                  */
/* ------------------------------------------------------------------ */

void compositor_init(bool force_off);
void compositor_release_wallpaper_texture(void);
bool compositor_active(void);
unsigned long long compositor_frame_interval_us(void);
int  compositor_refresh_rate_hz(void);
int  compositor_render_fps(void);          /* measured compositor tick FPS */
bool compositor_needs_paint(void);         /* damage or live animation   */
void compositor_paint(double t);             /* advance the animations    */
/* Keep a toplevel on screen a little longer after it closes: snapshot its
 * last painted pixels and fade the copy out.  The window manager calls
 * it for a client right BEFORE unmapping or destroying it. */
void compositor_fade_out(GWindow w);
cairo_surface_t *compositor_client_preview(Client *c, int max_width,
                                           int max_height);
void compositor_begin_move_snapshot(GWindow w);
void compositor_end_move_snapshot(GWindow w);
void compositor_layout_transition_begin(GWindow w);
void compositor_layout_transition_end(GWindow w, int x, int y,
                                      int width, int height);
cairo_surface_t *tech_wallpaper_render(double t);
void compositor_set_alpha(GWindow w, double target, bool animate);
void compositor_set_opacity(GWindow w, double opacity);
/* Open animation for shell surfaces: start at <from> and ease to <to>
 * (macOS-style materialize).  set_opacity can't express a fade-in: new
 * entries start AT their target. */
void compositor_fade_in(GWindow w, double from, double to);
void compositor_shutdown(void);

/* Frosted-glass backdrop blur: attach a blurred backdrop behind a
 * translucent shell surface (the panel glass, the launcher dialog,
 * the OSD bubbles).  clear_glass drops it when the surface closes;
 * note_backdrop_changed re-blurs after the scene changed underneath
 * (client moves, wallpaper edits). */
void compositor_set_glass(GWindow glass, int x, int y, int w, int h);
/* Radius-aware form: the blurred backdrop is clipped to a rounded
 * rectangle of the SAME radius the glass surface paints, so the frost
 * respects the border radius instead of leaking square corners past
 * every rounded edge.  r = 0 keeps the square full-bleed frost; a
 * radius larger than half the surface clamps to a pill. */
void compositor_set_glass_radius(GWindow glass, int x, int y, int w, int h,
                                  int r);
void compositor_clear_glass(GWindow glass);
void compositor_note_backdrop_changed(void);

/* The wallpaper's per-frame hook (all modes are static today). */
void wallpaper_tick(double t);

/* Compiz-style minimize/restore warp ("magic lamp"): the window
 * funnels into / out of its taskbar button as horizontal strips.
 * mode: WARP_MINIMIZE animates 0→1 and calls wm_on_warp_done(frame)
 * at completion; WARP_RESTORE animates 1→0.  warp_cancel() drops the
 * animation silently (unmanage, workspace switch). */
enum { WARP_MINIMIZE, WARP_RESTORE };
void compositor_warp_start(GWindow frame, int mode,
                          int fx, int fy, int fw, int fh,   /* window rect */
                          int tx, int ty);                   /* funnel point */
bool compositor_warp_active(GWindow frame);
int  compositor_warp_mode(GWindow frame);  /* WARP_* in flight, or -1 */
void compositor_warp_cancel(GWindow frame);

/* Wallpaper (Compositor/wallpaper.c) — a full-screen scene canvas. */
void wallpaper_init(void);
void wallpaper_resize(void);                 /* output geometry changed  */
void wallpaper_reapply(void);                /* Settings changed a key    */
void wallpaper_shutdown(void);                /* free the backdrop        */
cairo_surface_t *wallpaper_readback(void);   /* the composited backdrop  */

/* ------------------------------------------------------------------ */
/* Panel (Panel/panel.c + Panel/popover.c)                               */
/* ------------------------------------------------------------------ */

/* The bar is divided into two segments — left and right — that are
 * guaranteed never to collide: the layout engine measures every
 * applet, packs each segment into its own box, and moves anything a
 * segment cannot fit into the overflow popover (Panel/popover.c), a
 * system-tray-style popup that slides out below the bar. */
typedef enum {
    SEG_LEFT = 0,                            /* logo, workspace pills      */
    SEG_RIGHT,                               /* status group, tray, clock   */
} PanelSegment;

void panel_init(void);
void panel_update(void);                     /* relayout + redraw           */
void panel_resize(void);                     /* apply a new [panel] height  */
void panel_click(const GalaxyPointerEvent *b);
void panel_tick(void);                       /* glide + popover animation   */
void panel_motion(const GalaxyPointerEvent *m); /* hover tracking           */
void panel_leave(void);                      /* pointer left the bar        */
void panel_release(const GalaxyPointerEvent *b); /* press feedback ends     */
void panel_expose(int x, int y, int w, int h); /* dirty-region repaint       */
void panel_refresh_fps(void);                  /* repaint only the FPS cell  */

/* Mark the named applet's data as changed (battery pushed by UPower,
 * audio state, tray layout): the next panel pass repaints it. */
void panel_applet_touch(const char *name);

/* Bounded dirty-rectangle set (Common/dirty.c) for partial repaints:
 * callers accumulate the rectangles that actually changed (a moved
 * applet's old and new spans, a repainted clock chip), then clip one
 * repaint pass to exactly those pixels.  Rectangles that overlap or
 * nearly touch merge into their covering rectangle; adding past the
 * capacity degrades to a full repaint instead of dropping damage. */
#define GALAXY_DIRTY_MAX 8
typedef struct {
    GalaxyRect rects[GALAXY_DIRTY_MAX];
    int  count;
    bool full;
} GalaxyDirty;
void dirty_reset(GalaxyDirty *d, bool full);
void dirty_full(GalaxyDirty *d);
bool dirty_is_full(const GalaxyDirty *d);
int  dirty_count(const GalaxyDirty *d);
const GalaxyRect *dirty_rect(const GalaxyDirty *d, int i);
void dirty_add(GalaxyDirty *d, int x, int y, int width, int height);

/* Is applet <i> currently living in the overflow popover? */
bool panel_applet_overflows(int i);

/*
 * Hit regions — the panel's single click-routing table (polybar-style
 * action blocks).  During every paint, panel.c sets the drawing context
 * (window + registry index) and each interactive applet registers one
 * or more clickable rectangles.  ButtonPress, ButtonRelease, wheel and
 * MotionNotify all look the region under the pointer up in the same
 * list, so clicks, hover glow and press feedback always match what is
 * on screen — on the bar and inside the overflow popover alike.
 *
 *   panel_region_begin(w)   start of a paint on window <w>: drops its
 *                          previous regions (it may have no applets)
 *   panel_region_add(x,wd,action)  register a clickable rect at the
 *                          current context (x .. x+wd, full bar height)
 *                          with an applet-specific action id
 *   panel_hit_action()     the action id of the region the last
 *                          ButtonPress/wheel routed to an applet
 */
void panel_region_begin(Window w);
void panel_region_applet(int index);   /* set the registration context */
void panel_region_add(int x, int wd, int action);
int  panel_hit_action(void);
/* Current bar-applet hover/press state, available while that applet
 * draws.  Multi-part applets use the action to style one part at a time. */
int  panel_hover_action(void);
double panel_hover_amount(void);
int  panel_pressed_action(void);
/* Which applet's region on window <w> contains (x, y)?  Shared by the
 * bar's routing and the popover's (the one table, two windows). */
bool panel_region_lookup(Window w, int x, int y, int *applet, int *action);

/* Screen x under which the popover should appear (the overflowing
 * segment's chevron), or -1 when nothing overflows. */
int panel_overflow_anchor(void);

/* The overflow popover (Panel/popover.c): renders applets a segment
 * could not fit, system-tray style, sliding out below the bar. */
void popover_toggle(PanelSegment seg);
void popover_hide(void);
bool popover_is_open(void);
bool popover_is_window(GWindow w);             /* event routing              */
void popover_button(const GalaxyPointerEvent *b); /* clicks + wheel inside  */
void popover_motion(const GalaxyPointerEvent *m); /* hover glow, strip-local  */
void popover_leave(void);                     /* pointer left the strip      */
void popover_paint(void);                    /* repaint the strip          */
void popover_tick(void);                     /* slide animation driver     */
void popover_panel_changed(void);            /* relayout while open        */
void popover_shutdown(void);


/* ------------------------------------------------------------------ */
/* Multiple displays (Common/display.c) — TODO.md section 3            */
/* ------------------------------------------------------------------ */
/* Outputs are enumerated through the backend vtable; the hotplug watch
 * (displays_enumerate) runs on every output change the compositor
 * sees.  A NEW output raises the ask dialog (displays_ask): Mirror /
 * Extend / Primary only, GNOME-style, applied asynchronously — never a
 * blocking system().  After the layout changes the whole shell
 * re-derives its geometry (work area, tiling, panel, dock, wallpaper). */
void displays_enumerate(void);
int  displays_count(void);
const GalaxyOutput *displays_output(int i);
void displays_ask(const GalaxyOutput *extra);
void displays_apply_choice(int choice);   /* 1 mirror 2 extend 3 primary */
void displays_dialog_open(void);
void displays_dialog_close(void);
bool displays_dialog_is_open(void);
bool displays_dialog_is_window(GWindow w);
void displays_dialog_paint(void);
void displays_dialog_button(const GalaxyPointerEvent *ev);
void displays_dialog_motion(const GalaxyPointerEvent *ev);
void displays_dialog_key(const GalaxyKeyEvent *e);
void displays_shutdown(void);
/* The panel applet (registered in Applets/applets.c). */
int  applet_displays_width(void);
int  applet_displays_draw(Window w, int x);
void applet_displays_click(void);

/* Panel/session_menu.c — session actions dropdown. */
void session_menu_toggle(int anchor_x, int anchor_w);
bool session_menu_is_window(GWindow window);
void session_menu_button(const GalaxyPointerEvent *event);
void session_menu_expose(GWindow window);
void session_menu_shutdown(void);

/* Applets/calendar.c — the month-calendar popup on the clock chip. */
void calendar_toggle(int anchor_x, int anchor_w);
bool calendar_is_window(GWindow window);
void calendar_button(const GalaxyPointerEvent *event);
void calendar_expose(GWindow window);
void calendar_shutdown(void);

/* Applets/notify.c — the notification-center popup (bell chip):
 * history list + do-not-disturb toggle. */
void notify_popup_toggle(void);
bool notify_popup_is_window(GWindow window);
void notify_popup_button(const GalaxyPointerEvent *event);
void notify_popup_expose(GWindow window);
void notify_applet_shutdown(void);
int  applet_notify_width(void);
int  applet_notify_draw(Window w, int x);
void applet_notify_click(void);

/* Applets/kbd.c — keyboard-layout indicator (XKB group badge). */
int  applet_kbd_width(void);
int  applet_kbd_draw(Window w, int x);
void applet_kbd_click(void);

extern GWindow g_panel_win;

/* XEmbed system-tray host (Applets/tray.c) — a Wayland-native port:
 * the host X window lives on the XWayland server, whose composited
 * surface is placed over the panel's tray strip by backend placement
 * calls (galaxy_xwayland_place_tray).  It still owns the XWayland
 * display's _NET_SYSTEM_TRAY selection, embeds legacy tray icons and
 * supervises the nm-applet / pasystray applets. */
void tray_init(void);
void tray_shutdown(void);
bool tray_dispatch(XEvent *e);            /* true: the tray consumed it */
void tray_reconnect(void);             /* XWayland became ready late    */
void tray_tick(void);                     /* applet supervision, once a second */
void network_tick(void);                  /* NM poll, when the 5 s window owes one */
void bluetooth_tick(void);               /* BlueZ poll, likewise                  */
void mpris_tick(void);                   /* MPRIS poll, likewise                  */

/* ext-workspace-v1 publication (Common/workspace_proto.c). */
void workspace_proto_init(void);
void workspace_proto_publish(void);
void workspace_proto_shutdown(void);
void tray_panel_update(void);
void tray_notify_layout(void);              /* SNI icons changed        */
GWindow tray_window(void);
bool tray_owns_window(GWindow w);            /* the host or one of its plugs */
bool tray_owns_xwayland_window(unsigned long xid);  /* its XWayland XID */
bool tray_embeds_xwayland_window(unsigned long xid); /* a docked plug's XID */
void tray_restack(void);                    /* raise the host above the panel */
int  tray_sni_zone_x(void);               /* screen x of the first SNI slot */
int  tray_fill_fds(fd_set *set);           /* the XWayland X socket    */
void tray_dispatch_pending(void);           /* drain the X connection   */
bool tray_wants_pointer_forwarding(void);  /* pointer is over the host */

/* StatusNotifierItem host (Applets/sni.c) — the modern tray protocol
 * (Electron, Qt6, GNOME apps).  Owns org.kde.StatusNotifierWatcher on
 * the session bus and merges its icons into the XEmbed tray module.
 * Only this module and the menu include <dbus/dbus.h> — the libdbus
 * types are forward-declared near the top of this header. */
void sni_init(void);
int  sni_fill_fds(fd_set *set);
void sni_dispatch(fd_set *readable);
void sni_tick(void);                    /* once a second: drop dead calls */
void sni_shutdown(void);
int  sni_count(void);                       /* visible SNI icons         */
int  sni_paint(Window w, int x, int y);     /* paint them; return end x */
/* <px, py> are window-relative press coordinates on the tray host.
 * Buttons 1/3 only arm here; the action runs on the release
 * (sni_release) — the popover helper must never race the pending
 * release of the click that opened it. */
void sni_button(int px, int py, int xembed_end, unsigned button, Time time);
void sni_release(int px, int py, unsigned button);
void sni_motion(int px, int xembed_end);
void sni_leave(void);
DBusConnection *sni_bus(void);            /* the host's session bus   */
/* The bus name and DBusMenu object path of the item in <slot>; false
 * when there is no such item or it publishes no menu. */
bool sni_item_menu(int slot, char *service, size_t service_size,
                   char *path, size_t path_size);

/* One session-bus call the SNI host is waiting for.  The shell's
 * select() loop never services libdbus timeouts, so no notify callback
 * is installed: the registry keeps its own deadline and polls
 * dbus_pending_call_get_completed() from the main loop.  <done> runs
 * exactly once, with the reply message (also an error reply — call
 * dbus_message_get_type) or null when the call timed out, was
 * cancelled or the bus closed; it owns <user>. */
typedef struct SniRequest SniRequest;
typedef void (*SniReplyFn)(DBusMessage *reply, void *user);
/* <call> is consumed; null when the bus is gone or the call could not
 * be queued (<user> stays the caller's). */
SniRequest *sni_request(DBusMessage *call, unsigned timeout_ms,
                        SniReplyFn done, void *user);
/* Give up on a call: <done>(null, user) runs synchronously, inside this
 * function — <req> is invalid afterwards.  Passing null is allowed. */
void sni_request_cancel(SniRequest *req);

/* StatusNotifierItem host (Applets/sni.c) — the modern tray protocol
 * (Electron, Qt6, GNOME apps).  Owns org.kde.StatusNotifierWatcher on
 * the session bus and merges its icons into the XEmbed tray module.
 * Same select()-loop integration as notifications.c. */
void sni_init(void);
int  sni_fill_fds(fd_set *set);
void sni_dispatch(fd_set *readable);
void sni_shutdown(void);
int  sni_count(void);                       /* visible SNI icons         */
int  sni_paint(Window w, int x, int y);     /* paint them; return end x */
/* <px, py> are window-relative press coordinates on the tray host;
 * events on an SNI slot are routed to the item, never to a shell
 * menu.  Buttons 1/3 arm on the press and run on the release
 * (sni_release). */
void sni_button(int px, int py, int xembed_end, unsigned button, Time time);
void sni_release(int px, int py, unsigned button);
void sni_motion(int px, int xembed_end);
void sni_leave(void);
DBusConnection *sni_bus(void);            /* the host's session bus   */

/* StatusNotifierItem menus (Applets/sni_menu.c) — the DBusMenu
 * (com.canonical.dbusmenu) popup of an item that publishes a Menu
 * property; anchored under the tray slot, same popup pattern as the
 * session menu.  It acts on presses only: the release of the click that
 * opened it is discarded by the grab. */
void sni_menu_open(int slot, int anchor_x, int anchor_w);
void sni_menu_close(void);
bool sni_menu_is_open(void);
bool sni_menu_is_window(GWindow window);
void sni_menu_button(const GalaxyPointerEvent *event, Time time);
void sni_menu_motion(const GalaxyPointerEvent *event);
void sni_menu_expose(GWindow window);
void sni_menu_item_gone(int slot);          /* its item vanished: close */
void sni_menu_dispatch(DBusMessage *msg);  /* a DBusMenu signal arrived */
void sni_menu_tick(void);                  /* answer timeouts          */
void sni_menu_shutdown(void);

/* Native-GTK popover delegate (Applets/sni_gtk.c): hand the menu of the
 * item in <slot> to the standalone galaxy-sni-menu helper — a real
 * GtkMenu drawn by the active GTK theme, which is what GTK tray apps
 * (pasystray, nm-applet) expect their menus to look like.  <px, py> are
 * the press coordinates on the tray host; the helper pops up there.
 * <button, time> identify the triggering X11 press so GTK does not
 * dismiss the menu on that click's matching release.
 * <fallback_x> is the drawn-menu anchor to use when the helper fails
 * (the same value sni.c would pass sni_menu_open).  True when the
 * helper was launched (the shell draws nothing itself); false when no
 * helper exists and the caller opens sni_menu_open's own drawn menu
 * instead.  The helper is resolved through the GALAXY_SNI_GTK_HELPER
 * override, next to the shell's own executable, or as
 * "galaxy-sni-menu" on PATH.
 *
 * The spawn is watched: the helper writes one byte on fd 3 when its
 * menu is actually mapped; on EOF or a short timeout the shell draws
 * its own menu for the same item instead of leaving a dead click
 * (sni_gtk_watch_fds / sni_gtk_dispatch, called from the main loop). */
bool sni_gtk_menu_spawn(int slot, int px, int py, int fallback_x,
                        unsigned button, Time time);
int  sni_gtk_watch_fds(fd_set *set);
void sni_gtk_dispatch(fd_set *readable);
void sni_gtk_shutdown(void);
/* one throwaway helper run at startup so the first real click does not
 * pay fontconfig/theme cold-start inside the readiness window */
void sni_gtk_warmup(void);

/* ------------------------------------------------------------------ */
/* Panel applets (Applets/, laid out in three segments by Panel/panel.c)*/
/* ------------------------------------------------------------------ */

/* A panel applet is one self-contained unit of the top bar (the logo /
 * launcher button, the workspace pills, the focused-window title, the
 * tray, the clock).  Each applet:
 *
 *   width()     reports the desired on-bar width (0 = hidden).  The
 *               layout engine measures every applet first and only
 *               then assigns positions, so width() must be cheap and
 *               side-effect free beyond caching a snapshot.
 *   draw(w, x)  paints itself onto window <w> at the cursor <x> given
 *               by the layout (panel window or the popover window —
 *               the same hook serves both) through the Cairo canvas
 *               (Common/draw.c), and registers its clickable hit
 *               rectangles with panel_region_add().  Returns the
 *               cursor's end.
 *   click()     runs the action for the region the last ButtonPress
 *               routed here; multi-part applets (the pills) read the
 *               matched region's action id via panel_hit_action().
 *   wheel(up)   optional: scroll wheel over the applet (+1/-1).
 *
 * panel_update() calls the draw hooks at their laid-out positions;
 * panel_click()/popover_button() route presses through the hit-region
 * table the draw hooks filled. */
typedef struct PanelApplet {
    const char *name;                       /* applet id, for Docs/debug  */
    PanelSegment segment;                    /* which side of the bar       */
    bool pinned;                             /* never moves to the popover */
    bool status_applet;                      /* powerline-restylable mod.  */
    int  (*width)(void);                     /* desired width; 0 = hidden  */
    int  (*draw)(Window w, int x);           /* paint at x; return end     */
    void (*click)(void);                    /* action for the last hit    */
    void (*wheel)(int up);                  /* scroll over it (+1/-1)     */
} PanelApplet;

/* The registry lives in Applets/applets.c and lists applets in the
 * order they appear inside their segment. */
extern const PanelApplet g_panel_applets[];
extern const int g_panel_applet_count;

/* The [panel] order view (Applets/applets.c): g_panel_applets
 * rearranged by the user's comma list.  Unknown names drop; the
 * unmentioned applets follow in registry order. */
const PanelApplet *const *panel_applets_ordered(int *count);
const PanelApplet *panel_applets_view_at(int index);
void panel_applets_order_refresh(void);

/* ------------------------------------------------------------------ */
/* Launcher (Launcher/launcher.c)                                       */
/* ------------------------------------------------------------------ */

void launcher_init(void);                    /* scan .desktop files         */
void launcher_shutdown(void);                /* release overlay + icon cache */
void launcher_toggle(void);
bool launcher_is_open(void);
bool launcher_is_window(GWindow w);
bool launcher_key(const GalaxyKeyEvent *e);  /* true if consumed            */
void launcher_button(const GalaxyPointerEvent *b);
void launcher_paint(void);
/* Geometry exports: the compositor blurs the backdrop behind the
 * dialog before painting it. */
GWindow launcher_window(void);                /* the overlay window          */
void launcher_dialog_rect(int *x, int *y, int *w, int *h);   /* dialog rect */
bool launcher_app_info(const char *id, char *name, int name_size);
cairo_surface_t *launcher_app_icon_surface(const char *id, int size);
bool launcher_app_id_for_client(Client *c, char *id, int id_size);
bool launcher_launch_id(const char *id);
bool launcher_draw_app_icon(Window w, const char *id,
                            int x, int y, int size);

/* ------------------------------------------------------------------ */
/* OSD (Osd/osd.c)                                                      */
/* ------------------------------------------------------------------ */

/* What the user clicked on a notification bubble.  <action_key> is
 * null when the bubble itself (not one of its action buttons) was
 * clicked — the dismissed-by-user case. */
typedef void (*OsdActionFn)(void *user, uint32_t notification_id,
                            const char *action_key);

void osd_init(void);
void osd_message(const char *title, const char *body);
/* Show one Freedesktop notification bubble (Common/notifications.c is
 * the caller): markup body, urgency styling, optional icon surface
 * (ownership taken) and action buttons; <on_action> reports clicks. */
void osd_notification(uint32_t id, const char *title, const char *body_markup,
                      int expire_timeout_ms, int urgency,
                      cairo_surface_t *icon /* takes ownership */,
                      const char *const *action_keys,
                      const char *const *action_labels, int n_actions,
                      OsdActionFn on_action, void *user);
void osd_notification_close(uint32_t id);
/* A press landed on a bubble window: route to its action buttons. */
void osd_button(const GalaxyPointerEvent *b);
void osd_desktop(int ws);                    /* workspace switch pill       */
void osd_alt_tab(const char *title, int idx, int total);
void osd_alt_tab_clear(void);
void osd_clock_popup(void);
void osd_tick(void);                         /* timers: expire, fade, kill  */
bool osd_is_window(GWindow w);
void osd_expose(GWindow w);
void osd_shutdown(void);                     /* destroy bubbles at exit     */

/* ------------------------------------------------------------------ */
/* Settings GUI (Settings/settings.c)                                   */
/* ------------------------------------------------------------------ */

/* An in-shell configuration window: table-driven rows of toggles,
 * steppers and choice chips over the live config store.  Super+S or
 * Tools/galaxy-settings (a .desktop-launched remote opener) shows it. */
void settings_toggle(void);
bool settings_is_open(void);
bool settings_is_window(GWindow w);
void settings_button(const GalaxyPointerEvent *b);
bool settings_key(const GalaxyKeyEvent *e);  /* true if consumed            */
void settings_paint(void);

#endif /* GALAXY_GALAXY_H */
