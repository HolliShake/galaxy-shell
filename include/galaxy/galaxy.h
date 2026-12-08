/*
 * galaxy.h — GalaxyShell internal header: the module contract.
 *
 * GalaxyShell is a galaxy-themed X11 desktop shell written from scratch in
 * C23 against raw Xlib — no GTK, no Qt, no existing WM/compositor code.  One
 * process, one X connection, one event loop.  The visual identity is
 * **Gruvbox colors with Material-inspired surfaces**: fixed dark/light
 * palette, typography and shapes, frosted-glass blur, plus the procedural
 * nebula wallpaper and drifting aurora curtains.
 *
 * Configuration (galaxy.conf, XDG paths — see Common/config.c and
 * galaxy.conf.example) controls the fonts, color scheme, blur and window
 * corner radius. Application icons follow the
 * freedesktop.org Icon Theme Specification (Common/icontheme.c).
 *
 * Directory map:
 *   include/galaxy/  this header — every cross-module type and function
 *   Common/          global state, theme engine, config, icon themes, util
 *   Compositor/      manual-redirect compositor + procedural wallpaper
 *   Window/          window manager core, frames, tiling, EWMH/ICCCM
 *   Panel/           the top panel bar (window + layout container)
 *   Applets/         the individual panel applets (logo, pills, title,
 *                    tray, clock) and their registry
 *   Taskbar/         floating Material dock: app icons, hover scaling,
 *                    running indicators, minimize/restore animation
 *   Launcher/        .desktop scanner + full-screen run dialog
 *   OSD/             notification bubbles, workspace/alt-tab pills
 *   tools/           xshot (screenshots), galaxy-test (test harness)
 *   tests/           smoke.sh — full Xvfb run with screenshots
 *
 * Include order note: this header includes the C runtime and X headers
 * once so modules stay lean; it is safe to include everywhere.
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

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <X11/extensions/Xrender.h>
#include <X11/Xft/Xft.h>

/* ------------------------------------------------------------------ */
/* Shell constants                                                     */
/* ------------------------------------------------------------------ */

#define GALAXY_NAME       "GalaxyShell"
#define GALAXY_WS_COUNT   6
/* The panel's height is configured ([panel] height, 28..56) and read
 * through panel_height() (Common/theme.c) — no fixed constant. */
#define GALAXY_TITLE_H    30        /* frame title-bar height                 */
#define GALAXY_BORDER     1         /* frame side/bottom border width          */
#define GALAXY_GAP        8         /* tiling gap                             */
#define GALAXY_RESIZE_EDGE 8        /* pointer proximity for resize grabbing  */

/* ------------------------------------------------------------------ */
/* Global state (defined in Common/state.c)                             */
/* ------------------------------------------------------------------ */

/* The one shared Xlib connection; every module talks X through it. */
extern Display *dpy;
extern int      nscreen;          /* "screen" is a libc symbol; avoid clash  */
extern Window   root;             /* root window of nscreen                 */
extern int      sw, sh;           /* screen size, cached for hot paths      */

/* Lifecycle: the main loop runs while true; signal handlers clear it. */
extern bool     g_running;
extern bool     g_composite;      /* compositor active (Manual redirect)    */
extern bool     g_have_argb;      /* 32-bit ARGB visual available            */
extern Visual  *g_argb_visual;
extern Colormap g_argb_cmap;

/* Workspaces: names for the pills/OSD, which desktop is visible, and
 * per-workspace tiling defaults and master-column ratio. */
extern const char *ws_names[GALAXY_WS_COUNT];
extern int  ws_current;
extern bool ws_tiling[GALAXY_WS_COUNT];
extern double ws_master_ratio[GALAXY_WS_COUNT];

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
XftFont *font_get(enum GalaxyFont id);          /* never NULL on failure       */

