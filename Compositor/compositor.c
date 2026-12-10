/*
 * compositor.c — GalaxyShell's compositor (Compositor/).
 *
 * Loads libXcomposite and libXdamage at runtime (no dev headers
 * needed), redirects all root subwindows to MANUAL mode and repaints
 * the scene itself: animated galaxy wallpaper (wallpaper.c), soft
 * shadows, and alpha fade-ins.  Repaints are damage-tracked — a frame
 * in which nothing changed draws nothing (see compositor_paint).  The
 * X server continues to draw its hardware cursor.  When the COMPOSITE
 * extension is missing (or GALAXY_NO_COMPOSITE=1) the shell falls back
 * to classic server-side rendering.
 *
 * The compositor paints at the shell's animation rate (see main.c);
 * named-window pixmaps alias the server-side window buffers, so client
 * updates appear on the next frame.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include <cairo/cairo.h>
#include <dlfcn.h>
#include <X11/extensions/Xrandr.h>

/* ------------------------------------------------------------------ */
/* Runtime-loaded XComposite entry points                               */
/* ------------------------------------------------------------------ */

#define COMPOSITE_REDIRECT_MANUAL 1

/* Function signatures of the three XComposite calls we need; resolved
 * from libXcomposite.so.1 with dlsym so the build needs no headers. */
typedef void   (*FN_RedirectSubwindows)(Display *, Window, int);
typedef void   (*FN_UnredirectSubwindows)(Display *, Window);
typedef Pixmap (*FN_NameWindowPixmap)(Display *, Window);

static FN_RedirectSubwindows   f_redirect_subwindows;
static FN_UnredirectSubwindows f_unredirect_subwindows;
static FN_NameWindowPixmap     f_name_window_pixmap;

/* ------------------------------------------------------------------ */
/* Runtime-loaded XDamage entry points                                   */
/* ------------------------------------------------------------------ */

/* Damage reports window-content changes.  Only when the extension (and
 * its library) exists can the compositor paint just what changed; with-
 * out it every frame is a full repaint, exactly as before. */
typedef unsigned long GalaxyDamage;         /* XID of a Damage object  */
typedef unsigned long GalaxyXRegion;         /* XID of an XFixes region */

typedef int  (*FN_DamageQueryExtension)(Display *, int *, int *);
typedef GalaxyDamage (*FN_DamageCreate)(Display *, Drawable, int);
typedef void (*FN_DamageDestroy)(Display *, GalaxyDamage);
typedef void (*FN_DamageSubtract)(Display *, GalaxyDamage,
                                  GalaxyXRegion, GalaxyXRegion);

#define GALAXY_DAMAGE_REPORT_RAW_RECTANGLES 0
#define GALAXY_DAMAGE_NOTIFY 0               /* first XDamage event    */

/* XDamageNotifyEvent, as the wire protocol defines it (no header). */
typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    int level;
    Bool more;
    GalaxyDamage damage;
    GalaxyXRegion area;
    Drawable drawable;
    short x, y;
    unsigned short width, height;
} GalaxyDamageNotifyEvent;

static FN_DamageQueryExtension f_damage_query_extension;
static FN_DamageCreate         f_damage_create;
static FN_DamageDestroy        f_damage_destroy;
static FN_DamageSubtract       f_damage_subtract;
static int damage_event_base = -1;
static bool damage_available;
static unsigned fps_frames;
static double fps_sample_at;
static int fps_measured;

/* ------------------------------------------------------------------ */
/* Damage list: what has to be repainted on the next frame              */
/* ------------------------------------------------------------------ */

enum { DAMAGE_MAX = 512 };
static XRectangle damage_rects[DAMAGE_MAX];
static int damage_n;
static bool damage_full;                     /* full-screen repaint    */

static void damage_reset(void)
{
    damage_n = 0;
    damage_full = !damage_available;          /* no XDamage: repaint all */
}

/*
 * damage_add() — mark a screen rectangle as changed.  Clips to the
 * screen; a rectangle that covers everything, or a list that overflows,
 * degrades to a single full repaint (still correct, just less cheap).
 */
static void damage_add(int x, int y, int w, int h)
{
    if (damage_full || w <= 0 || h <= 0)
        return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > sw) w = sw - x;
    if (y + h > sh) h = sh - y;
    if (w <= 0 || h <= 0)
        return;
    if (x == 0 && y == 0 && w >= sw && h >= sh) {
        damage_full = true;                    /* everything: skip clip   */
        return;
    }
    if (damage_n == DAMAGE_MAX) {
        damage_full = true;                    /* too many pieces        */
        return;
    }
    damage_rects[damage_n].x = (short)x;
    damage_rects[damage_n].y = (short)y;
    damage_rects[damage_n].width = (unsigned short)w;
    damage_rects[damage_n].height = (unsigned short)h;
    damage_n++;
}

/*
 * compositor_damage_rect() — the wallpaper module reports the animated
 * parts of the backdrop this way (curtain bands, twinkling stars,
 * shooting stars) during wallpaper_advance().
 */
void compositor_damage_rect(int x, int y, int w, int h)
{
    damage_add(x, y, w, h);
}

/* ------------------------------------------------------------------ */
/* Root tree cache                                                       */
/* ------------------------------------------------------------------ */

/* compositor_paint() needs the root children in stacking order, but a
 * fresh XQueryTree is a synchronous round trip every frame.  The cached
 * copy is refetched only after an event that can have changed it (see
 * compositor_handle_event); a frame where nothing happened costs no
 * server communication at all. */
static Window *tree_children;
static unsigned tree_n;
static bool tree_dirty = true;

/* perf counters (GALAXY_PERF_DEBUG=1), reported by dbg_note() below */
static unsigned long long dbg_paints, dbg_skips, dbg_fulls, dbg_events;
static unsigned long long dbg_tree_refetch, dbg_rects;
unsigned long long dbg_ticks;              /* set by wallpaper.c */

static bool tree_query(Window **children, unsigned *n)
{
    if (!tree_dirty) {
        *children = tree_children;
        *n = tree_n;
        return true;
    }
    Window r, p, *c;
    unsigned cn;
    dbg_tree_refetch++;
    if (!XQueryTree(dpy, root, &r, &p, &c, &cn))
        return false;
    XFree(tree_children);                     /* the previous array    */
    tree_children = c;
    tree_n = cn;
    tree_dirty = false;
    *children = c;
    *n = cn;
    return true;
}

static void tree_invalidate(void)
{
    tree_dirty = true;
}

/* ------------------------------------------------------------------ */
/* Debug counters (GALAXY_PERF_DEBUG=1): what the compositor did        */
/* ------------------------------------------------------------------ */

static double dbg_last_report;
static unsigned long long dbg_ms_pre, dbg_ms_adv, dbg_ms_paint;
static unsigned long long dbg_ms_tops, dbg_ms_copy, dbg_ms_forget;

static bool dbg_on(void)
{
    static int enabled = -1;
    if (enabled < 0)
        enabled = getenv("GALAXY_PERF_DEBUG") != nullptr;
    return enabled != 0;
}

/* one monotonic clock read helper, µs */
static unsigned long long dbg_us(void)
{
    return now_us();
}

static void dbg_note(double t){
    if (!dbg_on())
        return;
    if (dbg_last_report == 0.0) {
        dbg_last_report = t;
        return;
    }
    if (t - dbg_last_report < 5.0)
        return;
    fprintf(stderr, GALAXY_NAME " perf: %.0fs paints=%llu skips=%llu "
            "full=%llu ticks=%llu events=%llu treeq=%llu rects=%llu | "
            "ms: pre=%.1f adv=%.1f paint=%.1f tops=%.1f copy=%.1f forget=%.1f\n",
            t - dbg_last_report, dbg_paints, dbg_skips, dbg_fulls,
            dbg_ticks, dbg_events, dbg_tree_refetch, dbg_rects,
            dbg_ms_pre / 1000.0, dbg_ms_adv / 1000.0, dbg_ms_paint / 1000.0,
            dbg_ms_tops / 1000.0, dbg_ms_copy / 1000.0, dbg_ms_forget / 1000.0);
    dbg_paints = dbg_skips = dbg_fulls = dbg_events = 0;
    dbg_ticks = dbg_tree_refetch = dbg_rects = 0;
    dbg_ms_pre = dbg_ms_adv = dbg_ms_paint = dbg_ms_tops = 0;
    dbg_ms_copy = dbg_ms_forget = 0;
    dbg_last_report = t;
}

/* ------------------------------------------------------------------ */
/* Toplevel bookkeeping (direct children of the root window)            */
/* ------------------------------------------------------------------ */

/*
 * One tracked toplevel window.  A frame, the panel, the launcher, an
 * OSD bubble — anything directly on the root.  The struct caches the
 * server-side resources needed to draw the window into the scene and
 * the fade animation state; it exists even for windows that are not
 * currently mapped (unmapped ones just draw nothing).
 */
typedef struct Top {
    Window   w;
    Pixmap   pm;            /* named window pixmap (aliases live buffer) */
    Picture  pic;           /* picture wrapping pm                        */
    Pixmap   move_pm;       /* stable snapshot while a frame is moved     */
    Picture  move_pic;
    int      move_w, move_h;
    int      layout_x, layout_y, layout_w, layout_h;
    int      layout_to_x, layout_to_y, layout_to_w, layout_to_h;
    double   layout_t0;
    bool     layout_pending;
    bool     layout_animating;
    Picture  clip_pic;      /* scene destination with this window's clip  */
    Pixmap   fade_pm;       /* scratch buffer for alpha multiplication    */
    Picture  fade_pic;
    Pixmap   rounded_mask_pm;
    Picture  rounded_mask_pic;
    Pixmap   shadow_pm;
    Picture  shadow_pic;
    int      shadow_w, shadow_h;
    int      shadow_radius;
    int      shadow_src_w, shadow_src_h;
    Pixmap   shadow_scaled_pm;   /* shadow pre-scaled to its draw size  */
    Picture  shadow_scaled_pic;
    int      shadow_scaled_w, shadow_scaled_h;
    GalaxyDamage dmg;           /* content-change tracking (XDamage)   */
    int      rounded_mask_w, rounded_mask_h, rounded_mask_radius;
    int      wd, ht;        /* last-known window size                     */
    int      x, y;          /* root-relative position                     */
    bool     mapped;
    bool     no_pic;        /* input-only or unfetchable                  */
    double   alpha, target; /* fade animation: current and goal opacity   */
    double   opacity;       /* _NET_WM_WINDOW_OPACITY, a constant factor  */
    double   pop_t0;        /* paint time the pop-in curve started        */
    bool     pop_done;      /* pop-in curve finished (scale is 1.0)       */
    int      gx, gy;        /* ghost snapshot position (screen coords)    */
    int      dx, dy, dw, dh; /* the rectangle the last frame drew it in   */
    bool     ghost;         /* fading-out close snapshot, lives in <ghosts> */
    double   ghost_t0;      /* paint time the ghost's curve started         */
    double   ghost_a0;      /* the window's opacity when it was snapshotted */
    unsigned order;         /* last index in the root stacking order      */
    unsigned long long drawn_no; /* number of the last frame that drew it   */
    bool     seen;          /* repainted this frame                       */
    struct Top *next;
} Top;

static Top *tops        = nullptr;   /* every tracked toplevel, LIFO list */
static Top *ghosts      = nullptr;   /* closing snapshots, fading out    */
static unsigned long long frame_no; /* frames painted so far            */
static Pixmap scene_pm = None;       /* offscreen backing for one frame   */
static Picture root_pic = None;      /* completed scene, rendered offscreen */
static Picture screen_pic = None;   /* visible root window                */
static int randr_event_base = -1;
static bool randr_available;
static int refresh_rate_hz = 60;
static unsigned long long frame_interval_us = 16667;
static bool refresh_rate_detected;
static bool clip_picture_warned;
static bool rounded_mask_warned;
static double scene_time;

/*
 * top_find() — look up the Top of window <w>, nullptr if untracked.
 */