int  text_width(XftFont *f, const char *utf8);
/* Draw UTF-8 text with its baseline at (x, y) on a window. */
void draw_text(Window w, XftFont *f, int x, int y, const char *utf8, XRenderColor c);
XftDraw *xft_for(Window w);
void xft_forget(Window w);                    /* drop cached XftDraw         */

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
/* Rounded launcher tile with the shared hand-drawn 3x3 grid glyph. */
void    win_launcher_icon(Window w, int x, int y, int size, int radius);
/* Small diamond glyph (four-pointed star) centered at (cx, cy). */
void    win_diamond(Window w, int cx, int cy, int r, XRenderColor c);
/* Semantic Gruvbox color roles; [theme] dark selects dark or light tones. */
typedef enum {
    PAL_BG,                /* background                        */
    PAL_PANEL,             /* panel glass surface               */
    PAL_PRIMARY,           /* Gruvbox orange                    */
    PAL_SECONDARY,         /* Gruvbox purple                    */
    PAL_TERTIARY,          /* Gruvbox yellow                    */
    PAL_AQUA,              /* Gruvbox aqua/green                */
    PAL_TEXT,              /* foreground                        */
    PAL_TEXT_DIM,          /* muted foreground                  */
    PAL_FRAME,             /* outline                            */
    PAL_FRAME_BG,          /* raised surface                     */
    PAL_DANGER,            /* Gruvbox red                        */
    PAL_PRIMARY_CONTAINER, /* selected-row surface               */
    PAL_ON_PRIMARY,        /* text on selected-row surface       */
    PAL_COUNT              /* sentinel: number of roles         */
} PalId;

/* Compact status module with a subtle surface and colored edge marker. */
void win_panel_module(Window w, int x, int y, int wd, int ht, PalId accent);

XRenderColor pal(PalId id);                       /* premultiplied, opaque */
XRenderColor pal_alpha(PalId id, int a);           /* same, custom alpha    */
XRenderColor pal_icon_fallback(unsigned int index); /* Gruvbox tile colors */
const char *pal_name(PalId id);   /* CSS-style #rrggbb, for debugging/docs */

/* ------------------------------------------------------------------ */
/* Util (Common/util.c)                                                */
/* ------------------------------------------------------------------ */

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
unsigned long now_ms(void);
unsigned long long now_us(void);
void spawn(const char *cmd);                 /* run via /bin/sh -c          */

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

/* Freedesktop Notifications service (Common/notifications.c). */
void notifications_init(void);
int  notifications_fill_fds(fd_set *set);
void notifications_dispatch(fd_set *readable);
void notifications_tick(void);
void notifications_shutdown(void);

/* fd_set needs sys/select.h at the user's end: */
#include <sys/select.h>

/* ICCCM/EWMH text property reader (UTF8 or COMPOUND_TEXT); malloc'd. */
char *win_text_prop(Window w, Atom prop);

/* Error traps: swallow async X errors inside critical sections. */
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
Picture icon_get(const char *name, int size);   /* cached; None if absent */
Picture icon_upload_argb(uint8_t *bgra, int w, int h);  /* takes ownership */
int     icon_size(void);       /* the configured icon size              */
void    icons_shutdown(void); /* free the picture cache                */

/* ------------------------------------------------------------------ */
/* Client (Window/)                                                    */
/* ------------------------------------------------------------------ */

typedef struct Client Client;
struct Client {
    Window   win;                /* the actual application window          */
    Window   frame;              /* our reparenting frame                  */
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
    bool     floating;
    bool     transient;
    bool     dock;               /* _NET_WM_WINDOW_TYPE_DOCK: unframed     */
    bool     fullscreen;
    bool     maximized;
    bool     hidden;             /* on a non-visible workspace             */
    bool     minimized;          /* iconified to the taskbar               */
    int      hovered_control;   /* -1 none, 0 close, 1 minimize, 2 maximize */
    bool     urgent;
    bool     take_focus;         /* accepts WM_TAKE_FOCUS                   */
    bool     delete_window;      /* accepts WM_DELETE_WINDOW               */
    Picture  icon_pic;           /* _NET_WM_ICON as a render picture        */
    int      icon_w, icon_h;     /* its native size (for aspect scaling)    */
    bool     icon_loaded;        /* icon property read attempted?          */
    Client  *next, *prev;        /* g_clients: MRU order (focused first)    */
};