static Top *top_find(Window w)
{
    for (Top *t = tops; t; t = t->next)
        if (t->w == w)
            return t;
    return nullptr;
}

/*
 * damage_forget_regions() — clear every tracked window's accumulated
 * XDamage region after a frame consumed its reports, so the server
 * does not keep the area alive (and does not grow) forever.
 */
static void damage_forget_regions(void)
{
    if (!damage_available || !f_damage_subtract)
        return;
    for (Top *t = tops; t; t = t->next)
        if (t->dmg)
            f_damage_subtract(dpy, t->dmg, None, None);
    for (Top *g = ghosts; g; g = g->next)
        if (g->dmg)
            f_damage_subtract(dpy, g->dmg, None, None);
}

/*
 * top_get() — find or lazily create the Top of window <w>.  New entries
 * start fully opaque; the fade-in only starts when the window maps.
 */
static Top *top_get(Window w)
{
    Top *t = top_find(w);
    if (t)
        return t;
    t = xmalloc(sizeof *t);
    memset(t, 0, sizeof *t);
    t->w = w;
    t->alpha = t->target = 1.0;
    t->opacity = 1.0;
    t->pop_done = true;                   /* no pop-in before the first map */
    t->next = tops;                    /* push at the list head */
    tops = t;
    return t;
}

/*
 * top_release_buffers() — drop a Top's server-side pixmaps/pictures.
 * Called when the named pixmap went stale (resize/unmap) — the next
 * paint recreates them from the window's current state.
 */
static void top_release_buffers(Top *t)
{
    if (t->move_pic)
        XRenderFreePicture(dpy, t->move_pic);
    if (t->move_pm)
        XFreePixmap(dpy, t->move_pm);
    if (t->pic)
        XRenderFreePicture(dpy, t->pic);
    if (t->clip_pic)
        XRenderFreePicture(dpy, t->clip_pic);
    if (t->rounded_mask_pic)
        XRenderFreePicture(dpy, t->rounded_mask_pic);
    if (t->rounded_mask_pm)
        XFreePixmap(dpy, t->rounded_mask_pm);
    if (t->pm)
        XFreePixmap(dpy, t->pm);
    if (t->fade_pic)
        XRenderFreePicture(dpy, t->fade_pic);
    if (t->fade_pm)
        XFreePixmap(dpy, t->fade_pm);
    if (t->shadow_pic)
        XRenderFreePicture(dpy, t->shadow_pic);
    if (t->shadow_pm)
        XFreePixmap(dpy, t->shadow_pm);
    if (t->shadow_scaled_pic)
        XRenderFreePicture(dpy, t->shadow_scaled_pic);
    if (t->shadow_scaled_pm)
        XFreePixmap(dpy, t->shadow_scaled_pm);
    if (t->dmg && f_damage_destroy)
        f_damage_destroy(dpy, t->dmg);        /* no more content reports */
    t->dmg = 0;
    t->pic = t->clip_pic = t->fade_pic = t->rounded_mask_pic = None;
    t->pm = t->fade_pm = None;
    t->move_pic = None;
    t->move_pm = None;
    t->move_w = t->move_h = 0;
    t->rounded_mask_pm = None;
    t->rounded_mask_w = t->rounded_mask_h = t->rounded_mask_radius = 0;
    t->shadow_pic = None;
    t->shadow_pm = None;
    t->shadow_w = t->shadow_h = 0;
    t->shadow_radius = 0;
    t->shadow_src_w = t->shadow_src_h = 0;
    t->shadow_scaled_pic = None;
    t->shadow_scaled_pm = None;
    t->shadow_scaled_w = t->shadow_scaled_h = 0;
}

static double rounded_rect_distance(double px, double py,
                                   double cx, double cy,
                                   double half_w, double half_h,
                                   double radius)
{
    double qx = fabs(px - cx) - (half_w - radius);
    double qy = fabs(py - cy) - (half_h - radius);
    double outside = hypot(fmax(qx, 0.0), fmax(qy, 0.0));
    double inside = fmin(fmax(qx, qy), 0.0);
    return outside + inside - radius;
}

static bool top_rounded_mask_create(Top *t, int w, int h, int radius)
{
    if (radius > w / 2)
        radius = w / 2;
    if (radius > h / 2)
        radius = h / 2;
    if (radius < 1 || w < 1 || h < 1 || !g_argb_visual)
        return false;
    if (t->rounded_mask_pic && t->rounded_mask_w == w &&
            t->rounded_mask_h == h &&
            t->rounded_mask_radius == radius)
        return true;

    if (t->rounded_mask_pic)
        XRenderFreePicture(dpy, t->rounded_mask_pic);
    if (t->rounded_mask_pm)
        XFreePixmap(dpy, t->rounded_mask_pm);
    t->rounded_mask_pic = None;
    t->rounded_mask_pm = None;
    t->rounded_mask_w = t->rounded_mask_h = t->rounded_mask_radius = 0;

    if ((size_t)w > SIZE_MAX / (size_t)h ||
            (size_t)w * (size_t)h > SIZE_MAX / sizeof(uint32_t))
        return false;
    size_t count = (size_t)w * (size_t)h;
    uint32_t *pixels = xmalloc(count * sizeof *pixels);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            double distance = rounded_rect_distance(
                (double)x + 0.5, (double)y + 0.5,
                w / 2.0, h / 2.0, w / 2.0, h / 2.0, radius);
            double coverage = 0.5 - distance;
            if (coverage < 0.0)
                coverage = 0.0;
            if (coverage > 1.0)
                coverage = 1.0;
            pixels[(size_t)y * (size_t)w + (size_t)x] =
                (uint32_t)(coverage * 255.0 + 0.5) << 24;
        }
    }

    XImage *image = XCreateImage(dpy, g_argb_visual, 32, ZPixmap, 0,
                                 (char *)pixels, (unsigned)w, (unsigned)h,
                                 32, 0);
    if (!image) {
        free(pixels);
        return false;
    }
    Pixmap pm = XCreatePixmap(dpy, root, (unsigned)w, (unsigned)h, 32);
    if (!pm) {
        XDestroyImage(image);
        return false;
    }
    GC gc = XCreateGC(dpy, pm, 0, nullptr);
    if (!gc) {
        XFreePixmap(dpy, pm);
        XDestroyImage(image);
        return false;
    }
    XPutImage(dpy, pm, gc, image, 0, 0, 0, 0,
              (unsigned)w, (unsigned)h);
    XFreeGC(dpy, gc);
    XDestroyImage(image);

    XRenderPictFormat *fmt =
        XRenderFindStandardFormat(dpy, PictStandardARGB32);
    Picture pic = fmt ? XRenderCreatePicture(dpy, pm, fmt, 0, nullptr) : None;
    if (!pic) {
        XFreePixmap(dpy, pm);
        return false;
    }
    t->rounded_mask_pm = pm;
    t->rounded_mask_pic = pic;
    t->rounded_mask_w = w;
    t->rounded_mask_h = h;
    t->rounded_mask_radius = radius;
    return true;
}

static int top_shadow_margin(Top *t)
{
    (void)t;
    return 14;
}

static bool top_shadow_create(Top *t, int w, int h)
{
    enum { scale = 2 };
    bool dock = t->w == taskbar_window();
    int margin = top_shadow_margin(t);
    Client *framed_client = wm_find_frame(t->w);
    int radius = dock ? taskbar_corner_radius()
        : frame_client_corner_radius(framed_client);
    if (t->shadow_pic && t->shadow_w == w && t->shadow_h == h &&
            t->shadow_radius == radius)
        return true;
    if (t->shadow_pic || t->shadow_pm) {
        if (t->shadow_pic)
            XRenderFreePicture(dpy, t->shadow_pic);
        if (t->shadow_pm)
            XFreePixmap(dpy, t->shadow_pm);
        t->shadow_pic = None;
        t->shadow_pm = None;
        if (t->shadow_scaled_pic)      /* the scaled copy matches the old */
            XRenderFreePicture(dpy, t->shadow_scaled_pic);
        if (t->shadow_scaled_pm)
            XFreePixmap(dpy, t->shadow_scaled_pm);
        t->shadow_scaled_pic = None;
        t->shadow_scaled_pm = None;
        t->shadow_scaled_w = t->shadow_scaled_h = 0;
    }
    if (!g_argb_visual || w < 1 || h < 1)
        return false;

    int canvas_w = w + 2 * margin;
    int canvas_h = h + 2 * margin;
    int src_w = (canvas_w + scale - 1) / scale;
    int src_h = (canvas_h + scale - 1) / scale;
    size_t count = (size_t)src_w * (size_t)src_h;
    uint32_t *pixels = xmalloc(count * sizeof *pixels);
    memset(pixels, 0, count * sizeof *pixels);

    double max_radius = fmin(w, h) / 2.0;
    if (radius > max_radius)
        radius = max_radius;
    double cx = margin + 1.0 + w / 2.0;
    double cy = margin + 2.0 + h / 2.0;
    double sigma = 4.0;
    double strength = dock ? 0.12 : 0.08;
    for (int sy = 0; sy < src_h; sy++) {
        double py = ((double)sy + 0.5) * canvas_h / src_h;
        for (int sx = 0; sx < src_w; sx++) {
            double px = ((double)sx + 0.5) * canvas_w / src_w;
            double d = rounded_rect_distance(px, py, cx, cy,
                                             w / 2.0, h / 2.0, radius);
            if (d > 0.0) {
                double alpha = strength * exp(-(d * d) / (2.0 * sigma * sigma));
                pixels[(size_t)sy * src_w + sx] =
                    (uint32_t)(alpha * 255.0 + 0.5) << 24;
            }
        }
    }

    XImage *image = XCreateImage(dpy, g_argb_visual, 32, ZPixmap, 0,
                                 (char *)pixels, (unsigned)src_w,
                                 (unsigned)src_h, 32, 0);
    if (!image) {
        free(pixels);
        return false;
    }
    Pixmap pm = XCreatePixmap(dpy, root, (unsigned)src_w,
                              (unsigned)src_h, 32);
    if (!pm) {
        XDestroyImage(image);
        return false;
    }
    GC gc = XCreateGC(dpy, pm, 0, nullptr);
    if (!gc) {
        XFreePixmap(dpy, pm);
        XDestroyImage(image);
        return false;
    }
    XPutImage(dpy, pm, gc, image, 0, 0, 0, 0,
              (unsigned)src_w, (unsigned)src_h);
    XFreeGC(dpy, gc);
    XDestroyImage(image);

    XRenderPictFormat *fmt = XRenderFindStandardFormat(dpy, PictStandardARGB32);
    Picture pic = fmt ? XRenderCreatePicture(dpy, pm, fmt, 0, nullptr) : None;
    if (!pic) {
        XFreePixmap(dpy, pm);
        return false;
    }
    t->shadow_pm = pm;
    t->shadow_pic = pic;
    t->shadow_w = w;
    t->shadow_h = h;
    t->shadow_radius = radius;
    t->shadow_src_w = src_w;
    t->shadow_src_h = src_h;
    return true;
}

/*
 * top_destroy() — remove and free the Top of window <w> entirely
 * (the window left the root tree).
 */
static void top_destroy(Window w)
{
    Top **pp = &tops;
    while (*pp) {                       /* walk until we find it */
        if ((*pp)->w == w) {
            Top *t = *pp;
            *pp = t->next;              /* unlink */
            int m = t->shadow_pic ? top_shadow_margin(t) : 4;
            damage_add(t->dx - m, t->dy - m, t->dw + 2 * m, t->dh + 2 * m);
            top_release_buffers(t);
            free(t);
            return;
        }
        pp = &(*pp)->next;
    }
}

/*
 * top_unlink() — take <t> out of the window-keyed list without freeing it
 * (a ghost keeps its struct and buffers, but must no longer be found by
 * its XID: the window behind it is about to be destroyed).
 */