extern Client *g_clients;        /* MRU-ordered list of managed clients    */
extern Client *g_focused;

Client *wm_find_client(Window win);
Client *wm_find_frame(Window frame);

/* ------------------------------------------------------------------ */
/* Window manager (Window/wm.c, frames.c, tiling.c, ewmh.c)            */
/* ------------------------------------------------------------------ */

void wm_init(void);               /* select masks, grab keys, adopt wins    */
void wm_dispatch(XEvent *e);      /* feed every event; WM ignores the rest  */
void wm_manage(Window w);
void wm_unmanage(Client *c, bool destroyed);
void wm_focus(Client *c);
void wm_close(Client *c);
void wm_switch_ws(int target, bool show_osd);
void wm_send_to_ws(Client *c, int target);
void wm_arrange(void);            /* re-tile current workspace if tiled      */
void wm_toggle_tiling(void);
void wm_set_fullscreen(Client *c, bool on);
void wm_set_maximized(Client *c, bool on);
void wm_update_title(Client *c);
void wm_cycle_focus(int dir);
void wm_minimize(Client *c);     /* genie-warp down into the taskbar      */
void wm_restore(Client *c);      /* genie-warp back out of the taskbar    */
void wm_on_warp_done(Window frame);  /* compositor: minimize anim finished */
void wm_alt_tab_step(int dir);
void wm_alt_tab_commit(void);
void wm_alt_tab_abort(void);
bool wm_alt_tab_active(void);
void wm_quit_graceful(void);
void wm_restack_panel(void);

/* Robustness: windows that die without the WM ever seeing their
 * Unmap/DestroyNotify (client bugs) are caught by the X error
 * handler and unmanaged here, outside the error dispatch. */
void wm_report_dead_window(Window w);   /* error handler -> queue */
void wm_flush_dead_windows(void);       /* main loop -> unmanage */

/* Frame decoration and pointer operations (frames.c)                    */
void frame_create(Client *c, XWindowAttributes *wa);
void frame_destroy(Client *c);
int  frame_corner_radius(void);
int  frame_shape_rectangles(int width, int height,
                            XRectangle *rects, int capacity);
void frame_draw(Client *c);
void frame_set_geometry(Client *c, int x, int y, int w, int h);
void frame_sync_client(Client *c);           /* resize client into frame   */
void frame_show(Client *c);                  /* map frame (fade-in)        */
void frame_hide(Client *c);                  /* unmap frame, ICCCM iconic  */
void frame_pointer_hover(Client *c, int x, int y);
void frame_pointer_press(Client *c, XButtonEvent *b);
void frame_begin_super_drag(Client *c, unsigned button, int x_root, int y_root);
void frame_pointer_motion(XMotionEvent *m);
void frame_cancel_drag(Client *c);
void frame_pointer_release(void);
bool frame_dragging(void);

/* EWMH/ICCCM (ewmh.c)                                                   */
void ewmh_init(void);
void ewmh_update_net_client_list(void);
void ewmh_update_active(void);
void ewmh_update_current_desktop(void);
void ewmh_client_message(XClientMessageEvent *e);
void ewmh_set_client_states(Client *c);
void icccm_set_state(Client *c, int state);
bool ewmh_is_dock(Window w);

/* protocol atoms shared by wm.c / frames.c (defined in ewmh.c) */
extern Atom a_wm_delete_window, a_wm_take_focus, a_wm_state, a_wm_transient_for;
extern Atom a_net_wm_name, a_net_wm_state, a_net_wm_icon;

/* ------------------------------------------------------------------ */
/* Taskbar (Taskbar/taskbar.c) — the floating Material dock              */
/* ------------------------------------------------------------------ */

void  taskbar_init(void);        /* create + map the floating dock         */
void  taskbar_update(void);     /* redraw dock items (call on any change) */
void  taskbar_click(XButtonEvent *ev);
void  taskbar_motion(XMotionEvent *ev);
void  taskbar_leave(void);
void  taskbar_tick(void);
Window taskbar_window(void);    /* dock window (None before init)         */
int   taskbar_height(void);     /* automatic dock extent from icon + padding */
int   taskbar_corner_radius(void);
int   taskbar_workarea_height(void); /* intellihide dock reserves no area */
bool  taskbar_geometry(int *x, int *y, int *w, int *h);
bool  taskbar_button_rect(Window frame, int *x, int *y, int *w, int *h);
                                /* on-screen rect of <frame>'s button     */
void  taskbar_icon_free(Client *c);   /* free the cached icon picture     */
bool  taskbar_icon_draw(Window w, Client *c, int x, int y, int size);
                                      /* fit the client icon inside a square */

/* ------------------------------------------------------------------ */
/* Compositor (Compositor/compositor.c)                                  */
/* ------------------------------------------------------------------ */

void compositor_init(bool force_off);
bool compositor_active(void);
unsigned long long compositor_frame_interval_us(void);
int  compositor_refresh_rate_hz(void);
void compositor_handle_event(XEvent *e);
void compositor_paint(double t);             /* full-scene repaint        */
void compositor_track_create(Window w, bool override_redirect);
void compositor_track_map(Window w);
void compositor_track_unmap(Window w);
void compositor_track_destroy(Window w);
void compositor_track_geometry(Window w, int width, int height);
void compositor_track_configure(Window w, int x, int y, int width, int height);
void compositor_set_alpha(Window w, double target, bool animate);
void compositor_shutdown(void);

/* Compiz-style minimize/restore warp ("magic lamp"): the window
 * funnels into / out of its taskbar button as horizontal strips.
 * mode: WARP_MINIMIZE animates 0→1 and calls wm_on_warp_done(frame)
 * at completion; WARP_RESTORE animates 1→0.  warp_cancel() drops the
 * animation silently (unmanage, workspace switch). */
enum { WARP_MINIMIZE, WARP_RESTORE };
void compositor_warp_start(Window frame, int mode,
                           int fx, int fy, int fw, int fh,   /* window rect */
                           int tx, int ty);                   /* funnel point */
bool compositor_warp_active(Window frame);
void compositor_warp_cancel(Window frame);

/* Wallpaper (Compositor/wallpaper.c)                                    */
void wallpaper_init(void);
void wallpaper_paint(Picture onto, double t); /* animated scene            */
void wallpaper_install_root_background(void);  /* software-fallback path   */
void wallpaper_reapply(void);                  /* Settings changed a key   */
void wallpaper_shutdown(void);                 /* free the backdrop        */

/* ------------------------------------------------------------------ */
/* Panel (Panel/panel.c + Panel/popover.c)                               */
/* ------------------------------------------------------------------ */

/* The bar is divided into three segments — left, center, right — that
 * are guaranteed never to collide: the layout engine measures every
 * applet, packs each segment into its own box, and moves anything a
 * segment cannot fit into the overflow popover (Panel/popover.c), a
 * system-tray-style popup that slides out below the bar. */
typedef enum {
    SEG_LEFT = 0,                            /* logo, workspace pills      */
    SEG_CENTER,                              /* focused-window title        */
    SEG_RIGHT,                               /* status group, tray, clock   */
} PanelSegment;

void panel_init(void);
void panel_update(void);                     /* relayout + redraw           */
void panel_resize(void);                     /* apply a new [panel] height  */
void panel_click(XButtonEvent *b);
void panel_tick(void);                       /* glide + popover animation   */

/* Is applet <i> currently living in the overflow popover? */
bool panel_applet_overflows(int i);

/* The center segment's current box (panel-local x + width); the title
 * applet centers and truncates itself inside it. */
void panel_center_box(int *x, int *w);

/* Screen x under which the popover should appear (the overflowing
 * segment's chevron), or -1 when nothing overflows. */
int panel_overflow_anchor(void);

/* The overflow popover (Panel/popover.c): renders applets a segment
 * could not fit, system-tray style, sliding out below the bar. */
void popover_toggle(PanelSegment seg);
void popover_hide(void);
bool popover_is_open(void);
bool popover_is_window(Window w);            /* event routing              */
void popover_button(XButtonEvent *b);        /* clicks + wheel inside      */
void popover_paint(void);                    /* repaint the strip          */
void popover_tick(void);                     /* slide animation driver     */
void popover_panel_changed(void);            /* relayout while open        */
void popover_shutdown(void);