static void top_unlink(Top *t)
{
    Top **pp = &tops;
    while (*pp) {
        if (*pp == t) {
            *pp = t->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

/* ------------------------------------------------------------------ */
/* Frame rate / animation                                               */
/* ------------------------------------------------------------------ */

#define FADE_REMAINDER 0.02
static double fade_step;

/*
 * anim_on() — the master [animation] enabled switch; every timed
 * effect (fades, pops, the genie, ghost fade-outs) checks it.  Cached
 * per config generation so the Settings GUI can flip it live.
 */
static bool anim_on(void)
{
    static bool on = true, primed = false;
    static unsigned gen = 0;
    if (!primed || gen != config_generation()) {
        on = cfg_bool("animation.enabled", DEFAULT_CONFIG_ANIMATION_ENABLED);
        primed = true;
        gen = config_generation();
    }
    return on;
}

/*
 * fade_seconds() — the [animation] fade_ms setting as seconds.
 */
static double fade_seconds(void)
{
    int ms = cfg_int("animation.fade_ms", DEFAULT_CONFIG_ANIMATION_FADE_MS,
                     60, 600);
    return (double)ms / 1000.0;
}

/*
 * warp_seconds() / warp_bands() — the genie's duration and strip
 * count, from [animation] genie_ms / genie_bands.
 */
static double warp_seconds(void)
{
    return (double)cfg_int("animation.genie_ms",
                           DEFAULT_CONFIG_ANIMATION_GENIE_MS, 120, 600) / 1000.0;
}

static int warp_bands(void)
{
    return cfg_int("animation.genie_bands",
                   DEFAULT_CONFIG_ANIMATION_GENIE_BANDS, 16, 256);
}

static void compositor_update_refresh_rate(void)
{
    XRRScreenConfiguration *config = XRRGetScreenInfo(dpy, root);
    if (!config)
        return;
    short rate = XRRConfigCurrentRate(config);
    XRRFreeScreenConfigInfo(config);
    if (rate < 10 || rate > 1000)
        return;
    if (!refresh_rate_detected || refresh_rate_hz != rate)
        fprintf(stderr, GALAXY_NAME ": display refresh rate: %d Hz\n", rate);
    refresh_rate_hz = rate;
    frame_interval_us = (1000000ULL + (unsigned long long)rate / 2) /
                        (unsigned long long)rate;
    refresh_rate_detected = true;
}

/*
 * apply_fps_cap() — fold the [compositor] fps_cap (0 = auto) into the
 * effective frame interval.  Called whenever the refresh rate is
 * (re)detected and whenever the config generation moves, so the
 * Settings GUI can cap the repaint rate live.  30..120 are the sane
 * bounds; anything else behaves as auto.
 */
static void apply_fps_cap(void)
{
    if (!refresh_rate_detected)
        return;                          /* nothing to cap yet */
    int cap = cfg_int("compositor.fps_cap",
                      DEFAULT_CONFIG_COMPOSITOR_FPS_CAP, 0, 120);
    if (cap < 30)
        return;                          /* 0..29: auto */
    if (cap < refresh_rate_hz) {
        refresh_rate_hz = cap;
        frame_interval_us = (1000000ULL + (unsigned long long)cap / 2) /
                            (unsigned long long)cap;
    }
}

static void compositor_init_refresh_rate(void)
{
    int error_base, major = 1, minor = 0;
    if (!XRRQueryExtension(dpy, &randr_event_base, &error_base)) {
        fprintf(stderr, GALAXY_NAME
                ": RandR refresh rate unavailable; using 60 fps\n");
        return;
    }
    randr_available = true;
    long event_mask = RRScreenChangeNotifyMask;
    if (XRRQueryVersion(dpy, &major, &minor) &&
            (major > 1 || (major == 1 && minor >= 2)))
        event_mask |= RRCrtcChangeNotifyMask | RROutputChangeNotifyMask;
    XRRSelectInput(dpy, root, event_mask);
    compositor_update_refresh_rate();
    if (!refresh_rate_detected)
        fprintf(stderr, GALAXY_NAME
                ": display refresh rate unavailable; using 60 fps\n");
}

unsigned long long compositor_frame_interval_us(void)
{
    static unsigned gen = 0;
    if (gen != config_generation()) {     /* cap may have changed live */
        apply_fps_cap();
        gen = config_generation();
    }
    return frame_interval_us;
}

int compositor_refresh_rate_hz(void)
{
    return refresh_rate_hz;
}

int compositor_render_fps(void)
{
    return fps_measured;
}

static void compositor_note_frame(double t)
{
    fps_frames++;
    if (fps_sample_at == 0.0) {
        fps_sample_at = t;
        return;
    }
    double elapsed = t - fps_sample_at;
    if (elapsed < 1.0)
        return;
    fps_measured = (int)((double)fps_frames / elapsed + 0.5);
    fps_frames = 0;
    fps_sample_at = t;
}

void compositor_handle_event(XEvent *e)
{
    /* Window content changed: mark the piece of the scene that shows
     * it.  Raw-rectangle reports arrive in the window's own space, so
     * they shift by the Top's position. */
    if (damage_available && e->type == damage_event_base + GALAXY_DAMAGE_NOTIFY) {
        GalaxyDamageNotifyEvent *de = (GalaxyDamageNotifyEvent *)e;
        dbg_events++;
        Top *t = top_find(de->drawable);
        if (t)
            damage_add(t->x + de->x, t->y + de->y, de->width, de->height);
        return;
    }
    /* Everything that can have changed the root tree's membership or
     * stacking order invalidates the cached XQueryTree result. */
    if (e->type == CreateNotify || e->type == DestroyNotify ||
            e->type == ReparentNotify || e->type == CirculateNotify ||
            e->type == ConfigureNotify || e->type == MapNotify ||
            e->type == UnmapNotify)
        tree_invalidate();
    if (!randr_available)
        return;
    if (e->type == randr_event_base + RRScreenChangeNotify) {
        XRRUpdateConfiguration(e);
        compositor_update_refresh_rate();
        damage_full = true;        /* a resized screen repaints entirely */
        tree_invalidate();
    } else if (e->type == randr_event_base + RRNotify) {
        XRRNotifyEvent *notify = (XRRNotifyEvent *)e;
        if (notify->subtype == RRNotify_CrtcChange ||
                notify->subtype == RRNotify_OutputChange)
            compositor_update_refresh_rate();
    }
}

/* ------------------------------------------------------------------ */
/* Init                                                                 */
/* ------------------------------------------------------------------ */

/*
 * compositor_active() — is the compositor running (manual redirect)?
 */
bool compositor_active(void)
{
    return g_composite;
}

/*
 * pre_scan_existing() — adopt toplevels that were already mapped before
 * the compositor redirected (they get no fade-in; they are simply
 * already there).  Mirrors the WM's own adopt-clients pass.
 */
static void pre_scan_existing(void)
{
    Window rret, pret, *children;
    unsigned n;
    if (!XQueryTree(dpy, root, &rret, &pret, &children, &n))
        return;
    for (unsigned i = 0; i < n; i++) {   /* inspect every toplevel */
        XWindowAttributes wa;
        if (XGetWindowAttributes(dpy, children[i], &wa) &&
            wa.class == InputOutput && wa.map_state == IsViewable) {
            Top *t = top_get(children[i]);
            t->mapped = true;
            t->alpha = 1.0;              /* no fade for pre-existing ones */
            t->x = wa.x;
            t->y = wa.y;
            t->wd = wa.width;
            t->ht = wa.height;
        }
    }
    XFree(children);
}

/*
 * compositor_init() — try to bring the compositor up, fall back if not.
 *
 * Steps: check the Composite extension exists on this server; dlopen
 * libXcomposite and resolve the entry points; redirect all root
 * subwindows to MANUAL; create an offscreen scene picture and a root
 * picture with IncludeInferiors for the final copy.  Rendering into the
 * scene first prevents partially painted frames from reaching the
 * display.  Any failure leaves the software path.
 */
void compositor_init(bool force_off)
{
    g_composite = false;

    if (!force_off && !getenv("GALAXY_NO_COMPOSITE")) {
        int op, evb, errb;
        if (XQueryExtension(dpy, "Composite", &op, &evb, &errb)) {
            void *lib = dlopen("libXcomposite.so.1", RTLD_LAZY | RTLD_GLOBAL);
            if (lib) {
                f_redirect_subwindows   = (FN_RedirectSubwindows)dlsym(lib, "XCompositeRedirectSubwindows");
                f_unredirect_subwindows = (FN_UnredirectSubwindows)dlsym(lib, "XCompositeUnredirectSubwindows");
                f_name_window_pixmap    = (FN_NameWindowPixmap)dlsym(lib, "XCompositeNameWindowPixmap");
                if (f_redirect_subwindows && f_name_window_pixmap) {
                    f_redirect_subwindows(dpy, root, COMPOSITE_REDIRECT_MANUAL);
                    XRenderPictFormat *fmt =
                        XRenderFindVisualFormat(dpy, DefaultVisual(dpy, nscreen));
                    if (fmt) {
                        screen_pic = XRenderCreatePicture(dpy, root, fmt, 0, nullptr);
                        scene_pm = XCreatePixmap(dpy, root, (unsigned)sw,
                                                 (unsigned)sh,
                                                 (unsigned)DefaultDepth(dpy, nscreen));
                        if (scene_pm)
                            root_pic = XRenderCreatePicture(dpy, scene_pm, fmt, 0, nullptr);
                    }
                    if (root_pic && screen_pic) {
                        /* IncludeInferiors lets the final copy reach pixels
                         * beneath redirected root children. */
                        XRenderPictureAttributes pa;
                        pa.subwindow_mode = IncludeInferiors;
                        XRenderChangePicture(dpy, screen_pic, CPSubwindowMode, &pa);
                        g_composite = true;
                        pre_scan_existing();
                    } else {
                        fprintf(stderr, GALAXY_NAME ": scene picture failed, "
                                        "falling back to server rendering\n");
                        if (root_pic) XRenderFreePicture(dpy, root_pic);
                        if (screen_pic) XRenderFreePicture(dpy, screen_pic);
                        if (scene_pm) XFreePixmap(dpy, scene_pm);
                        root_pic = screen_pic = None;
                        scene_pm = None;
                        if (f_unredirect_subwindows)
                            f_unredirect_subwindows(dpy, root);
                    }
                }
            }
        }
    }

    wallpaper_init();                     /* the nebula exists either way */

    if (g_composite && !getenv("GALAXY_NO_DAMAGE")) {
        /* XDamage turns repaints from full-screen into region-limited:
         * the shell only gets told (and only repaints) what actually
         * changed.  Without it the compositor paints everything, every
         * frame, exactly as it did before the extension existed. */
        int evb = -1, errb = -1;
        void *lib = dlopen("libXdamage.so.1", RTLD_LAZY | RTLD_GLOBAL);
        if (lib) {
            f_damage_query_extension = (FN_DamageQueryExtension)
                dlsym(lib, "XDamageQueryExtension");
            f_damage_create = (FN_DamageCreate)dlsym(lib, "XDamageCreate");
            f_damage_destroy = (FN_DamageDestroy)dlsym(lib, "XDamageDestroy");
            f_damage_subtract = (FN_DamageSubtract)dlsym(lib, "XDamageSubtract");
            if (f_damage_query_extension && f_damage_create &&
                    f_damage_destroy && f_damage_subtract &&
                    f_damage_query_extension(dpy, &evb, &errb)) {
                damage_event_base = evb;
                damage_available = true;
                damage_reset();
            }
        }
    }

    if (!g_composite) {
        /* Software path: the wallpaper becomes the root background. */
        wallpaper_install_root_background();
    } else {
        compositor_init_refresh_rate();
        fprintf(stderr, GALAXY_NAME ": compositor active "
                        "(Manual redirect, %d fps refresh target)\n",
                compositor_refresh_rate_hz());
    }
}

/*
 * compositor_shutdown() — undo the redirect and free every resource.
 * Unredirecting hands real drawing duty back to the server, so the
 * desktop stays visible after the shell exits.
 */
void compositor_shutdown(void)
{
    if (!g_composite)
        return;
    if (root_pic)
        XRenderFreePicture(dpy, root_pic);
    if (screen_pic)
        XRenderFreePicture(dpy, screen_pic);
    if (scene_pm)
        XFreePixmap(dpy, scene_pm);
    if (tree_children)
        XFree(tree_children);                /* the cached root tree    */
    tree_children = nullptr;
    tree_dirty = true;
    if (f_unredirect_subwindows)
        f_unredirect_subwindows(dpy, root);
    while (tops) {                        /* drain the tracking list */
        Top *t = tops;
        tops = t->next;
        top_release_buffers(t);
        free(t);
    }
    while (ghosts) {                      /* ... and fading snapshots */
        Top *t = ghosts;
        ghosts = t->next;
        top_release_buffers(t);
        free(t);
    }
    root_pic = screen_pic = None;
    scene_pm = None;
    g_composite = false;
}

/* ------------------------------------------------------------------ */
/* Tracking hooks (called from the main event loop)                     */
/* ------------------------------------------------------------------ */

/*
 * compositor_track_create() — a new toplevel appeared on the root.
 * Registering it up front (even while unmapped) keeps draw_top() from
 * having to handle windows it has never seen.
 */
void compositor_track_create(Window w, bool override_redirect)
{
    (void)override_redirect;              /* even OR windows composite */
    if (g_composite)
        top_get(w);
}

/*
 * compositor_track_map() — a toplevel mapped: mark it visible and
 * start its fade-in (every map fades in over fade_ms) together with
 * its pop-in scale (top_pop_scale); disabled together with every
 * other animation by [animation] enabled = false.
 */
void compositor_track_map(Window w)
{
    if (!g_composite)
        return;
    Top *t = top_get(w);
    t->mapped = true;
    t->alpha = 0.0;
    t->target = 1.0;           /* every map fades in */
    t->ghost = false;
    t->pop_t0 = -1.0;          /* latched on the first painted frame */
    t->pop_done = !anim_on();
    damage_add(t->x - 4, t->y - 4, t->wd + 8, t->ht + 8);
}

/*
 * compositor_track_unmap() — a toplevel unmapped: stop drawing it and
 * release its named pixmap (an unviewable window's pixmap is dead).
 *
 * This runs on the UnmapNotify, i.e. after the window is already gone:
 * nothing can be copied from it any more.  A window that should fade out
 * is snapshotted ahead of time by compositor_fade_out().
 */
void compositor_track_unmap(Window w)
{
    Top *t = top_find(w);
    if (!t)
        return;
    /* the window is gone from the next frame on: its rectangle (and the
     * shadow around it) has to return to the backdrop */
    int m = t->shadow_pic ? top_shadow_margin(t) : 4;
    damage_add(t->dx - m, t->dy - m, t->dw + 2 * m, t->dh + 2 * m);
    t->mapped = false;
    top_release_buffers(t);    /* unviewable: named pixmap is dead */
}

/*
 * top_make_ghost() — snapshot a toplevel's last painted appearance so it
 * can fade out instead of vanishing between two frames.
 *
 * The scene buffer still holds the previous frame, so the preferred
 * source is the rectangle the window occupied there: exactly what was on
 * screen, rounded corners and translucency included, independent of what
 * the server did to the window since.  It is only valid for a window that
 * the last frame actually drew (drawn_no); anything else falls back to its
 * named pixmap while that still exists and the window is still viewable.
 *
 * Either way the copy lands in a private pixmap and the Top moves from
 * the window-keyed list to the ghost list, with its XID cleared: the
 * window behind it is about to be destroyed and must not be looked up
 * again.  The ghost keeps the window's last geometry and stacking slot
 * (order) and drifts to alpha 0; draw_top() drops it once it is
 * invisible.
 */
static bool top_make_ghost(Top *t)
{
    /* a window in a genie warp is already animated away, and the scene
     * holds its strips, not the window */
    if (!g_composite || t->wd < 1 || t->ht < 1 || compositor_warp_active(t->w))
        return false;
    XRenderPictFormat *fmt = XRenderFindStandardFormat(dpy, PictStandardARGB32);
    if (!fmt)
        return false;

    Picture source = None;
    int gx = t->x, gy = t->y, gw = t->wd, gh = t->ht;
    bool from_scene = frame_no != 0 && t->drawn_no == frame_no && root_pic;
    if (!from_scene) {
        XWindowAttributes wa;
        if (!t->pic || !XGetWindowAttributes(dpy, t->w, &wa) ||
                wa.map_state != IsViewable)
            return false;
        source = t->pic;
        gx = wa.x;
        gy = wa.y;
        gw = wa.width;
        gh = wa.height;
    } else {
        source = root_pic;
        /* the rectangle the last frame drew, not the configured one: a
         * layout transition may have had the window in flight */
        gx = t->dx;
        gy = t->dy;
        gw = t->dw;
        gh = t->dh;
    }

    Pixmap pm = XCreatePixmap(dpy, root, (unsigned)gw, (unsigned)gh, 32);
    if (!pm)
        return false;
    Picture pic = XRenderCreatePicture(dpy, pm, fmt, 0, nullptr);
    if (!pic) {
        XFreePixmap(dpy, pm);
        return false;
    }
    XRenderComposite(dpy, PictOpSrc, source, None, pic,
                     from_scene ? gx : 0, from_scene ? gy : 0, 0, 0,
                     0, 0, (unsigned)gw, (unsigned)gh);
    top_release_buffers(t);      /* out with the old, in with the copy */
    top_unlink(t);
    t->w = None;                 /* no longer a window of its own */
    t->pm = pm;
    t->pic = pic;
    t->wd = gw;
    t->ht = gh;
    t->gx = gx;
    t->gy = gy;
    t->ghost = true;
    t->ghost_t0 = -1.0;          /* latched on the first painted frame */
    t->no_pic = false;
    t->mapped = true;            /* still drawn this frame */
    t->target = 0.0;             /* fade to nothing */
    t->next = ghosts;            /* joins the fading snapshots */
    ghosts = t;
    return true;
}

/*
 * compositor_fade_out() — keep a toplevel on screen a little longer
 * after it closes: copy its last painted pixels, hand them to the ghost
 * list and let them fade and shrink out over [animation] fade_ms.
 *
 * The window manager calls this for a client frame right before it
 * unmaps or destroys the frame.  Nothing happens with animations off,
 * for a window that has nothing to show (never painted, zero-sized, or in
 * a genie warp); the window then simply disappears as before.  The
 * window's own Top entry is consumed, so the UnmapNotify / DestroyNotify
 * that follow find nothing to do.
 */
void compositor_fade_out(Window w)
{
    Top *t = top_find(w);
    if (!t || !anim_on() || !t->mapped)
        return;
    top_make_ghost(t);
}

/*
 * compositor_track_destroy() — a toplevel left the tree for good:
 * forget it completely.
 */
void compositor_track_destroy(Window w)
{
    top_destroy(w);
}

/*
 * compositor_track_geometry() — invalidate a toplevel's named pixmap
 * after a resize. ConfigureNotify supplies the new size, so position-only
 * notifications avoid a synchronous XGetWindowAttributes round trip.
 */
void compositor_track_geometry(Window w, int width, int height)
{
    Top *t = top_find(w);
    if (!t)
        return;
    bool resized = t->wd != width || t->ht != height;
    t->wd = width;
    t->ht = height;
    if (resized) {
        Pixmap move_pm = t->move_pm;
        Picture move_pic = t->move_pic;
        int move_w = t->move_w, move_h = t->move_h;
        t->move_pm = None;
        t->move_pic = None;
        top_release_buffers(t);
        t->move_pm = move_pm;
        t->move_pic = move_pic;
        t->move_w = move_w;
        t->move_h = move_h;
    }
}

void compositor_track_configure(Window w, int x, int y, int width, int height)
{
    Top *t = top_find(w);
    if (!t)
        return;
    t->x = x;
    t->y = y;
    compositor_track_geometry(w, width, height);
}

cairo_surface_t *compositor_window_preview(Window frame, int max_width,
                                           int max_height)
{
    Top *t = top_find(frame);
    if (!g_composite || !t || !t->pic || t->wd < 1 || t->ht < 1 ||
            max_width < 1 || max_height < 1)
        return nullptr;

    double scale = fmin((double)max_width / t->wd,
                        (double)max_height / t->ht);
    int width = (int)lround(t->wd * scale);
    int height = (int)lround(t->ht * scale);
    if (width < 1) width = 1;
    if (height < 1) height = 1;

    Pixmap pm = XCreatePixmap(dpy, root, (unsigned)width, (unsigned)height, 32);
    XRenderPictFormat *format =
        XRenderFindStandardFormat(dpy, PictStandardARGB32);
    Picture picture = pm && format
        ? XRenderCreatePicture(dpy, pm, format, 0, nullptr) : None;
    if (!picture) {
        if (pm)
            XFreePixmap(dpy, pm);
        return nullptr;
    }

    GalaxyColor background = theme_color(PAL_BG);
    XRenderColor opaque_background = {
        .red = (unsigned short)lround(background.r * 65535.0),
        .green = (unsigned short)lround(background.g * 65535.0),
        .blue = (unsigned short)lround(background.b * 65535.0),
        .alpha = 0xffff,
    };
    XRenderFillRectangle(dpy, PictOpSrc, picture, &opaque_background,
                         0, 0, (unsigned)width, (unsigned)height);

    XTransform transform = {{
        { XDoubleToFixed((double)t->wd / width), 0, 0 },
        { 0, XDoubleToFixed((double)t->ht / height), 0 },
        { 0, 0, XDoubleToFixed(1) },
    }};
    XRenderSetPictureFilter(dpy, t->pic, FilterBest, nullptr, 0);
    XRenderSetPictureTransform(dpy, t->pic, &transform);
    XRenderComposite(dpy, PictOpOver, t->pic, None, picture,
                     0, 0, 0, 0, 0, 0, (unsigned)width, (unsigned)height);
    XTransform identity = {{
        { XDoubleToFixed(1), 0, 0 },
        { 0, XDoubleToFixed(1), 0 },
        { 0, 0, XDoubleToFixed(1) },
    }};
    XRenderSetPictureTransform(dpy, t->pic, &identity);
    XRenderSetPictureFilter(dpy, t->pic, FilterNearest, nullptr, 0);

    XImage *image = XGetImage(dpy, pm, 0, 0, (unsigned)width,
                              (unsigned)height, AllPlanes, ZPixmap);
    cairo_surface_t *surface = nullptr;
    if (image) {
        surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
        if (cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS) {
            unsigned char *pixels = cairo_image_surface_get_data(surface);
            int stride = cairo_image_surface_get_stride(surface);
            for (int y = 0; y < height; y++) {
                uint32_t *row = (uint32_t *)(pixels + (size_t)y * stride);
                for (int x = 0; x < width; x++)
                    row[x] = (uint32_t)XGetPixel(image, x, y);
            }
            cairo_surface_mark_dirty(surface);
        } else {
            cairo_surface_destroy(surface);
            surface = nullptr;
        }
        XDestroyImage(image);
    }

    XRenderFreePicture(dpy, picture);
    XFreePixmap(dpy, pm);
    return surface;
}

void compositor_begin_move_snapshot(Window w)
{
    Top *t = top_find(w);
    if (!t || !t->pic || t->move_pic || t->wd < 1 || t->ht < 1)
        return;
    XRenderPictFormat *fmt =
        XRenderFindStandardFormat(dpy, PictStandardARGB32);
    if (!fmt)
        return;
    Pixmap pm = XCreatePixmap(dpy, root, (unsigned)t->wd, (unsigned)t->ht, 32);
    Picture pic = pm ? XRenderCreatePicture(dpy, pm, fmt, 0, nullptr) : None;
    if (!pic) {
        if (pm)
            XFreePixmap(dpy, pm);
        return;
    }
    XRenderComposite(dpy, PictOpSrc, t->pic, None, pic, 0, 0, 0, 0,
                     0, 0, (unsigned)t->wd, (unsigned)t->ht);
    t->move_pm = pm;
    t->move_pic = pic;
    t->move_w = t->wd;
    t->move_h = t->ht;
}

void compositor_end_move_snapshot(Window w)
{
    Top *t = top_find(w);
    if (!t)
        return;
    if (t->move_pic)
        XRenderFreePicture(dpy, t->move_pic);
    if (t->move_pm)
        XFreePixmap(dpy, t->move_pm);
    t->move_pic = None;
    t->move_pm = None;
    t->move_w = t->move_h = 0;
    t->layout_pending = false;
    t->layout_animating = false;
}

void compositor_layout_transition_begin(Window w)
{
    Top *t = top_find(w);
    if (!t || !anim_on() || t->layout_pending)
        return;

    if (t->layout_animating) {
        double duration = fade_seconds();
        double p = duration > 0.0
            ? anim_in_out_cubic((scene_time - t->layout_t0) / duration)
            : 1.0;
        t->layout_x = (int)lround(t->layout_x +
                                  (t->layout_to_x - t->layout_x) * p);
        t->layout_y = (int)lround(t->layout_y +
                                  (t->layout_to_y - t->layout_y) * p);
        t->layout_w = (int)lround(t->layout_w +
                                  (t->layout_to_w - t->layout_w) * p);
        t->layout_h = (int)lround(t->layout_h +
                                  (t->layout_to_h - t->layout_h) * p);
        t->layout_animating = false;
    } else {
        compositor_begin_move_snapshot(w);
        if (!t->move_pic)
            return;
        t->layout_x = t->x;
        t->layout_y = t->y;
        t->layout_w = t->wd;
        t->layout_h = t->ht;
    }

    t->layout_pending = t->move_pic != None;
}

void compositor_layout_transition_end(Window w, int x, int y,
                                      int width, int height)
{
    Top *t = top_find(w);
    if (!t || !t->layout_pending)
        return;
    t->layout_pending = false;
    if (t->layout_w == width && t->layout_h == height &&
            t->layout_x == x && t->layout_y == y) {
        compositor_end_move_snapshot(w);
        return;
    }
    t->layout_to_x = x;
    t->layout_to_y = y;
    t->layout_to_w = width;
    t->layout_to_h = height;
    t->layout_t0 = scene_time;
    t->layout_animating = true;
}

/*
 * compositor_set_alpha() — set a toplevel's fade target (OSD fade-
 * outs, bubble re-shows).  animate=true lets draw_top() glide toward
 * the target; otherwise the opacity snaps.
 */
void compositor_set_alpha(Window w, double target, bool animate)
{
    Top *t = top_find(w);
    if (!t)
        return;
    t->target = target;
    if (!animate)
        t->alpha = target;
    damage_add(t->x - 4, t->y - 4, t->wd + 8, t->ht + 8);
}

/*
 * compositor_set_opacity() — the _NET_WM_WINDOW_OPACITY factor of a
 * toplevel (0.0..1.0): a constant that multiplies the fade animation
 * at paint time, so windows keep fading through their set opacity.
 * Windows not tracked (or before their first paint) simply ignore it;
 * the next paint after the property changes picks the new value up.
 */
void compositor_set_opacity(Window w, double opacity)
{
    Top *t = top_find(w);
    if (!t)
        return;
    if (opacity < 0.0)
        opacity = 0.0;
    if (opacity > 1.0)
        opacity = 1.0;
    if (opacity == t->opacity)
        return;
    t->opacity = opacity;
    damage_add(t->x - 4, t->y - 4, t->wd + 8, t->ht + 8);
}

/* ------------------------------------------------------------------ */
/* Backdrop blur (Material frosted glass)                              */
/* ------------------------------------------------------------------ */

/*
 * blur_enabled() — is backdrop blur on?  Reads galaxy.conf
 * ([material] blur, default on) once; strength < 2 behaves as off.
 */
static bool blur_enabled(void)
{
    static int enabled = -1;
    static unsigned gen = 0;
    if (enabled < 0 || gen != config_generation()) {
        enabled = cfg_bool("material.blur", DEFAULT_CONFIG_MATERIAL_BLUR) &&
                  cfg_int("material.blur_strength",
                          DEFAULT_CONFIG_MATERIAL_BLUR_STRENGTH, 0, 16) >= 2;
        gen = config_generation();
    }
    return enabled != 0;
}

/*
 * blur_region() — soften a rectangle of the current scene in place.
 *
 * Cheap-but-good blur: downscale the region into a small scratch
 * picture with the server's best filter, then scale it back up —
 * each step averages pixels, and two passes (down+up, repeated for
 * stronger settings) approximate a gaussian frost well enough for
 * glass surfaces.  This runs every frame for the panel strip, so it
 * must stay proportional to the blurred area, not the screen.
 */
static void blur_region(int x, int y, int w, int h)
{
    if (!root_pic)
        return;
    /* clamp the region to the screen */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > sw) w = sw - x;
    if (y + h > sh) h = sh - y;
    if (w < 8 || h < 8)
        return;                              /* too small to matter */

    int s = cfg_int("material.blur_strength",
                    DEFAULT_CONFIG_MATERIAL_BLUR_STRENGTH, 0, 16);
    int f = s / 3;                           /* downscale factor       */
    if (f < 2) f = 2;
    if (f > 5) f = 5;
    int passes = s >= 8 ? 2 : 1;             /* heavier = two passes   */
    int tw = w / f, th = h / f;              /* scratch size           */
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;

    /* One persistent scratch picture, grown as needed: allocating and
     * freeing a server pixmap per blurred region per frame (the panel
     * strip asks for one every frame) churns the X server's object
     * paths for no benefit. */
    static Pixmap blur_pm;
    static Picture blur_pic;
    static int blur_w, blur_h;
    if (!blur_pic || tw > blur_w || th > blur_h) {
        if (blur_pic)
            XRenderFreePicture(dpy, blur_pic);
        if (blur_pm)
            XFreePixmap(dpy, blur_pm);
        blur_w = tw > blur_w ? tw : blur_w;
        blur_h = th > blur_h ? th : blur_h;
        XRenderPictFormat *fmt =
            XRenderFindStandardFormat(dpy, PictStandardARGB32);
        if (!fmt || !(blur_pm = XCreatePixmap(dpy, root, (unsigned)blur_w,
                                              (unsigned)blur_h, 32))) {
            blur_pm = None;
            blur_pic = None;
            blur_w = blur_h = 0;
            return;
        }
        blur_pic = XRenderCreatePicture(dpy, blur_pm, fmt, 0, nullptr);
        if (!blur_pic) {
            XFreePixmap(dpy, blur_pm);
            blur_pm = None;
            blur_w = blur_h = 0;
            return;
        }
    }
    Picture tmp = blur_pic;

    XTransform identity = {{
        { XDoubleToFixed(1), 0, 0 },
        { 0, XDoubleToFixed(1), 0 },
        { 0, 0, XDoubleToFixed(1) },
    }};
    XTransform downscale = {{
        { XDoubleToFixed((double)w / tw), 0, XDoubleToFixed(x) },
        { 0, XDoubleToFixed((double)h / th), XDoubleToFixed(y) },
        { 0, 0, XDoubleToFixed(1) },
    }};
    XTransform upscale = {{
        { XDoubleToFixed((double)tw / w), 0, 0 },
        { 0, XDoubleToFixed((double)th / h), 0 },
        { 0, 0, XDoubleToFixed(1) },
    }};
    /* Keep filter taps beyond either image edge from introducing dark seams. */
    XRenderPictureAttributes pa = { .repeat = RepeatPad };
    XRenderChangePicture(dpy, root_pic, CPRepeat, &pa);
    XRenderChangePicture(dpy, tmp, CPRepeat, &pa);
    for (int i = 0; i < passes; i++) {       /* down, then back up     */
        XRenderSetPictureFilter(dpy, root_pic, FilterBest, nullptr, 0);
        XRenderSetPictureTransform(dpy, root_pic, &downscale);
        XRenderComposite(dpy, PictOpSrc, root_pic, None, tmp,
                         0, 0, 0, 0, 0, 0, (unsigned)tw, (unsigned)th);
        XRenderSetPictureTransform(dpy, root_pic, &identity);
        XRenderSetPictureFilter(dpy, root_pic, FilterNearest, nullptr, 0);
        XRenderSetPictureFilter(dpy, tmp, FilterBest, nullptr, 0);
        XRenderSetPictureTransform(dpy, tmp, &upscale);
        XRenderComposite(dpy, PictOpSrc, tmp, None, root_pic,
                         0, 0, 0, 0, x, y, (unsigned)w, (unsigned)h);
        XRenderSetPictureTransform(dpy, tmp, &identity);
        XRenderSetPictureFilter(dpy, tmp, FilterNearest, nullptr, 0);
    }
    pa.repeat = RepeatNone;
    XRenderChangePicture(dpy, root_pic, CPRepeat, &pa);
    XRenderChangePicture(dpy, tmp, CPRepeat, &pa);
}

/* ------------------------------------------------------------------ */
/* Compiz-style minimize/restore warp ("magic lamp")                     */
/* ------------------------------------------------------------------ */

/*
 * warp — one in-progress genie animation.  The window is drawn as a
 * stack of horizontal strips whose widths and positions funnel toward
 * a target point (its taskbar button); the bottom strips lead, which
 * is what gives the classic pour-your-window-into-the-dock look.
 * t is the shared progress: 0 = window rect, 1 = funneled.  MINIMIZE
 * runs 0→1 and asks the WM to perform the actual hide on completion
 * (wm_on_warp_done); RESTORE runs 1→0 and then hands over to normal
 * drawing.  Timing comes from the compositor's paint clock, so the
 * first frame after warp_start only latches the start time.
 */
typedef struct Warp {
    Window   frame;         /* the frame being warped                    */
    int      mode;          /* WARP_MINIMIZE / WARP_RESTORE             */
    double   t;             /* progress: 0 window .. 1 funneled         */
    double   t0;            /* paint time (s) when the anim started     */
    bool     started;       /* t0 captured on first paint?               */
    int      fx, fy, fw, fh;/* the window's on-screen rect              */
    int      tx, ty;        /* the funnel point (button center)         */
    int      px0, py0, px1, py1;  /* damage: area of the previous frame  */
    struct Warp *next;
} Warp;

static Warp *warps = nullptr;            /* active genie animations      */

/*
 * warp_find() — the animation tracking <frame>, or nullptr.
 */
static Warp *warp_find(Window frame)
{
    for (Warp *w = warps; w; w = w->next)
        if (w->frame == frame)
            return w;
    return nullptr;
}

/*
 * compositor_warp_start() — begin funneling <frame> between its rect
 * and the target point.  Any animation already running on the window
 * is replaced.  For restores the frame's fade is pinned opaque so
 * the normal fade-in doesn't fight the genie.
 */
void compositor_warp_start(Window frame, int mode,
                           int fx, int fy, int fw, int fh, int tx, int ty)
{
    compositor_warp_cancel(frame);
    Warp *w = xmalloc(sizeof *w);
    w->frame = frame;
    w->mode = mode;
    w->t = (mode == WARP_RESTORE) ? 1.0 : 0.0;
    w->t0 = 0;
    w->started = false;
    w->fx = fx; w->fy = fy; w->fw = fw; w->fh = fh;
    w->tx = tx; w->ty = ty;
    w->px0 = w->py0 = w->px1 = w->py1 = 0;  /* no previous sweep yet */
    w->next = warps;
    warps = w;

    if (mode == WARP_RESTORE) {              /* no fade on top of the genie */
        for (Top *tp = tops; tp; tp = tp->next)
            if (tp->w == frame) {
                tp->alpha = 1.0;
                tp->target = 1.0;
                break;
            }
    }
}

/*
 * compositor_warp_active() — is <frame> mid-warp?
 */
bool compositor_warp_active(Window frame)
{
    return warp_find(frame) != nullptr;
}

/*
 * compositor_warp_cancel() — drop <frame>'s animation silently (used
 * when the window unmanages or switches workspaces: nobody is left to
 * receive the completion).
 */
void compositor_warp_cancel(Window frame)
{
    Warp **pp = &warps;
    while (*pp) {
        if ((*pp)->frame == frame) {
            Warp *dead = *pp;
            *pp = dead->next;
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}

/*
 * warp_advance() — move every animation one paint tick forward.
 *
 * <t> is the compositor's paint clock in seconds.  A MINIMIZE warp
 * reaching 1.0 completes: the entry is removed first (the callback
 * may legally start a RESTORE warp on the same frame), then the WM
 * performs the real hide via wm_on_warp_done().  A RESTORE warp at 0
 * simply ends and normal drawing resumes next frame.
 */
static void warp_advance(double t)
{
    Warp **pp = &warps;
    while (*pp) {
        Warp *w = *pp;
        if (!w->started) {                 /* first frame after start */
            w->started = true;
            w->t0 = t;
        }
        double raw = (t - w->t0) / warp_seconds();
        /* Both directions ease out — fast off the mark, soft landing.
         * The symmetric ease that was used before moved 0.4% of the
         * way in the first tenth of the duration, so a minimize looked
         * like it had not started; now the window visibly moves on the
         * very next frames and settles gently at the other end. */
        if (w->mode == WARP_MINIMIZE) {
            w->t = anim_out_cubic(raw);            /* 0 → 1 */
            if (w->t >= 1.0) {
                Window frame = w->frame;   /* remember before the free */
                *pp = w->next;
                free(w);
                Top *top = top_find(frame);
                if (top)
                    top->mapped = false;
                wm_on_warp_done(frame);    /* the real hide happens now */
                continue;
            }
        } else {
            w->t = 1.0 - anim_out_cubic(raw); /* 1 → 0 */
            if (w->t <= 0.0) {
                *pp = w->next;
                free(w);
                continue;
            }
        }
        pp = &w->next;
    }
}

static double warp_band_eased(const Warp *w, double v)
{
    double p = w->t * (0.85 + 0.30 * v);
    if (p > 1.0)
        p = 1.0;
    return p * p * (3.0 - 2.0 * p);
}

/*
 * warp_draw() — paint one warped frame: WARP_STRIPS horizontal strips
 * of its picture, each with its own width, center and height.
 *
 * The per-band progress gives the bottom a slight lead. Shared,
 * continuously mapped band boundaries keep independently filtered
 * strips from leaving horizontal seams during the funnel.
 */
static void warp_draw(Warp *w, Top *tp)
{
    XRenderSetPictureFilter(dpy, tp->pic, FilterBest, nullptr, 0);
    int N = w->fh < warp_bands() ? w->fh : warp_bands();
    if (N < 1)
        return;
    XTransform identity = {{
        { XDoubleToFixed(1), 0, 0 },
        { 0, XDoubleToFixed(1), 0 },
        { 0, 0, XDoubleToFixed(1) },
    }};
    for (int i = 0; i < N; i++) {
        int src_y = i * w->fh / N;
        int src_bottom = (i + 1) * w->fh / N;
        int src_h = src_bottom - src_y;
        double v = (src_y + src_h * 0.5) / w->fh;
        double e = warp_band_eased(w, v);
        double bw = (double)w->fw * (1.0 - e) + 4.0 * e;
        double cx = (w->fx + w->fw / 2.0) * (1.0 - e) + w->tx * e;
        int dest_w = (int)lround(bw);
        if (dest_w < 1) dest_w = 1;

        double top_e = warp_band_eased(w, (double)src_y / w->fh);
        double bottom_e = warp_band_eased(w, (double)src_bottom / w->fh);
        double mapped_top = (w->fy + src_y) * (1.0 - top_e) +
                            w->ty * top_e;
        double mapped_bottom = (w->fy + src_bottom) * (1.0 - bottom_e) +
                               w->ty * bottom_e;
        int dest_y = (int)lround(mapped_top);
        int dest_bottom = (int)lround(mapped_bottom);
        int dest_h = dest_bottom - dest_y;
        if (dest_h < 1)
            continue;

        XTransform scale = identity;
        scale.matrix[0][0] = XDoubleToFixed((double)w->fw / dest_w);
        scale.matrix[1][1] = XDoubleToFixed((double)src_h / dest_h);
        scale.matrix[1][2] = XDoubleToFixed(src_y);
        XRenderSetPictureTransform(dpy, tp->pic, &scale);
        XRenderComposite(dpy, PictOpOver, tp->pic, None, root_pic,
                         0, 0, 0, 0,
                         (int)lround(cx - dest_w / 2.0), dest_y,
                         (unsigned)dest_w, (unsigned)dest_h);
        XRenderSetPictureTransform(dpy, tp->pic, &identity);
    }
    XRenderSetPictureFilter(dpy, tp->pic, FilterNearest, nullptr, 0);
}

/* ------------------------------------------------------------------ */
/* Painting                                                             */
/* ------------------------------------------------------------------ */

/*
 * want_shadow() — should this window cast a soft shadow?
 * No shadow resource or nearly transparent windows: no. The panel,
 * full-screen covers (launcher, fully maximized clients) and windows
 * mid-genie-warp sit flush or morph, so their shadow would smear.
 */
static bool want_shadow(Top *t, int x, int y, int w, int h)
{
    (void)x;
    if (!cfg_bool("compositor.shadows", DEFAULT_CONFIG_COMPOSITOR_SHADOWS))
        return false;                     /* [compositor] shadows off */
    if (t->ghost)
        return false;                     /* a dying snapshot has none */
    if (t->move_pic)
        return false;                     /* drag snapshot already has edges */
    if (t->alpha < 0.4)
        return false;
    if (t->w == tray_window())
        return false;
    if (osd_is_window(t->w))
        return false;
    if (h <= panel_height() + 4 && y <= 2)          /* the panel             */
        return false;
    if (w >= sw - 4 && h >= sh - 4)                /* launcher / fullscreen */
        return false;
    if (warp_find(t->w))                            /* mid-genie             */
        return false;
    return true;
}

/*
 * top_pop_scale() — the pop-in scale of a toplevel on this frame.
 *
 * A window that maps grows from 94% of its size to 100% over
 * [animation] fade_ms on a back-out curve, alongside its fade.  The
 * curve crosses 1.0 about 37% of the way, peaks 0.6% above it at 58%
 * and settles back: the small "pop" that makes a new window land
 * instead of merely finish.  (The earlier exponential glide could only
 * approach 1.0, so the overshoot its comment promised never showed.)
 * The start time is latched on the first painted frame after the map,
 * so the curve always begins at 94%.  With animations off, and once
 * the curve is through, the scale is a flat 1.0.
 */
#define POP_FROM 0.94
static double top_pop_scale(Top *t)
{
    if (t->pop_done)
        return 1.0;
    double duration = fade_seconds();
    if (t->pop_t0 < 0.0)
        t->pop_t0 = scene_time;
    double raw = duration > 0.0 ? (scene_time - t->pop_t0) / duration : 1.0;
    if (raw >= 1.0) {
        t->pop_done = true;
        return 1.0;
    }
    return POP_FROM + (1.0 - POP_FROM) * anim_out_back(raw);
}

/*
 * draw_top() — draw one tracked toplevel into the scene.
 *
 * Lazily (re)creates the named-window pixmap + picture, skipping
 * windows that are unmapped, unfetchable or resized since last frame
 * (the resize case releases its buffers and waits one frame).  The
 * fade curve advances geometrically toward t->target; the pop-in
 * scale follows its own timed curve (top_pop_scale).  Drawing order:
 * shadow stamp first, then the window — either directly when fully
 * opaque, or through an alpha-multiplied scratch buffer while fading
 * (premultiplied content × opacity, then over the scene).
 *
 * Frosted glass: before translucent surfaces draw over the backdrop,
 * their regions of the scene are blurred in place (Material blur,
 * galaxy.conf [material] blur / blur_strength).
 */
static void draw_top(Top *t)
{
    if (!t->mapped || t->no_pic)
        return;

    /* Blur backdrops only for translucent surfaces. */
    if (blur_enabled()) {
        if (t->w == taskbar_window()) {
            int x, y, w, h;
            if (taskbar_geometry(&x, &y, &w, &h))
                blur_region(x, y, w, h);
        } else if (t->w == launcher_window()) {
            int dx, dy, dw, dh;
            launcher_dialog_rect(&dx, &dy, &dw, &dh);
            blur_region(dx - 8, dy - 8, dw + 16, dh + 16);
        } else if (popover_is_window(t->w)) {
            XWindowAttributes pop_wa;
            if (XGetWindowAttributes(dpy, t->w, &pop_wa) &&
                    pop_wa.class == InputOutput)
                blur_region(pop_wa.x - 8, pop_wa.y - 8,
                            pop_wa.width + 16, pop_wa.height + 16);
        } else if (osd_is_window(t->w)) {
            XWindowAttributes osd_wa;
            if (XGetWindowAttributes(dpy, t->w, &osd_wa) &&
                    osd_wa.class == InputOutput)
                blur_region(osd_wa.x - 8, osd_wa.y - 8,
                            osd_wa.width + 16, osd_wa.height + 16);
        }
    }

    /* A ghost (close fade-out) draws entirely from its snapshot. */
    if (t->ghost) {
        if (t->ghost_t0 < 0.0) {           /* latched on the first painted frame */
            t->ghost_t0 = scene_time;
            t->ghost_a0 = t->alpha;        /* where the window's own fade stood */
        }
        double duration = fade_seconds();
        double raw = duration > 0.0
            ? (scene_time - t->ghost_t0) / duration : 1.0;
        if (raw >= 1.0 || t->ghost_a0 <= 0.02) {   /* gone for good */
            t->mapped = false;
            t->ghost = false;
            top_release_buffers(t);         /* ghost_paint() frees the rest */
            return;
        }
        /* One timed curve drives the whole close and takes exactly
         * fade_ms whatever the frame rate: opacity eases in and out, so
         * the window stays recognisable for the first half and lands
         * softly, while the shrink below runs ahead of it. */
        t->alpha = t->ghost_a0 * (1.0 - anim_in_out_cubic(raw));
        int x = t->gx, y = t->gy, w = t->wd, h = t->ht;
        if (!t->fade_pic) {
            t->fade_pm = XCreatePixmap(dpy, root, (unsigned)w,
                                       (unsigned)h, 32);
            XRenderPictFormat *fmt =
                XRenderFindStandardFormat(dpy, PictStandardARGB32);
            t->fade_pic = XRenderCreatePicture(dpy, t->fade_pm, fmt,
                                               0, nullptr);
        }
        if (!t->fade_pic)
            return;
        unsigned short a = (unsigned short)(t->alpha * 65535.0);
        XRenderColor m = { 0, 0, 0, a };
        XRenderFillRectangle(dpy, PictOpSrc, t->fade_pic, &m,
                             0, 0, (unsigned)w, (unsigned)h);
        /* While it fades the snapshot shrinks to 96% of the window — the
         * mirror image of the pop-in — so a window that goes away recedes
         * instead of merely going transparent in place.  It leads the
         * opacity (out-cubic against in-out-cubic), so the recede is seen
         * early while the window is still clearly visible.  Only the
         * source is scaled; the alpha mask is a solid colour and needs no
         * transform. */
        double shrink = 1.0 - 0.04 * anim_out_cubic(raw);
        int dw = (int)lround(w * shrink), dh = (int)lround(h * shrink);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        XTransform identity = {{
            { XDoubleToFixed(1), 0, 0 },
            { 0, XDoubleToFixed(1), 0 },
            { 0, 0, XDoubleToFixed(1) },
        }};
        XTransform zoom = identity;
        zoom.matrix[0][0] = XDoubleToFixed((double)w / dw);
        zoom.matrix[1][1] = XDoubleToFixed((double)h / dh);
        XRenderSetPictureFilter(dpy, t->pic, FilterBest, nullptr, 0);
        XRenderSetPictureTransform(dpy, t->pic, &zoom);
        XRenderComposite(dpy, PictOpOver, t->pic, t->fade_pic,
                         root_pic, 0, 0, 0, 0,
                         x + (w - dw) / 2, y + (h - dh) / 2,
                         (unsigned)dw, (unsigned)dh);
        XRenderSetPictureTransform(dpy, t->pic, &identity);
        XRenderSetPictureFilter(dpy, t->pic, FilterNearest, nullptr, 0);
        return;
    }

    if (t->wd <= 0 || t->ht <= 0) {
        t->no_pic = true;
        return;
    }
    t->no_pic = false;
    int x = t->x, y = t->y, w = t->wd, h = t->ht;
    if (t->layout_animating) {
        double duration = fade_seconds();
        double raw = duration > 0.0
            ? (scene_time - t->layout_t0) / duration : 1.0;
        if (raw >= 1.0) {
            compositor_end_move_snapshot(t->w);
        } else {
            double p = anim_in_out_cubic(raw);
            x = (int)lround(t->layout_x +
                            (t->layout_to_x - t->layout_x) * p);
            y = (int)lround(t->layout_y +
                            (t->layout_to_y - t->layout_y) * p);
            w = (int)lround(t->layout_w +
                            (t->layout_to_w - t->layout_w) * p);
            h = (int)lround(t->layout_h +
                            (t->layout_to_h - t->layout_h) * p);
            if (w < 1) w = 1;
            if (h < 1) h = 1;
        }
    }
    XRenderPictFormat *fmt = nullptr;
    if (!t->pic) {
        t->pm = f_name_window_pixmap(dpy, t->w);
        if (!t->pm) {                    /* not viewable yet: try next frame */
            t->no_pic = false;
            return;
        }
        XWindowAttributes wa;
        if (!XGetWindowAttributes(dpy, t->w, &wa) ||
                wa.class != InputOutput) {
            XFreePixmap(dpy, t->pm);
            t->pm = None;
            t->no_pic = true;
            return;
        }
        fmt = XRenderFindVisualFormat(dpy, wa.visual);
        if (!fmt) {
            XFreePixmap(dpy, t->pm);
            t->pm = None;
            t->no_pic = true;
            return;
        }
        t->pic = XRenderCreatePicture(dpy, t->pm, fmt, 0, nullptr);
        if (!t->pic) {
            XFreePixmap(dpy, t->pm);
            t->pm = None;
            return;
        }
        /* Watch the window's content for changes: raw-rectangle XDamage
         * reports tell the compositor exactly which part to repaint. */
        if (damage_available && !t->dmg && f_damage_create)
            t->dmg = f_damage_create(dpy, t->w,
                                     GALAXY_DAMAGE_REPORT_RAW_RECTANGLES);
    }
    Picture source = t->move_pic ? t->move_pic : t->pic;
    /* where this frame draws it (a layout transition may have it in
     * flight): the close snapshot in top_make_ghost copies exactly that
     * rectangle out of the scene */
    t->dx = x;
    t->dy = y;
    t->dw = w;
    t->dh = h;
    XTransform source_transform = {{
        { XDoubleToFixed(1), 0, 0 },
        { 0, XDoubleToFixed(1), 0 },
        { 0, 0, XDoubleToFixed(1) },
    }};
    bool transformed_source = t->move_pic &&
        (t->move_w != w || t->move_h != h);
    if (transformed_source) {
        source_transform.matrix[0][0] =
            XDoubleToFixed((double)t->move_w / w);
        source_transform.matrix[1][1] =
            XDoubleToFixed((double)t->move_h / h);
        XRenderSetPictureFilter(dpy, source, FilterBest, nullptr, 0);
        XRenderSetPictureTransform(dpy, source, &source_transform);
    }

    /* advance the fade curve; the pop-in follows its own timed curve */
    t->alpha += (t->target - t->alpha) * fade_step;
    if (fabs(t->target - t->alpha) < 0.02)
        t->alpha = t->target;
    double pop = top_pop_scale(t);

    /* mid-warp: draw the genie strips instead of the window, with no
     * shadow and no fade (the warp owns the window's opacity) */
    Warp *wp = warp_find(t->w);
    if (wp) {
        wp->fx = x; wp->fy = y;             /* track any live geometry */
        wp->fw = w;  wp->fh = h;
        warp_draw(wp, t);
        return;
    }

    if (want_shadow(t, x, y, w, h) && top_shadow_create(t, w, h)) {
        int m = top_shadow_margin(t);
        /* The blur behind a still window is constant per size: scale the
         * gaussian once into a private picture and reuse it every frame
         * (a 1:1 blit) instead of FilterBest-resampling the shadow on
         * every single paint. */
        int cw = w + 2 * m, ch = h + 2 * m;
        if (!t->shadow_scaled_pic || t->shadow_scaled_w != cw ||
                t->shadow_scaled_h != ch) {
            if (t->shadow_scaled_pic)
                XRenderFreePicture(dpy, t->shadow_scaled_pic);
            if (t->shadow_scaled_pm)
                XFreePixmap(dpy, t->shadow_scaled_pm);
            t->shadow_scaled_pic = None;
            t->shadow_scaled_pm = None;
            Pixmap spm = XCreatePixmap(dpy, root, (unsigned)cw,
                                       (unsigned)ch, 32);
            XRenderPictFormat *sfmt =
                XRenderFindStandardFormat(dpy, PictStandardARGB32);
            if (spm && sfmt) {
                t->shadow_scaled_pm = spm;
                t->shadow_scaled_pic =
                    XRenderCreatePicture(dpy, spm, sfmt, 0, nullptr);
                t->shadow_scaled_w = cw;
                t->shadow_scaled_h = ch;
                if (t->shadow_scaled_pic) {
                    XTransform identity = {{
                        { XDoubleToFixed(1), 0, 0 },
                        { 0, XDoubleToFixed(1), 0 },
                        { 0, 0, XDoubleToFixed(1) },
                    }};
                    XTransform scale = {{
                        { XDoubleToFixed((double)t->shadow_src_w / cw), 0, 0 },
                        { 0, XDoubleToFixed((double)t->shadow_src_h / ch), 0 },
                        { 0, 0, XDoubleToFixed(1) },
                    }};
                    XRenderSetPictureFilter(dpy, t->shadow_pic, FilterBest,
                                            nullptr, 0);
                    XRenderSetPictureTransform(dpy, t->shadow_pic, &scale);
                    XRenderComposite(dpy, PictOpSrc, t->shadow_pic, None,
                                     t->shadow_scaled_pic, 0, 0, 0, 0, 0, 0,
                                     (unsigned)cw, (unsigned)ch);
                    XRenderSetPictureTransform(dpy, t->shadow_pic, &identity);
                    XRenderSetPictureFilter(dpy, t->shadow_pic, FilterNearest,
                                            nullptr, 0);
                }
            }
        }
        if (t->shadow_scaled_pic) {
            XRenderComposite(dpy, PictOpOver, t->shadow_scaled_pic, None,
                             root_pic, 0, 0, 0, 0, x - m, y - m,
                             (unsigned)cw, (unsigned)ch);
        } else {
            /* no scaled copy (allocation failed): scale directly, as before */
            XTransform identity = {{
                { XDoubleToFixed(1), 0, 0 },
                { 0, XDoubleToFixed(1), 0 },
                { 0, 0, XDoubleToFixed(1) },
            }};
            XTransform scale = {{
                { XDoubleToFixed((double)t->shadow_src_w / cw), 0, 0 },
                { 0, XDoubleToFixed((double)t->shadow_src_h / ch), 0 },
                { 0, 0, XDoubleToFixed(1) },
            }};
            XRenderSetPictureFilter(dpy, t->shadow_pic, FilterBest, nullptr, 0);
            XRenderSetPictureTransform(dpy, t->shadow_pic, &scale);
            XRenderComposite(dpy, PictOpOver, t->shadow_pic, None, root_pic,
                             0, 0, 0, 0, x - m, y - m,
                             (unsigned)cw, (unsigned)ch);
            XRenderSetPictureTransform(dpy, t->shadow_pic, &identity);
            XRenderSetPictureFilter(dpy, t->shadow_pic, FilterNearest, nullptr, 0);
        }
    }

    XRectangle clip_rects[49];
    Client *framed_client = wm_find_frame(t->w);
    int radius = frame_client_corner_radius(framed_client);
    int clip_count = !t->move_pic && framed_client && radius > 0
        ? frame_shape_rectangles(w, h, clip_rects, 49) : 0;
    Picture destination = root_pic;
    Picture rounded_mask = None;
    if (clip_count > 0) {
        if (top_rounded_mask_create(t, w, h, radius)) {
            rounded_mask = t->rounded_mask_pic;
        } else {
            if (!rounded_mask_warned) {
                fprintf(stderr, GALAXY_NAME
                        ": antialiased corner mask unavailable; "
                        "falling back to hard clipping\n");
                rounded_mask_warned = true;
            }
            if (!t->clip_pic) {
                XRenderPictFormat *root_format =
                    XRenderFindVisualFormat(dpy, DefaultVisual(dpy, nscreen));
                if (root_format)
                    t->clip_pic = XRenderCreatePicture(dpy, scene_pm,
                                                        root_format, 0, nullptr);
            }
            if (t->clip_pic) {
                XRenderSetPictureClipRectangles(dpy, t->clip_pic, x, y,
                                                clip_rects, clip_count);
                destination = t->clip_pic;
            } else if (!clip_picture_warned) {
                fprintf(stderr, GALAXY_NAME
                        ": could not create rounded-window fallback clip\n");
                clip_picture_warned = true;
            }
        }
    }

    double eff = t->alpha * t->opacity;      /* fade x _NET_WM_OPACITY */
    if (eff > 0.01)
        t->drawn_no = frame_no;              /* visible this frame: snapshot-able */
    /* Plain draw only when opaque and at scale 1.0; the pop-in curve
     * also overshoots past 1.0 (the window is then drawn a few pixels
     * larger than its own rectangle), which needs the scaled path too. */
    if (eff >= 0.999 && pop >= 0.999 && pop <= 1.001) {
        /* Rounded alpha coverage preserves smooth antialiased corners. */
        XRenderComposite(dpy, PictOpOver, source, rounded_mask, destination,
                         0, 0, 0, 0, x, y, w, h);
    } else if (eff > 0.01) {
        /* fading in (or still popping in): draw through the alpha-mask
         * scratch buffer, optionally scaled around the window center by
         * the pop-in curve — the picture transform maps the source 1:1
         * into the smaller destination rectangle. */
        /* fading: composite the window through an alpha mask.  The
         * mask picture's alpha channel scales the source, so this is
         * correct for translucent windows too (the earlier
         * PictOpMultiply trick leaked the mask color through the
         * blend terms whenever the source alpha was below 1). */
        if (!t->fade_pic) {
            /* The mask repeats, so it still covers the destination when
             * the pop-in overshoots past 1.0 and the destination is
             * slightly larger than the window; inside the window's own
             * rectangle nothing is tiled and the mask is as before. */
            XRenderPictureAttributes attrs = { .repeat = RepeatNormal };
            t->fade_pm = XCreatePixmap(dpy, root, (unsigned)w, (unsigned)h, 32);
            XRenderPictFormat *fmt = XRenderFindStandardFormat(dpy, PictStandardARGB32);
            t->fade_pic = XRenderCreatePicture(dpy, t->fade_pm, fmt,
                                               CPRepeat, &attrs);
        }
        if (t->fade_pic) {
            unsigned short a = (unsigned short)(eff * 65535.0);
            XRenderColor m = { 0, 0, 0, a };      /* solid alpha mask */
            XRenderFillRectangle(dpy, PictOpSrc, t->fade_pic, &m,
                                 0, 0, (unsigned)w, (unsigned)h);
            if (rounded_mask)
                XRenderComposite(dpy, PictOpInReverse, rounded_mask, None,
                                 t->fade_pic, 0, 0, 0, 0, 0, 0,
                                 (unsigned)w, (unsigned)h);
            if (pop < 0.999 || pop > 1.001) {
                /* pop-in: a destination centered on the window, a
                 * little smaller while the window grows and a little
                 * larger while the curve overshoots; the source picture
                 * is transformed to fit */
                int dw = (int)(w * pop + 0.5);
                int dh = (int)(h * pop + 0.5);
                if (dw < 1) dw = 1;
                if (dh < 1) dh = 1;
                int dx = x + (w - dw) / 2;
                int dy = y + (h - dh) / 2;
                XTransform identity = {{
                    { XDoubleToFixed(1), 0, 0 },
                    { 0, XDoubleToFixed(1), 0 },
                    { 0, 0, XDoubleToFixed(1) },
                }};
                XTransform pop_scale = identity;
                pop_scale.matrix[0][0] = XDoubleToFixed((double)w / dw);
                pop_scale.matrix[1][1] = XDoubleToFixed((double)h / dh);
                XRenderSetPictureFilter(dpy, source, FilterBest, nullptr, 0);
                XRenderSetPictureTransform(dpy, source, &pop_scale);
                XRenderComposite(dpy, PictOpOver, source, t->fade_pic,
                                 destination, 0, 0, 0, 0, dx, dy,
                                 (unsigned)dw, (unsigned)dh);
                XRenderSetPictureTransform(dpy, source, &identity);
                XRenderSetPictureFilter(dpy, source, FilterNearest,
                                        nullptr, 0);
            } else {
                XRenderComposite(dpy, PictOpOver, source, t->fade_pic,
                                 destination, 0, 0, 0, 0, x, y,
                                 (unsigned)w, (unsigned)h);
            }
        }
        if (transformed_source) {
            XTransform identity = {{
                { XDoubleToFixed(1), 0, 0 },
                { 0, XDoubleToFixed(1), 0 },
                { 0, 0, XDoubleToFixed(1) },
            }};
            XRenderSetPictureTransform(dpy, source, &identity);
            XRenderSetPictureFilter(dpy, source, FilterNearest, nullptr, 0);
        }
    }
}

/*
 * ghost_paint() — draw the closing snapshots that sat at stacking index
 * <at> of the root tree (so they stay under whatever was above them), then
 * drop the ones that have faded out.  Most frames the ghost list is empty
 * and this costs a pointer test per window.
 */
static void ghost_paint(unsigned at)
{
    Top **pp = &ghosts;
    while (*pp) {
        Top *g = *pp;
        if (g->order == at)
            draw_top(g);
        if (g->ghost) {
            pp = &g->next;
        } else {
            *pp = g->next;               /* faded out: draw_top freed its buffers */
            free(g);
        }
    }
}

/*
 * compositor_paint() — one scene repaint (called from main.c at the
 * frame rate).
 *
 * Damage-aware: everything that changed since the last painted frame is
 * collected first (window content via XDamage, window geometry and
 * animations here, the animated wallpaper from wallpaper_advance()).
 * Nothing changed — the common idle case — skips drawing and the
 * screen copy entirely.  Otherwise the scene is repainted with the
 * destination clipped to the damaged rectangles, and only those are
 * copied to the visible root window.  A full repaint still happens when
 * the damage covers the screen (or XDamage is unavailable).
 *
 * Order: the animated wallpaper first (bottom of the scene), then
 * every current toplevel in stacking order (bottom-to-top, each
 * preceded by the closing snapshots (ghosts) that used to occupy its
 * stacking slot).  Tops that did not appear in the tree this frame are
 * forgotten — they left the root.  The frame is flushed without a round
 * trip, keeping the animation loop from blocking on the X server.
 */
void compositor_paint(double t)
{
    if (!g_composite || !root_pic || !screen_pic)
        return;
    compositor_note_frame(t);
    scene_time = t;

    static double previous_paint;
    double elapsed = previous_paint > 0.0
        ? t - previous_paint
        : (double)compositor_frame_interval_us() / 1000000.0;
    previous_paint = t;
    if (elapsed < 0.0)
        elapsed = 0.0;
    double fs = fade_seconds();
    if (fs < 0.05)
        fs = 0.05;
    fade_step = 1.0 - pow(FADE_REMAINDER, elapsed / fs);

    Window *children;
    unsigned n;
    if (!tree_query(&children, &n))
        return;

    warp_advance(t);                       /* genie timers tick with us */

    /* --- collect what changed before anything draws ---------------- */
    bool clip_fallback = false;            /* a rounded clip picture in use */
    for (unsigned i = 0; i < n; i++) {
        Top *tp = top_get(children[i]);
        if (tp->drawn_no != 0 && tp->order != i)
            damage_full = true;            /* stacking changed: repaint all */
        tp->seen = true;                   /* still in the tree */
        tp->order = i;                     /* its slot, for a later snapshot */
        if (tp->clip_pic)
            clip_fallback = true;          /* cannot be damage-clipped */
        if (!tp->mapped || tp->no_pic)
            continue;
        /* Animating (fade, pop-in, layout glide, drag snapshot, genie)
         * or simply moved/ resized: both the rectangle the last frame
         * drew and the one this frame will draw need repainting — the
         * drawn rect interpolates between the two, so their union
         * covers it.  The margin reaches the soft shadow. */
        bool animating = tp->alpha != tp->target || !tp->pop_done ||
                         tp->layout_animating || tp->move_pic ||
                         warp_find(tp->w) != nullptr;
        bool moving = tp->x != tp->dx || tp->y != tp->dy ||
                      tp->wd != tp->dw || tp->ht != tp->dh;
        if (animating || moving) {
            int m = 18;                    /* shadow margin + a little   */
            damage_add(tp->dx - m, tp->dy - m, tp->dw + 2 * m, tp->dh + 2 * m);
            damage_add(tp->x - m, tp->y - m, tp->wd + 2 * m, tp->ht + 2 * m);
        }
        /* Glass surfaces: their blurred backdrop is rewritten in place
         * each frame, so the region always counts as damaged. */
        if (blur_enabled() && tp->mapped &&
                (tp->w == taskbar_window() || tp->w == launcher_window() ||
                 popover_is_window(tp->w) || osd_is_window(tp->w))) {
            if (tp->w == taskbar_window()) {
                int bx, by, bw, bh;
                if (taskbar_geometry(&bx, &by, &bw, &bh))
                    damage_add(bx, by, bw, bh);
            } else if (tp->w == launcher_window()) {
                int dx, dy, dw, dh;
                launcher_dialog_rect(&dx, &dy, &dw, &dh);
                damage_add(dx - 8, dy - 8, dw + 16, dh + 16);
            } else {
                damage_add(tp->x - 8, tp->y - 8,
                           tp->wd + 16, tp->ht + 16);
            }
        }
    }
    for (Top *g = ghosts; g; g = g->next)  /* ghosts fade every frame */
        damage_add(g->gx - 4, g->gy - 4, g->wd + 8, g->ht + 8);
    for (Warp *w = warps; w; w = w->next) { /* genie strips sweep both ways */
        int x0 = w->fx < w->tx - 48 ? w->fx : w->tx - 48;
        int y0 = w->fy < w->ty - 48 ? w->fy : w->ty - 48;
        int x1 = w->fx + w->fw > w->tx + 48 ? w->fx + w->fw : w->tx + 48;
        int y1 = w->fy + w->fh > w->ty + 48 ? w->fy + w->fh : w->ty + 48;
        if (w->px0 < w->px1)                /* the previous frame's sweep */
            damage_add(w->px0, w->py0, w->px1 - w->px0, w->py1 - w->py0);
        damage_add(x0, y0, x1 - x0, y1 - y0);
        w->px0 = x0; w->px1 = x1;
        w->py0 = y0; w->py1 = y1;
    }
    if (clip_fallback)
        damage_full = true;      /* the rounded clip path can't be region-limited */

    unsigned long long T0 = dbg_us();
    wallpaper_advance(t);        /* animated backdrop: adds its own damage */
    unsigned long long T1 = dbg_us();

    /* Forget windows that left the tree (their pixels return to the
     * backdrop), and reset the survivors' seen flags. */
    Top **pp = &tops;
    while (*pp) {
        if (!(*pp)->seen) {                 /* absent this frame: dead */
            Top *dead = *pp;
            *pp = dead->next;
            int m = dead->shadow_pic ? top_shadow_margin(dead) : 4;
            damage_add(dead->dx - m, dead->dy - m,
                      dead->dw + 2 * m, dead->dh + 2 * m);
            top_release_buffers(dead);
            free(dead);
        } else {
            (*pp)->seen = false;            /* reset for the next frame */
            pp = &(*pp)->next;
        }
    }

    if (damage_n == 0 && !damage_full) {
        /* Nothing changed anywhere on the screen: no drawing, no copy.
         * Only the damage bookkeeping above ran — this is the idle
         * fast path. */
        dbg_skips++;
        dbg_note(t);
        unsigned long long Ts = dbg_us();
        damage_forget_regions();
        dbg_ms_forget += dbg_us() - Ts;
        return;
    }
    frame_no++;
    dbg_paints++;
    if (damage_full)
        dbg_fulls++;
    dbg_rects += (unsigned long long)damage_n;

    /* --- draw, limited to the damaged rectangles ------------------- */
    if (!damage_full) {
        XRenderSetPictureClipRectangles(dpy, root_pic, 0, 0,
                                        damage_rects, damage_n);
        for (Top *tc = tops; tc; tc = tc->next)
            if (tc->clip_pic)
                XRenderSetPictureClipRectangles(dpy, tc->clip_pic, 0, 0,
                                                damage_rects, damage_n);
    }
    wallpaper_paint(root_pic);               /* animated galaxy backdrop */
    unsigned long long T2 = dbg_us();

    for (unsigned i = 0; i < n; i++) {      /* bottom → top */
        ghost_paint(i);                     /* what closed at this slot */
        Top *tp = top_get(children[i]);
        tp->seen = false;                   /* was set by the pass above */
        draw_top(tp);
    }
    ghost_paint(n);                         /* ... or on top of everything */
    unsigned long long T3 = dbg_us();

    if (!damage_full) {
        XRenderPictureAttributes pa = { .clip_mask = None };
        XRenderChangePicture(dpy, root_pic, CPClipMask, &pa);
        for (Top *tc = tops; tc; tc = tc->next)
            if (tc->clip_pic)
                XRenderChangePicture(dpy, tc->clip_pic, CPClipMask, &pa);
    }

    if (damage_full) {                      /* everything, in one piece */
        XRenderComposite(dpy, PictOpSrc, root_pic, None, screen_pic,
                         0, 0, 0, 0, 0, 0, (unsigned)sw, (unsigned)sh);
    } else {                                /* ... or just what changed  */
        for (int i = 0; i < damage_n; i++) {
            XRenderComposite(dpy, PictOpSrc, root_pic, None, screen_pic,
                             damage_rects[i].x, damage_rects[i].y, 0, 0,
                             damage_rects[i].x, damage_rects[i].y,
                             (unsigned)damage_rects[i].width,
                             (unsigned)damage_rects[i].height);
        }
    }
    unsigned long long T4 = dbg_us();

    damage_forget_regions();
    dbg_ms_adv += T1 - T0;
    dbg_ms_paint += T2 - T1;
    dbg_ms_tops += T3 - T2;
    dbg_ms_copy += T4 - T3;
    unsigned long long T5 = dbg_us();
    dbg_ms_forget += T5 - T4;
    dbg_note(t);

    /* Submit the frame without waiting on a server round trip. Requests
     * on this connection are ordered, and blocking here adds latency to
     * every animation and pointer update. */
    XFlush(dpy);
    damage_reset();
}