/* Panel/session_menu.c — session actions dropdown. */
void session_menu_toggle(int anchor_x, int anchor_w);
bool session_menu_is_window(Window window);
void session_menu_button(XButtonEvent *event);
void session_menu_expose(Window window);
void session_menu_shutdown(void);

extern Window g_panel_win;
void tray_init(void);
void tray_shutdown(void);
void tray_dispatch(XEvent *e);
void tray_panel_update(void);
Window tray_window(void);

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
 *               the same hook serves both).  Records its hit rectangle
 *               relative to that cursor.  Returns the cursor's end.
 *   hit(px)     reports whether a click at window-local x coordinate
 *               <px> landed inside this applet (the hit rectangles
 *               the last draw() recorded).  Applets with several
 *               interactive parts (the pills) remember which part was
 *               hit so click() can act on it; pure display applets
 *               (title, tray) provide no hit/click at all.
 *   click()     runs the action for the most recent hit().
 *   wheel(up)   optional: scroll wheel over the applet (+1/-1).
 *
 * panel_update() calls the draw hooks at their laid-out positions and
 * panel_click()/popover_button() route presses to the matching applet. */
typedef struct PanelApplet {
    const char *name;                       /* applet id, for docs/debug  */
    PanelSegment segment;                    /* which third of the bar     */
    bool pinned;                             /* never moves to the popover */
    int  (*width)(void);                     /* desired width; 0 = hidden  */
    int  (*draw)(Window w, int x);           /* paint at x; return end     */
    bool (*hit)(int px);                     /* click inside this applet?  */
    void (*click)(void);                    /* action for the last hit    */
    void (*wheel)(int up);                  /* scroll over it (+1/-1)     */
} PanelApplet;

/* The registry lives in Applets/applets.c and lists applets in the
 * order they appear inside their segment. */
extern const PanelApplet g_panel_applets[];
extern const int g_panel_applet_count;

/* ------------------------------------------------------------------ */
/* Launcher (Launcher/launcher.c)                                       */
/* ------------------------------------------------------------------ */

void launcher_init(void);                    /* scan .desktop files         */
void launcher_toggle(void);
bool launcher_is_open(void);
bool launcher_is_window(Window w);
bool launcher_key(XKeyEvent *e);             /* true if consumed            */
void launcher_button(XButtonEvent *b);
void launcher_paint(void);
/* Geometry exports: the compositor blurs the backdrop behind the
 * dialog before painting it. */
Window launcher_window(void);                /* the overlay window          */
void launcher_dialog_rect(int *x, int *y, int *w, int *h);   /* dialog rect */

/* ------------------------------------------------------------------ */
/* OSD (Osd/osd.c)                                                      */
/* ------------------------------------------------------------------ */

void osd_init(void);
void osd_message(const char *title, const char *body);
void osd_notification(uint32_t id, const char *title, const char *body,
                      int expire_timeout_ms);
void osd_notification_close(uint32_t id);
void osd_desktop(int ws);                    /* workspace switch pill       */
void osd_alt_tab(const char *title, int idx, int total);
void osd_alt_tab_clear(void);
void osd_clock_popup(void);
void osd_tick(void);                         /* timers: expire, fade, kill  */
bool osd_is_window(Window w);
void osd_expose(Window w);
void osd_shutdown(void);                     /* destroy bubbles at exit     */

/* ------------------------------------------------------------------ */
/* Settings GUI (Settings/settings.c)                                   */
/* ------------------------------------------------------------------ */

/* An in-shell configuration window: table-driven rows of toggles,
 * steppers and choice chips over the live config store.  Super+S or
 * tools/galaxy-settings (a .desktop-launched remote opener) shows it. */
void settings_toggle(void);
bool settings_is_open(void);
bool settings_is_window(Window w);
void settings_button(XButtonEvent *b);
bool settings_key(XKeyEvent *e);             /* true if consumed            */
void settings_paint(void);

#endif /* GALAXY_GALAXY_H */
