/*
 * compositor.c — GalaxyShell's compositor (Compositor/).
 *
 * Loads libXcomposite and libXdamage at runtime, redirects root
 * subwindows to MANUAL mode, acquires the Composite overlay and presents
 * the scene through a direct GLX context.  Client pixmaps are bound with
 * GLX_EXT_texture_from_pixmap, and XDamage controls frame submission.
 * Indirect/software GL is rejected unless the test-only override is set.
 *
 * The compositor paints at the shell's animation rate (see main.c);
 * named-window pixmaps alias the server-side window buffers, so client
 * updates appear on the next frame.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include <cairo/cairo.h>
#include <dlfcn.h>
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/extensions/shape.h>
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
typedef Window (*FN_GetOverlayWindow)(Display *, Window);
typedef void   (*FN_ReleaseOverlayWindow)(Display *, Window);
typedef void   (*FN_RedirectWindow)(Display *, Window, int);
typedef void   (*FN_UnredirectWindow)(Display *, Window, int);

static FN_RedirectSubwindows   f_redirect_subwindows;
static FN_UnredirectSubwindows f_unredirect_subwindows;
static FN_NameWindowPixmap     f_name_window_pixmap;
static FN_GetOverlayWindow     f_get_overlay_window;
static FN_ReleaseOverlayWindow f_release_overlay_window;
static FN_RedirectWindow       f_redirect_window;
static FN_UnredirectWindow     f_unredirect_window;

static Window gl_overlay = None;
static Atom cm_selection = None;
static Window cm_selection_owner = None;
static GLXContext gl_context;
static GLXFBConfig gl_fbconfig;
static GLXWindow gl_window;
static GLXPixmap wallpaper_glx;
static GLuint wallpaper_texture;
static Pixmap wallpaper_texture_source;
static bool gl_ready;
static void (*glx_bind_texture)(Display *, GLXDrawable, int, const int *);
static void (*glx_release_texture)(Display *, GLXDrawable, int);
typedef void (*FN_SwapIntervalEXT)(Display *, GLXDrawable, int);
static void glx_fatal(const char *reason);

enum { GL_BLUR_LEVELS = 5 };
typedef struct {
    GLuint texture;
    GLuint framebuffer;
    int width, height;
    int capacity_w, capacity_h;
} BlurLevel;
static BlurLevel blur_levels[GL_BLUR_LEVELS];
static GLuint blur_vao, blur_vbo;
static GLuint blur_down_program, blur_up_program;
static GLuint textured_program;
static GLuint fill_program;
static GLuint shadow_program;
static bool gl_overlay_hidden;
static bool glx_pixmap_failure_warned;
static GLuint preview_framebuffer, preview_texture;
static int preview_capacity_w, preview_capacity_h;

static const char *blur_vertex_shader =
    "#version 330 core\n"
    "layout(location = 0) in vec2 position;\n"
    "out vec2 uv;\n"
    "void main() { uv = position * 0.5 + 0.5; "
    "gl_Position = vec4(position, 0.0, 1.0); }\n";
static const char *blur_down_shader =
    "#version 330 core\n"
    "uniform sampler2D tex;\n"
    "uniform vec2 halfpixel;\n"
    "uniform float offset;\n"
    "uniform vec2 texscale;\n"
    "uniform vec2 uvmax;\n"
    "in vec2 uv;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  vec2 p = uv * texscale;\n"
    "  vec2 lo = halfpixel;\n"
    "  vec4 sum = texture(tex, clamp(p, lo, uvmax)) * 4.0;\n"
    "  sum += texture(tex, clamp(p - halfpixel * offset, lo, uvmax));\n"
    "  sum += texture(tex, clamp(p + halfpixel * offset, lo, uvmax));\n"
    "  sum += texture(tex, clamp(p + vec2(halfpixel.x, -halfpixel.y) * offset, lo, uvmax));\n"
    "  sum += texture(tex, clamp(p - vec2(halfpixel.x, -halfpixel.y) * offset, lo, uvmax));\n"
    "  color = sum / 8.0;\n"
    "}\n";
static const char *blur_up_shader =
    "#version 330 core\n"
    "uniform sampler2D tex;\n"
    "uniform vec2 halfpixel;\n"
    "uniform float offset;\n"
    "uniform vec2 texscale;\n"
    "uniform vec2 uvmax;\n"
    "in vec2 uv;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  vec2 h = halfpixel * offset;\n"
    "  vec2 p = uv * texscale;\n"
    "  vec2 lo = halfpixel;\n"
    "  vec4 sum = texture(tex, clamp(p + vec2(-2.0 * h.x, 0.0), lo, uvmax));\n"
    "  sum += texture(tex, clamp(p + vec2(-h.x, h.y), lo, uvmax)) * 2.0;\n"
    "  sum += texture(tex, clamp(p + vec2(0.0, 2.0 * h.y), lo, uvmax));\n"
    "  sum += texture(tex, clamp(p + h, lo, uvmax)) * 2.0;\n"
    "  sum += texture(tex, clamp(p + vec2(2.0 * h.x, 0.0), lo, uvmax));\n"
    "  sum += texture(tex, clamp(p + vec2(h.x, -h.y), lo, uvmax)) * 2.0;\n"
    "  sum += texture(tex, clamp(p + vec2(0.0, -2.0 * h.y), lo, uvmax));\n"
    "  sum += texture(tex, clamp(p - h, lo, uvmax)) * 2.0;\n"
    "  color = sum / 12.0;\n"
    "}\n";
static const char *textured_vertex_shader =
    "#version 330 core\n"
    "layout(location = 0) in vec2 position;\n"
    "uniform vec4 rect;\n"
    "uniform vec4 tex_rect;\n"
    "uniform vec2 screen_size;\n"
    "out vec2 uv;\n"
    "out vec2 local_pos;\n"
    "void main() {\n"
    "  vec2 unit = position * 0.5 + 0.5;\n"
    "  vec2 pixel = rect.xy + unit * rect.zw;\n"
    "  gl_Position = vec4(pixel.x / screen_size.x * 2.0 - 1.0,\n"
    "                     1.0 - pixel.y / screen_size.y * 2.0, 0.0, 1.0);\n"
    "  uv = mix(tex_rect.xy, tex_rect.zw, unit);\n"
    "  local_pos = unit * rect.zw;\n"
    "}\n";
static const char *textured_fragment_shader =
    "#version 330 core\n"
    "uniform sampler2D tex;\n"
    "uniform float opacity;\n"
    "uniform float radius;\n"
    "uniform vec2 rect_size;\n"
    "in vec2 uv;\n"
    "in vec2 local_pos;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  color = texture(tex, uv) * opacity;\n"
    "  if (radius > 0.0) {\n"
    "    vec2 half_size = rect_size * 0.5;\n"
    "    vec2 q = abs(local_pos - half_size) - (half_size - vec2(radius));\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;\n"
    "    float aa = max(fwidth(d), 0.5);\n"
    "    float coverage = 1.0 - smoothstep(-aa, aa, d);\n"
    "    color *= coverage;\n"
    "  }\n"
    "}\n";
/*
 * The fill program — the same rounded-rect coverage math as the
 * textured program, but a solid premultiplied color instead of a
 * sampled texture.  It paints the Material surface backing the
 * compositor slides under every WM-framed window (see the backing
 * note at gl_draw_top()).
 */
static const char *fill_vertex_shader =
    "#version 330 core\n"
    "layout(location = 0) in vec2 position;\n"
    "uniform vec4 rect;\n"
    "uniform vec2 screen_size;\n"
    "out vec2 local_pos;\n"
    "void main() {\n"
    "  vec2 unit = position * 0.5 + 0.5;\n"
    "  vec2 pixel = rect.xy + unit * rect.zw;\n"
    "  gl_Position = vec4(pixel.x / screen_size.x * 2.0 - 1.0,\n"
    "                     1.0 - pixel.y / screen_size.y * 2.0, 0.0, 1.0);\n"
    "  local_pos = unit * rect.zw;\n"
    "}\n";
static const char *fill_fragment_shader =
    "#version 330 core\n"
    "uniform vec4 fill_color;\n"          /* premultiplied */
    "uniform float opacity;\n"
    "uniform float radius;\n"
    "uniform vec2 rect_size;\n"
    "in vec2 local_pos;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  color = fill_color * opacity;\n"
    "  if (radius > 0.0) {\n"
    "    vec2 half_size = rect_size * 0.5;\n"
    "    vec2 q = abs(local_pos - half_size) - (half_size - vec2(radius));\n"
    "    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;\n"
    "    float aa = max(fwidth(d), 0.5);\n"
    "    float coverage = 1.0 - smoothstep(-aa, aa, d);\n"
    "    color *= coverage;\n"
    "  }\n"
    "}\n";
static const char *shadow_fragment_shader =
    "#version 330 core\n"
    "uniform vec2 window_size;\n"
    "uniform vec2 shadow_margin;\n"
    "uniform float radius;\n"
    "uniform float sigma;\n"
    "uniform float shadow_opacity;\n"
    "in vec2 local_pos;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  vec2 half_size = window_size * 0.5;\n"
    "  vec2 p = local_pos - shadow_margin - half_size;\n"
    "  vec2 q = abs(p) - (half_size - vec2(radius));\n"
    "  float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;\n"
    "  float outside = max(d, 0.0);\n"
    "  float alpha = shadow_opacity * exp(-outside * outside / (2.0 * sigma * sigma));\n"
    "  color = vec4(0.0, 0.0, 0.0, alpha);\n"
    "}\n";
static void compositor_update_screen_size(void);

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

/* XDamageNotifyEvent layout, kept local so libXdamage remains optional at
 * build time. The XDamage event has no level/more fields. */
typedef struct {
    int type;
    unsigned long serial;
    Bool send_event;
    Display *display;
    Drawable drawable;
    GalaxyDamage damage;
    int level;
    Bool more;
    Time timestamp;
    XRectangle area;
    XRectangle geometry;
} GalaxyDamageNotifyEvent;

static FN_DamageQueryExtension f_damage_query_extension;
static FN_DamageCreate         f_damage_create;
static FN_DamageDestroy        f_damage_destroy;
static FN_DamageSubtract       f_damage_subtract;
static int damage_event_base = -1;
static bool damage_available;
static double fps_previous_frame;
static double fps_measured;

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

static bool damage_intersects(int x, int y, int w, int h)
{
    if (damage_full)
        return true;
    if (w <= 0 || h <= 0)
        return false;
    for (int i = 0; i < damage_n; i++) {
        const XRectangle *r = &damage_rects[i];
        if (x < (int)r->x + (int)r->width &&
                x + w > (int)r->x &&
                y < (int)r->y + (int)r->height &&
                y + h > (int)r->y)
            return true;
    }
    return false;
}

/* compositor_damage_rect() — mark a backdrop region as changed. */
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

static void gl_debug_check(const char *where)
{
    if (!dbg_on())
        return;
    GLenum error;
    while ((error = glGetError()) != GL_NO_ERROR) {
        fprintf(stderr, GALAXY_NAME ": GL error 0x%04x after %s\n",
                error, where);
        exit(EXIT_FAILURE);
    }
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
    bool     ghost_from_gl;
    int      ghost_radius;
    bool     frame_backing;   /* a WM frame: draw the Material surface  */
    double   ghost_t0;      /* paint time the ghost's curve started         */
    double   ghost_a0;      /* the window's opacity when it was snapshotted */
    unsigned order;         /* last index in the root stacking order      */
    unsigned long long drawn_no; /* number of the last frame that drew it   */
    bool     seen;          /* repainted this frame                       */
    GLXPixmap glx_pix;
    GLuint    gl_texture;
    GLuint    move_gl_texture;
    GLuint    blur_texture;
    int       blur_x, blur_y, blur_w, blur_h;
    unsigned  blur_config_generation;
    bool      blur_valid;
    GLXPixmap shadow_glx_pix;
    GLuint    shadow_gl_texture;
    bool      gl_bound;
    bool      gl_dirty;
    bool      unredirected;
    bool      gl_has_alpha;
    XRectangle *shape;          /* XShape outline; nullptr = rectangular */
    int       shape_n;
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
    if (t->glx_pix) {
        if (t->gl_bound && glx_release_texture) {
            /* glXReleaseTexImageEXT detaches the pixmap from the
             * CURRENTLY BOUND texture object — bind ours first, or the
             * release (and every later rebind in gl_top_texture) would
             * hit whichever texture the previous draw left bound,
             * cross-wiring this window's pixels into another window. */
            glBindTexture(GL_TEXTURE_2D, t->gl_texture);
            glx_release_texture(dpy, t->glx_pix, GLX_FRONT_LEFT_EXT);
        }
        glXDestroyGLXPixmap(dpy, t->glx_pix);
        t->glx_pix = None;
        t->gl_bound = false;
    }
    if (t->gl_texture)
        glDeleteTextures(1, &t->gl_texture);
    t->gl_texture = 0;
    t->gl_bound = false;
    t->gl_dirty = false;
    if (t->move_gl_texture)
        glDeleteTextures(1, &t->move_gl_texture);
    t->move_gl_texture = 0;
    t->ghost_from_gl = false;
    t->ghost_radius = 0;
    t->frame_backing = false;
        glDeleteTextures(1, &t->blur_texture);
    t->blur_texture = 0;
    t->blur_valid = false;
    if (t->shape)
        XFree(t->shape);
    t->shape = nullptr;
    t->shape_n = 0;
    if (t->shadow_glx_pix) {
        if (glx_release_texture) {
            /* same rule as the window pixmap above: release from OUR
             * texture object, not from whatever is currently bound */
            glBindTexture(GL_TEXTURE_2D, t->shadow_gl_texture);
            glx_release_texture(dpy, t->shadow_glx_pix, GLX_FRONT_LEFT_EXT);
        }
        if (t->shadow_gl_texture)
            glDeleteTextures(1, &t->shadow_gl_texture);
        glXDestroyGLXPixmap(dpy, t->shadow_glx_pix);
        t->shadow_glx_pix = None;
        t->shadow_gl_texture = 0;
    }
    if (t->move_pic || t->move_gl_texture)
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

/*
 * top_is_panel() — is this tracked toplevel the top panel bar?
 * (Defined in the Painting section; forward-declared here for the
 * shadow helpers.)
 */
static bool top_is_panel(Top *t);
static bool top_is_chrome(Top *t);

/*
 * top_shadow_margin() — how far the shadow canvas extends past the
 * window. Ordinary windows and the dock get the wide, airy gaussian;
 * the panel gets a tight Material elevation: only a few pixels of
 * falloff, mostly reading as a thin line under the bar.
 */
static int top_shadow_margin(Top *t)
{
    if (top_is_panel(t))
        return 4;                     /* panel: shadow-xs               */
    return 6;                          /* windows/dock: shadow-sm        */
}

static bool top_shadow_create(Top *t, int w, int h)
{
    enum { scale = 2 };
    bool dock = t->w == taskbar_window();
    bool panel = top_is_panel(t);
    int margin = top_shadow_margin(t);
    Client *framed_client = wm_find_frame(t->w);
    int radius = 0;
    if (dock)
        radius = taskbar_corner_radius();
    else if (framed_client)
        radius = frame_client_corner_radius(framed_client);
    if (panel)
        radius = 0;        /* the panel bar is square, never rounded */
    /* Shell-owned rounded surfaces (menus, OSD, popover) are not wm
     * clients; wm_find_frame() is NULL and the generic radius would be
     * the *client* 16 instead of the 12px shape they actually draw.
     * Their shadow must follow their own frame, or the gaussian hugs
     * a tighter corner than the surface does. */
    if (sni_menu_is_window(t->w) || session_menu_is_window(t->w) ||
            osd_is_window(t->w) || popover_is_window(t->w))
        radius = 12;
    if (t->shadow_pic && t->shadow_w == w && t->shadow_h == h &&
            t->shadow_radius == radius)
        return true;
    if (t->shadow_pic || t->shadow_pm) {
        if (t->shadow_glx_pix) {
            if (glx_release_texture) {
                glBindTexture(GL_TEXTURE_2D, t->shadow_gl_texture);
                glx_release_texture(dpy, t->shadow_glx_pix,
                                    GLX_FRONT_LEFT_EXT);
            }
            if (t->shadow_gl_texture)
                glDeleteTextures(1, &t->shadow_gl_texture);
            glXDestroyGLXPixmap(dpy, t->shadow_glx_pix);
            t->shadow_glx_pix = None;
            t->shadow_gl_texture = 0;
        }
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
    /* Tailwind shadow-xs / shadow-sm scale: a tight single gaussian
     * with a 1px downward drop and low opacity — the minimal "card
     * lift" look, no ambient spread at all.  One flat wide gaussian
     * read as a smudge/torch around the whole surface; this keeps
     * the falloff inside a few pixels.
     *   windows/dock  shadow-sm: sigma 1.5 @ 0.07 (≈ rgb(0 0 0 / 0.05-0.07)
     *                + 1px drop)
     *   panel        shadow-xs: sigma 1.0 @ 0.10, no drop
     */
    double key_sigma = panel ? 1.0 : 1.5;
    double key_strength = panel ? 0.10 : 0.07;
    double amb_sigma = 0.0;                /* no ambient layer: minimal */
    double amb_strength = 0.0;
    double drop = panel ? 0.0 : 1.0;       /* 1px drop, like Tailwind */
    double cy_shadow = cy + drop;
    for (int sy = 0; sy < src_h; sy++) {
        double py = ((double)sy + 0.5) * canvas_h / src_h;
        for (int sx = 0; sx < src_w; sx++) {
            double px = ((double)sx + 0.5) * canvas_w / src_w;
            double d = rounded_rect_distance(px, py, cx, cy_shadow,
                                             w / 2.0, h / 2.0, radius);
            if (d > 0.0) {
                double alpha = key_strength *
                    exp(-(d * d) / (2.0 * key_sigma * key_sigma));
                if (amb_sigma > 0.0)
                    alpha += amb_strength *
                        exp(-(d * d) / (2.0 * amb_sigma * amb_sigma));
                if (alpha > 1.0)
                    alpha = 1.0;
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
    if (fps_previous_frame > 0.0 &&
            (double)now_us() / 1000000.0 - fps_previous_frame > 1.0)
        return 0;
    return (int)(fps_measured + 0.5);
}

static void compositor_note_frame(double t)
{
    if (fps_previous_frame == 0.0) {
        fps_previous_frame = t;
        return;
    }
    double elapsed = t - fps_previous_frame;
    fps_previous_frame = t;
    if (elapsed <= 0.0 || elapsed > 0.25)
        return;
    double instantaneous = 1.0 / elapsed;
    fps_measured += (instantaneous - fps_measured) * 0.35;
}

void compositor_release_wallpaper_texture(void)
{
    if (!gl_ready)
        return;
    if (wallpaper_glx) {
        if (glx_release_texture) {
            /* release from the wallpaper's own texture object —
             * glXReleaseTexImageEXT acts on the currently bound one */
            glBindTexture(GL_TEXTURE_2D, wallpaper_texture);
            glx_release_texture(dpy, wallpaper_glx, GLX_FRONT_LEFT_EXT);
        }
        if (wallpaper_texture)
            glDeleteTextures(1, &wallpaper_texture);
        glXDestroyGLXPixmap(dpy, wallpaper_glx);
    }
    wallpaper_glx = None;
    wallpaper_texture = 0;
    wallpaper_texture_source = None;
}

/*
 * gl_fbconfig_for_depth() — texture-from-pixmap needs a config whose
 * visual depth equals the pixmap depth.  Binding a 32-bit ARGB pixmap
 * through a 24-bit config can drop its alpha on some drivers, which
 * turns transparent rounded corners black.
 */
static GLXFBConfig gl_fbconfig_for_depth(unsigned depth)
{
    static GLXFBConfig cache[33];
    if (depth > 32)
        return nullptr;
    if (cache[depth])
        return cache[depth];

    int count = 0;
    GLXFBConfig *configs = glXGetFBConfigs(dpy, nscreen, &count);
    int bind_attr = depth == 32 ? GLX_BIND_TO_TEXTURE_RGBA_EXT
                                : GLX_BIND_TO_TEXTURE_RGB_EXT;
    for (int i = 0; configs && i < count; i++) {
        XVisualInfo *vi = glXGetVisualFromFBConfig(dpy, configs[i]);
        if (!vi)
            continue;
        bool same_depth = (unsigned)vi->depth == depth;
        XFree(vi);
        int drawable = 0, bindable = 0, targets = 0;
        glXGetFBConfigAttrib(dpy, configs[i], GLX_DRAWABLE_TYPE, &drawable);
        glXGetFBConfigAttrib(dpy, configs[i], bind_attr, &bindable);
        glXGetFBConfigAttrib(dpy, configs[i],
                             GLX_BIND_TO_TEXTURE_TARGETS_EXT, &targets);
        if (same_depth && (drawable & GLX_PIXMAP_BIT) && bindable &&
                (targets & GLX_TEXTURE_2D_BIT_EXT)) {
            cache[depth] = configs[i];
            break;
        }
    }
    if (configs)
        XFree(configs);
    return cache[depth];
}

static GLuint gl_texture_from_pixmap(Pixmap source, bool has_alpha,
                                     GLXPixmap *glx_pix,
                                     GLuint *texture)
{
    Window geometry_root;
    int gx, gy;
    unsigned gw, gh, border, depth = 0;
    if (!XGetGeometry(dpy, source, &geometry_root, &gx, &gy, &gw, &gh,
                      &border, &depth))
        return 0;
    GLXFBConfig config = gl_fbconfig_for_depth(depth);
    if (!config)
        config = gl_fbconfig;
    has_alpha = has_alpha && depth == 32;
    const int attrs[] = {
        GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT,
        GLX_TEXTURE_FORMAT_EXT,
            has_alpha ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT,
        None
    };
    *glx_pix = glXCreatePixmap(dpy, config, source, attrs);
    if (!*glx_pix) {
        if (!glx_pixmap_failure_warned) {
            fprintf(stderr, GALAXY_NAME
                    ": GLX_EXT_texture_from_pixmap rejected pixmap %lu; "
                    "skipping it\n", source);
            glx_pixmap_failure_warned = true;
        }
        return 0;
    }
    glGenTextures(1, texture);
    if (!*texture) {
        glXDestroyGLXPixmap(dpy, *glx_pix);
        *glx_pix = None;
        return 0;
    }
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glx_bind_texture(dpy, *glx_pix, GLX_FRONT_LEFT_EXT, nullptr);
    return *texture;
}

static bool gl_copy_texture(GLuint source, int width, int height,
                            GLuint *destination)
{
    if (!source || width < 1 || height < 1)
        return false;

    GLint old_read = 0, old_draw = 0, old_texture = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);

    GLuint framebuffers[2] = {0, 0};
    GLuint copy = 0;
    glGenFramebuffers(2, framebuffers);
    glGenTextures(1, &copy);
    if (!framebuffers[0] || !framebuffers[1] || !copy)
        goto failed;

    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffers[0]);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, source, 0);
    if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) !=
            GL_FRAMEBUFFER_COMPLETE)
        goto failed;

    glBindTexture(GL_TEXTURE_2D, copy);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffers[1]);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, copy, 0);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) !=
            GL_FRAMEBUFFER_COMPLETE)
        goto failed;

    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)old_draw);
    glBindTexture(GL_TEXTURE_2D, (GLuint)old_texture);
    glDeleteFramebuffers(2, framebuffers);
    *destination = copy;
    return true;

failed:
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)old_draw);
    glBindTexture(GL_TEXTURE_2D, (GLuint)old_texture);
    glDeleteFramebuffers(2, framebuffers);
    if (copy)
        glDeleteTextures(1, &copy);
    return false;
}

static bool gl_top_texture(Top *t);

static bool gl_preview_storage(int width, int height)
{
    GLint old_read = 0, old_draw = 0, old_active_texture = 0;
    GLint old_texture = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &old_active_texture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);

    if (!preview_framebuffer)
        glGenFramebuffers(1, &preview_framebuffer);
    if (!preview_texture)
        glGenTextures(1, &preview_texture);
    bool complete = preview_framebuffer && preview_texture;

    if (complete &&
            (preview_capacity_w < width || preview_capacity_h < height)) {
        int capacity_w = width > preview_capacity_w ? width : preview_capacity_w;
        int capacity_h = height > preview_capacity_h ? height : preview_capacity_h;
        glBindTexture(GL_TEXTURE_2D, preview_texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, capacity_w, capacity_h, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        preview_capacity_w = capacity_w;
        preview_capacity_h = capacity_h;
    }

    if (complete) {
        glBindFramebuffer(GL_FRAMEBUFFER, preview_framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, preview_texture, 0);
        complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                   GL_FRAMEBUFFER_COMPLETE;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)old_draw);
    glBindTexture(GL_TEXTURE_2D, (GLuint)old_texture);
    glActiveTexture((GLenum)old_active_texture);
    return complete;
}

static cairo_surface_t *gl_window_preview(Top *t, int width, int height)
{
    if (!gl_top_texture(t))
        return nullptr;
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return nullptr;
    }
    if (!gl_preview_storage(width, height)) {
        fprintf(stderr, GALAXY_NAME ": preview framebuffer is incomplete\n");
        cairo_surface_destroy(surface);
        return nullptr;
    }

    GLint old_read = 0, old_draw = 0, old_viewport[4] = {0};
    GLint old_program = 0, old_vao = 0, old_active_texture = 0;
    GLint old_texture = 0;
    GLint blend_src_rgb = 0, blend_dst_rgb = 0;
    GLint blend_src_alpha = 0, blend_dst_alpha = 0;
    GLfloat old_clear[4] = {0};
    GLboolean old_blend = glIsEnabled(GL_BLEND);
    GLboolean old_scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint old_scissor_box[4] = {0};
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
    glGetIntegerv(GL_VIEWPORT, old_viewport);
    glGetIntegerv(GL_CURRENT_PROGRAM, &old_program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &old_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &old_active_texture);
    glGetIntegerv(GL_BLEND_SRC_RGB, &blend_src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &blend_dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src_alpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst_alpha);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, old_clear);
    glGetIntegerv(GL_SCISSOR_BOX, old_scissor_box);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &old_texture);

    glBindFramebuffer(GL_FRAMEBUFFER, preview_framebuffer);
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    GalaxyColor background = theme_color(PAL_BG);
    glClearColor((GLfloat)background.r, (GLfloat)background.g,
                 (GLfloat)background.b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(textured_program);
    glUniform1i(glGetUniformLocation(textured_program, "tex"), 0);
    glUniform4f(glGetUniformLocation(textured_program, "rect"),
                0.0f, 0.0f, (float)width, (float)height);
    glUniform4f(glGetUniformLocation(textured_program, "tex_rect"),
                0.0f, 1.0f, 1.0f, 0.0f);
    glUniform2f(glGetUniformLocation(textured_program, "screen_size"),
                (float)width, (float)height);
    glUniform1f(glGetUniformLocation(textured_program, "opacity"), 1.0f);
    glUniform1f(glGetUniformLocation(textured_program, "radius"), 0.0f);
    glUniform2f(glGetUniformLocation(textured_program, "rect_size"),
                (float)width, (float)height);
    glBindTexture(GL_TEXTURE_2D, t->gl_texture);
    glBindVertexArray(blur_vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    cairo_surface_flush(surface);
    glReadPixels(0, 0, width, height, GL_BGRA, GL_UNSIGNED_BYTE,
                 cairo_image_surface_get_data(surface));

    glBindVertexArray((GLuint)old_vao);
    glUseProgram((GLuint)old_program);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)old_read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)old_draw);
    glViewport(old_viewport[0], old_viewport[1],
               old_viewport[2], old_viewport[3]);
    glBindTexture(GL_TEXTURE_2D, (GLuint)old_texture);
    glActiveTexture((GLenum)old_active_texture);
    glClearColor(old_clear[0], old_clear[1], old_clear[2], old_clear[3]);
    glScissor(old_scissor_box[0], old_scissor_box[1],
              old_scissor_box[2], old_scissor_box[3]);
    if (old_scissor)
        glEnable(GL_SCISSOR_TEST);
    if (old_blend)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    glBlendFuncSeparate((GLenum)blend_src_rgb, (GLenum)blend_dst_rgb,
                        (GLenum)blend_src_alpha, (GLenum)blend_dst_alpha);
    gl_debug_check("window preview");
    cairo_surface_mark_dirty(surface);
    return surface;
}

static void gl_draw_textured_rounded(GLuint texture, int x, int y, int w, int h,
                                     double alpha,
                                     double tx0, double ty0,
                                     double tx1, double ty1,
                                     double radius)
{
    if (!texture || w <= 0 || h <= 0 || alpha <= 0.0)
        return;
    /* The textured program's fragment shader already computes the
     * rounded-rect coverage (radius + rect_size uniforms); the old
     * immediate-mode quad path ignored the radius, so translucent
     * surfaces — the blur behind them included — drew as a square
     * that visibly overflowed the window's border-radius. */
    glUseProgram(textured_program);
    glUniform1i(glGetUniformLocation(textured_program, "tex"), 0);
    glUniform4f(glGetUniformLocation(textured_program, "rect"),
                (float)x, (float)y, (float)w, (float)h);
    glUniform4f(glGetUniformLocation(textured_program, "tex_rect"),
                (float)tx0, (float)ty0, (float)tx1, (float)ty1);
    glUniform2f(glGetUniformLocation(textured_program, "screen_size"),
                (float)sw, (float)sh);
    glUniform1f(glGetUniformLocation(textured_program, "opacity"),
                (float)alpha);
    glUniform1f(glGetUniformLocation(textured_program, "radius"),
                (float)(radius > 0.0 ? radius : 0.0));
    glUniform2f(glGetUniformLocation(textured_program, "rect_size"),
                (float)w, (float)h);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindVertexArray(blur_vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    glUseProgram(0);
}

static void gl_draw_textured(GLuint texture, int x, int y, int w, int h,
                             double alpha,
                             double tx0, double ty0, double tx1, double ty1)
{
    gl_draw_textured_rounded(texture, x, y, w, h, alpha,
                             tx0, ty0, tx1, ty1, 0.0);
}

/*
 * gl_fill_rounded() — solid rounded rectangle in the ONE /
 * ONE_MINUS_SRC_ALPHA blend the paint loop runs.  <c> is straight
 * alpha; the uniform carries it premultiplied.  This is the Material
 * surface backing every WM-framed window is drawn over — see the
 * backing note at gl_draw_top().
 */
static void gl_fill_rounded(GalaxyColor c, int x, int y, int w, int h,
                             double alpha, double radius)
{
    if (w <= 0 || h <= 0 || alpha <= 0.0)
        return;
    glUseProgram(fill_program);
    glUniform4f(glGetUniformLocation(fill_program, "rect"),
                (float)x, (float)y, (float)w, (float)h);
    glUniform2f(glGetUniformLocation(fill_program, "screen_size"),
                (float)sw, (float)sh);
    glUniform4f(glGetUniformLocation(fill_program, "fill_color"),
                (float)(c.r * c.a), (float)(c.g * c.a),
                (float)(c.b * c.a), (float)c.a);
    glUniform1f(glGetUniformLocation(fill_program, "opacity"),
                (float)alpha);
    glUniform1f(glGetUniformLocation(fill_program, "radius"),
                (float)(radius > 0.0 ? radius : 0.0));
    glUniform2f(glGetUniformLocation(fill_program, "rect_size"),
                (float)w, (float)h);
    glBindVertexArray(blur_vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    glUseProgram(0);
}

static void gl_blur_storage(int width, int height)
{
    int w = width, h = height;
    for (int i = 0; i < GL_BLUR_LEVELS; i++) {
        w = w > 1 ? w : 1;
        h = h > 1 ? h : 1;
        BlurLevel *level = &blur_levels[i];
        if (!level->texture)
            glGenTextures(1, &level->texture);
        if (!level->framebuffer)
            glGenFramebuffers(1, &level->framebuffer);
        if (level->capacity_w < w || level->capacity_h < h) {
            int capacity_w = w > level->capacity_w ? w : level->capacity_w;
            int capacity_h = h > level->capacity_h ? h : level->capacity_h;
            glBindTexture(GL_TEXTURE_2D, level->texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                         capacity_w, capacity_h, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glBindFramebuffer(GL_FRAMEBUFFER, level->framebuffer);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, level->texture, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) !=
                    GL_FRAMEBUFFER_COMPLETE)
                glx_fatal("blur framebuffer is incomplete");
            level->capacity_w = capacity_w;
            level->capacity_h = capacity_h;
        }
        level->width = w;
        level->height = h;
        w /= 2;
        h /= 2;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static void gl_blur_pass(GLuint program, const BlurLevel *source,
                         const BlurLevel *target, double offset)
{
    glBindFramebuffer(GL_FRAMEBUFFER, target->framebuffer);
    glViewport(0, 0, target->width, target->height);
    glUseProgram(program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source->texture);
    glUniform1i(glGetUniformLocation(program, "tex"), 0);
    float half_x = 0.5f / source->capacity_w;
    float half_y = 0.5f / source->capacity_h;
    float scale_x = (float)source->width / source->capacity_w;
    float scale_y = (float)source->height / source->capacity_h;
    glUniform2f(glGetUniformLocation(program, "halfpixel"), half_x, half_y);
    glUniform2f(glGetUniformLocation(program, "texscale"), scale_x, scale_y);
    glUniform2f(glGetUniformLocation(program, "uvmax"),
                scale_x - half_x, scale_y - half_y);
    glUniform1f(glGetUniformLocation(program, "offset"), (float)offset);
    glBindVertexArray(blur_vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

/*
 * gl_blur_region() — frost the backdrop behind one window: copy the
 * region into the multi-level blur chain, run it down and back up, and
 * draw the result (rounded to the surface's corner radius) over the
 * scene.  The frost is cached per window and redrawn from the cache
 * while geometry, config generation and damage all hold still.
 *
 * The draw alpha is the window's OWN fade (t->alpha * t->opacity, the
 * same factor gl_draw_top_texture draws its texture with): bubbles
 * and toasts fade out through t->alpha, and a frost that stayed at
 * full strength would linger behind the vanishing toast — the delayed
 * frosted-blur disappearance.  Scaling it here makes the frost and the
 * bubble fade together; the alpha never enters the cache key because
 * it only scales the cached texture's draw, not its content.
 */
static void gl_blur_region(Top *top, int x, int y, int width, int height,
                           double clip_radius)
{
    double frost = top->alpha * top->opacity;
    if (frost < 0.0) frost = 0.0;
    if (frost > 1.0) frost = 1.0;
    if (x < 0) {
        width += x;
        x = 0;
    }
    if (y < 0) {
        height += y;
        y = 0;
    }
    if (x + width > sw)
        width = sw - x;
    if (y + height > sh)
        height = sh - y;
    if (width < 2 || height < 2)
        return;
    unsigned config_gen = config_generation();
    if (top->blur_valid && top->blur_texture &&
            top->blur_x == x && top->blur_y == y &&
            top->blur_w == width && top->blur_h == height &&
            top->blur_config_generation == config_gen &&
            !damage_intersects(x, y, width, height)) {
        gl_draw_textured_rounded(top->blur_texture, x, y, width, height,
                                 frost, 0.0, 1.0, 1.0, 0.0, clip_radius);
        return;
    }
    gl_blur_storage(width, height);
    int source_y = sh - (y + height);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, blur_levels[0].texture);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, source_y,
                        width, height);

    int strength = cfg_int("material.blur_strength",
                           DEFAULT_CONFIG_MATERIAL_BLUR_STRENGTH, 2, 16);
    int passes = (strength + 3) / 4;
    if (passes < 1)
        passes = 1;
    if (passes >= GL_BLUR_LEVELS)
        passes = GL_BLUR_LEVELS - 1;
    float offset = 1.0f + (float)strength / 8.0f;
    glDisable(GL_BLEND);
    for (int i = 1; i <= passes; i++)
        gl_blur_pass(blur_down_program, &blur_levels[i - 1],
                     &blur_levels[i], offset);
    for (int i = passes; i > 0; i--)
        gl_blur_pass(blur_up_program, &blur_levels[i],
                     &blur_levels[i - 1], offset);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glUseProgram(0);
    glBindVertexArray(0);
    glViewport(0, 0, sw, sh);
    glEnable(GL_BLEND);
    GLuint cached_texture = 0;
    if (gl_copy_texture(blur_levels[0].texture, width, height,
                        &cached_texture)) {
        if (top->blur_texture)
            glDeleteTextures(1, &top->blur_texture);
        top->blur_texture = cached_texture;
        top->blur_x = x;
        top->blur_y = y;
        top->blur_w = width;
        top->blur_h = height;
        top->blur_config_generation = config_gen;
        top->blur_valid = true;
    }
    glEnable(GL_SCISSOR_TEST);
    glScissor(x, sh - (y + height), width, height);
    gl_draw_textured_rounded(blur_levels[0].texture, x, y, width, height,
                             frost, 0.0,
                             (double)height / blur_levels[0].capacity_h,
                             (double)width / blur_levels[0].capacity_w,
                             0.0, clip_radius);
    glDisable(GL_SCISSOR_TEST);
}

/*
 * top_query_shape() — remember the XShape bounding outline of an unframed
 * popup.  Pixels outside it are undefined (usually black) in the named
 * pixmap and must not be drawn.
 */
static void top_query_shape(Top *t)
{
    if (t->w == None)                /* a ghost keeps its last outline */
        return;
    if (t->shape)
        XFree(t->shape);
    t->shape = nullptr;
    t->shape_n = 0;
    if (wm_find_frame(t->w))         /* framed clients use the radius path */
        return;

    int bounding = 0, clip = 0, bx, by, cx, cy;
    unsigned bw, bh, cw, ch;
    if (!XShapeQueryExtents(dpy, t->w, &bounding, &bx, &by, &bw, &bh,
                            &clip, &cx, &cy, &cw, &ch) || !bounding)
        return;
    int n = 0, order = 0;
    t->shape = XShapeGetRectangles(dpy, t->w, ShapeBounding, &n, &order);
    t->shape_n = t->shape ? n : 0;
}

/*
 * gl_draw_top_texture() — draw a window texture, limited to its XShape
 * outline when it has one (scaled along with pop-in and close animations).
 */
static void gl_draw_top_texture(const Top *t, GLuint texture, int x, int y,
                                int w, int h, double alpha, double radius)
{
    if (!t->shape || t->wd < 1 || t->ht < 1) {
        gl_draw_textured_rounded(texture, x, y, w, h,
                                 alpha, 0.0, 0.0, 1.0, 1.0, radius);
        return;
    }
    double sx = (double)w / t->wd, sy = (double)h / t->ht;
    glEnable(GL_SCISSOR_TEST);
    for (int i = 0; i < t->shape_n; i++) {
        const XRectangle *r = &t->shape[i];
        int x0 = x + (int)lround(r->x * sx);
        int y0 = y + (int)lround(r->y * sy);
        int x1 = x + (int)lround((r->x + r->width) * sx);
        int y1 = y + (int)lround((r->y + r->height) * sy);
        if (x1 <= x0 || y1 <= y0)
            continue;
        glScissor(x0, sh - y1, x1 - x0, y1 - y0);
        gl_draw_textured_rounded(texture, x, y, w, h,
                                 alpha, 0.0, 0.0, 1.0, 1.0, radius);
    }
    glDisable(GL_SCISSOR_TEST);
}

static bool gl_top_texture(Top *t)
{
    if (!t->glx_pix) {
        if (t->w != None) {
            XWindowAttributes wa;
            if (!XGetWindowAttributes(dpy, t->w, &wa) ||
                    wa.class != InputOutput) {
                t->no_pic = true;
                return false;
            }
            t->gl_has_alpha = wa.depth == 32;
            /* Only name a pixmap off a VIEWABLE window.  A paint can
             * run while a frame is already unmapped server-side but
             * its UnmapNotify has not been read yet (rapid taskbar
             * minimize/restore): naming an unviewable window yields a
             * dead pixmap id that GLX rejects — and the id would be
             * cached below and rejected every frame after, leaving a
             * mapped window forever unpainted.  Retry next frame. */
            if (!t->pm) {
                if (wa.map_state != IsViewable)
                    return false;
                t->pm = f_name_window_pixmap(dpy, t->w);
            }
            XRenderPictFormat *format =
                XRenderFindVisualFormat(dpy, wa.visual);
            if (format && !t->pic)
                t->pic = XRenderCreatePicture(dpy, t->pm, format, 0, nullptr);
        }
        if (!t->pm)
            return false;
        if (!gl_texture_from_pixmap(t->pm, t->gl_has_alpha,
                                    &t->glx_pix, &t->gl_texture)) {
            /* The bind failed (a transient driver hiccup, or an unmap
             * raced the naming).  The pixmap must NOT stay cached:
             * re-binding the same dead id would fail every frame and
             * the window would never show again.  Drop it so the next
             * frame names a fresh one. */
            top_release_buffers(t);
            return false;
        }
        t->gl_bound = true;
        t->gl_dirty = false;
        top_query_shape(t);
        if (t->w != None && damage_available && !t->dmg && f_damage_create)
            t->dmg = f_damage_create(dpy, t->w,
                                     GALAXY_DAMAGE_REPORT_RAW_RECTANGLES);
    } else {
        if (!t->gl_dirty)
            return true;
        /* A submitted scene frame was caused by damage. Rebinding here
         * publishes that pixmap's latest server-side contents without
         * recreating the GLXPixmap or touching client memory. */
        /* glXBindTexImageEXT attaches the pixmap to the CURRENTLY
         * BOUND texture object.  Without binding t->gl_texture first,
         * the damage of ANY window would splice its pixels into the
         * texture of whichever window was drawn last — every window
         * then showed a stranger's content, resampled to its own
         * rectangle (the "stretched display"). */
        glBindTexture(GL_TEXTURE_2D, t->gl_texture);
        if (t->gl_bound)
            glx_release_texture(dpy, t->glx_pix, GLX_FRONT_LEFT_EXT);
        glx_bind_texture(dpy, t->glx_pix, GLX_FRONT_LEFT_EXT, nullptr);
        t->gl_bound = true;
        t->gl_dirty = false;
        top_query_shape(t);
    }
    return true;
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
        if (t) {
            damage_add(t->x + de->area.x, t->y + de->area.y,
                       de->area.width, de->area.height);
            t->gl_dirty = true;
        }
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
        compositor_update_screen_size();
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

static void glx_fatal(const char *reason)
{
    fprintf(stderr, GALAXY_NAME ": hardware GL compositor unavailable: %s\n",
            reason);
    fprintf(stderr, GALAXY_NAME
            ": set GALAXY_ALLOW_SOFTWARE_GL=1 only for software-only tests\n");
    exit(EXIT_FAILURE);
}

static void gl_set_overlay_visible(bool visible)
{
    if (gl_overlay == None || visible == !gl_overlay_hidden)
        return;
    if (visible) {
        XRectangle bounds = {
            .x = 0, .y = 0,
            .width = (unsigned short)sw,
            .height = (unsigned short)sh,
        };
        XShapeCombineRectangles(dpy, gl_overlay, ShapeBounding, 0, 0,
                                &bounds, 1, ShapeSet, YXBanded);
    } else {
        XShapeCombineRectangles(dpy, gl_overlay, ShapeBounding, 0, 0,
                                nullptr, 0, ShapeSet, YXBanded);
    }
    gl_overlay_hidden = !visible;
}

static void compositor_update_screen_size(void)
{
    int width = DisplayWidth(dpy, nscreen);
    int height = DisplayHeight(dpy, nscreen);
    if (width <= 0 || height <= 0 || (width == sw && height == sh))
        return;
    sw = width;
    sh = height;
    damage_n = 0;
    if (gl_ready) {
        glViewport(0, 0, sw, sh);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0.0, sw, sh, 0.0, -1.0, 1.0);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        if (!gl_overlay_hidden) {
            XRectangle bounds = {
                .x = 0, .y = 0,
                .width = (unsigned short)sw,
                .height = (unsigned short)sh,
            };
            XShapeCombineRectangles(dpy, gl_overlay, ShapeBounding, 0, 0,
                                    &bounds, 1, ShapeSet, YXBanded);
        }
        wallpaper_reapply();
    }
    damage_full = true;
    tree_invalidate();
}

static void gl_update_overlay_visibility(void)
{
    for (Top *t = tops; t; t = t->next) {
        if (t->mapped && t->unredirected &&
                t->x == 0 && t->y == 0 && t->wd == sw && t->ht == sh) {
            gl_set_overlay_visible(false);
            return;
        }
    }
    gl_set_overlay_visible(true);
}

static GLuint gl_compile_shader(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(shader, sizeof log, nullptr, log);
        fprintf(stderr, GALAXY_NAME ": shader compile failed: %s\n", log);
        glx_fatal("shader compilation failed");
    }
    return shader;
}

static GLuint gl_link_program(const char *vertex_source,
                              const char *fragment_source)
{
    GLuint vertex = gl_compile_shader(GL_VERTEX_SHADER, vertex_source);
    GLuint pixel = gl_compile_shader(GL_FRAGMENT_SHADER, fragment_source);
    GLuint program = glCreateProgram();
    glAttachShader(program, vertex);
    glAttachShader(program, pixel);
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(pixel);
    GLint ok = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(program, sizeof log, nullptr, log);
        fprintf(stderr, GALAXY_NAME ": shader link failed: %s\n", log);
        glx_fatal("shader linking failed");
    }
    return program;
}

static void gl_blur_init(void)
{
    blur_down_program = gl_link_program(blur_vertex_shader, blur_down_shader);
    blur_up_program = gl_link_program(blur_vertex_shader, blur_up_shader);
    textured_program = gl_link_program(textured_vertex_shader,
                                       textured_fragment_shader);
    shadow_program = gl_link_program(textured_vertex_shader,
                                     shadow_fragment_shader);
    fill_program = gl_link_program(fill_vertex_shader, fill_fragment_shader);
    static const GLfloat vertices[] = {
        -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f,
        -1.0f,  1.0f, 1.0f, -1.0f,  1.0f, 1.0f,
    };
    glGenVertexArrays(1, &blur_vao);
    glGenBuffers(1, &blur_vbo);
    glBindVertexArray(blur_vao);
    glBindBuffer(GL_ARRAY_BUFFER, blur_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof vertices, vertices, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glBindVertexArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

static void gl_blur_shutdown(void)
{
    if (preview_framebuffer)
        glDeleteFramebuffers(1, &preview_framebuffer);
    if (preview_texture)
        glDeleteTextures(1, &preview_texture);
    preview_framebuffer = preview_texture = 0;
    preview_capacity_w = preview_capacity_h = 0;
    for (int i = 0; i < GL_BLUR_LEVELS; i++) {
        if (blur_levels[i].framebuffer)
            glDeleteFramebuffers(1, &blur_levels[i].framebuffer);
        if (blur_levels[i].texture)
            glDeleteTextures(1, &blur_levels[i].texture);
        blur_levels[i] = (BlurLevel){0};
    }
    if (blur_down_program)
        glDeleteProgram(blur_down_program);
    if (blur_up_program)
        glDeleteProgram(blur_up_program);
    if (textured_program)
        glDeleteProgram(textured_program);
    if (shadow_program)
        glDeleteProgram(shadow_program);
    if (fill_program)
        glDeleteProgram(fill_program);
    if (blur_vbo)
        glDeleteBuffers(1, &blur_vbo);
    if (blur_vao)
        glDeleteVertexArrays(1, &blur_vao);
    blur_down_program = blur_up_program = textured_program =
        shadow_program = fill_program = 0;
    blur_vbo = blur_vao = 0;
}

static void glx_init(void)
{
    int major = 0, minor = 0;
    if (!glXQueryVersion(dpy, &major, &minor) ||
            major < 1 || (major == 1 && minor < 3))
        glx_fatal("GLX 1.3 is required");

    static const int config_attrs[] = {
        GLX_X_RENDERABLE, True,
        GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT,
        GLX_RENDER_TYPE, GLX_RGBA_BIT,
        GLX_X_VISUAL_TYPE, GLX_TRUE_COLOR,
        GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8,
        GLX_ALPHA_SIZE, 8, GLX_DOUBLEBUFFER, True,
        GLX_BIND_TO_TEXTURE_RGB_EXT, True,
        GLX_BIND_TO_TEXTURE_RGBA_EXT, True,
        None
    };
    int count = 0;
    GLXFBConfig *configs =
        glXChooseFBConfig(dpy, nscreen, config_attrs, &count);
    if (!configs || count < 1)
        glx_fatal("no RGBA texture-from-pixmap framebuffer config");
    gl_fbconfig = configs[0];
    XFree(configs);

    const char *extensions =
        (const char *)glXQueryExtensionsString(dpy, nscreen);
    if (!extensions ||
            !strstr(extensions, "GLX_EXT_texture_from_pixmap"))
        glx_fatal("GLX_EXT_texture_from_pixmap is missing");

    gl_overlay = f_get_overlay_window(dpy, root);
    if (gl_overlay == None)
        glx_fatal("Composite overlay window could not be acquired");
    /* The overlay is a presentation surface, not an input target. */
    XShapeCombineRectangles(dpy, gl_overlay, ShapeInput, 0, 0,
                            nullptr, 0, ShapeSet, YXBanded);
    gl_window = glXCreateWindow(dpy, gl_fbconfig, gl_overlay, nullptr);
    if (!gl_window)
        glx_fatal("GLX overlay drawable creation failed");
    gl_context = glXCreateNewContext(dpy, gl_fbconfig, GLX_RGBA_TYPE,
                                     nullptr, True);
    if (!gl_context || !glXMakeCurrent(dpy, gl_window, gl_context))
        glx_fatal("direct GLX context creation failed");

    const char *renderer = (const char *)glGetString(GL_RENDERER);
    bool software = !renderer || !glXIsDirect(dpy, gl_context) ||
                    strstr(renderer, "llvmpipe") ||
                    strstr(renderer, "softpipe") ||
                    strstr(renderer, "swrast") ||
                    strstr(renderer, "software");
    if (software && !getenv("GALAXY_ALLOW_SOFTWARE_GL")) {
        glx_fatal(renderer ? renderer : "unknown software renderer");
    }

    glx_bind_texture = (void (*)(Display *, GLXDrawable, int, const int *))
        glXGetProcAddressARB((const GLubyte *)"glXBindTexImageEXT");
    glx_release_texture = (void (*)(Display *, GLXDrawable, int))
        glXGetProcAddressARB((const GLubyte *)"glXReleaseTexImageEXT");
    if (!glx_bind_texture || !glx_release_texture)
        glx_fatal("texture-from-pixmap entry points are unavailable");

    FN_SwapIntervalEXT swap_interval = (FN_SwapIntervalEXT)
        glXGetProcAddressARB((const GLubyte *)"glXSwapIntervalEXT");
    if (!swap_interval)
        glx_fatal("GLX_EXT_swap_control is missing");
    swap_interval(dpy, gl_window, 1);

    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    glViewport(0, 0, sw, sh);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, sw, sh, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    gl_blur_init();
    gl_ready = true;
    fprintf(stderr, GALAXY_NAME ": GL compositor active (%s)\n",
            renderer ? renderer : "unknown");
}

static void compositor_claim_cm_selection(void)
{
    char name[64];
    snprintf(name, sizeof name, "_NET_WM_CM_S%d", nscreen);
    cm_selection = XInternAtom(dpy, name, False);

    Window current_owner = XGetSelectionOwner(dpy, cm_selection);
    if (current_owner != None) {
        fprintf(stderr, GALAXY_NAME
                ": compositing manager selection %s already owned by "
                "0x%lx; leaving it alone\n",
                name, (unsigned long)current_owner);
        cm_selection = None;
        return;
    }

    XSetWindowAttributes attrs = {0};
    attrs.override_redirect = True;
    cm_selection_owner = XCreateWindow(
        dpy, root, 0, 0, 1, 1, 0, 0, InputOnly, CopyFromParent,
        CWOverrideRedirect, &attrs);
    if (cm_selection_owner == None) {
        fprintf(stderr, GALAXY_NAME
                ": could not create compositing manager selection window\n");
        cm_selection = None;
        return;
    }

    XSetSelectionOwner(dpy, cm_selection, cm_selection_owner, CurrentTime);
    if (XGetSelectionOwner(dpy, cm_selection) != cm_selection_owner) {
        fprintf(stderr, GALAXY_NAME
                ": could not claim compositing manager selection %s\n", name);
        XDestroyWindow(dpy, cm_selection_owner);
        cm_selection_owner = None;
        cm_selection = None;
        return;
    }

    /* Publish the owner as a root property too (the freedesktop
     * compositing-manager convention).  GTK probes the selection owner,
     * but Qt, Chromium/Electron, JavaFX and SDL read the root property
     * — without it they render as if no compositor existed, which is
     * exactly what makes their translucent windows turn opaque. */
    XChangeProperty(dpy, root, cm_selection, XA_WINDOW, 32, PropModeReplace,
                    (unsigned char *)&cm_selection_owner, 1);
}

static void compositor_release_cm_selection(void)
{
    if (cm_selection_owner == None)
        return;
    if (cm_selection != None &&
            XGetSelectionOwner(dpy, cm_selection) == cm_selection_owner) {
        XSetSelectionOwner(dpy, cm_selection, None, CurrentTime);
        XDeleteProperty(dpy, root, cm_selection);
    }
    XDestroyWindow(dpy, cm_selection_owner);
    cm_selection_owner = None;
    cm_selection = None;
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
                f_get_overlay_window = (FN_GetOverlayWindow)dlsym(lib, "XCompositeGetOverlayWindow");
                f_release_overlay_window = (FN_ReleaseOverlayWindow)dlsym(lib, "XCompositeReleaseOverlayWindow");
                f_redirect_window = (FN_RedirectWindow)dlsym(lib, "XCompositeRedirectWindow");
                f_unredirect_window = (FN_UnredirectWindow)dlsym(lib, "XCompositeUnredirectWindow");
                if (f_redirect_subwindows && f_name_window_pixmap &&
                        f_get_overlay_window && f_redirect_window &&
                        f_unredirect_window) {
                    f_redirect_subwindows(dpy, root, COMPOSITE_REDIRECT_MANUAL);
                    glx_init();
                    g_composite = true;
                    compositor_claim_cm_selection();
                    pre_scan_existing();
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
        if (gl_ready && !damage_available)
            glx_fatal("XDamage is required for the GL compositor");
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
    compositor_release_cm_selection();
    if (!g_composite)
        return;
    if (gl_ready)
        compositor_release_wallpaper_texture();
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
    if (gl_ready) {
        gl_blur_shutdown();
        glXMakeCurrent(dpy, None, nullptr);
    }
    if (gl_window)
        glXDestroyWindow(dpy, gl_window);
    if (gl_context)
        glXDestroyContext(dpy, gl_context);
    if (gl_overlay != None && f_release_overlay_window)
        f_release_overlay_window(dpy, root);
    root_pic = screen_pic = None;
    scene_pm = None;
    gl_window = None;
    gl_context = nullptr;
    gl_overlay = None;
    gl_overlay_hidden = false;
    gl_ready = false;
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
    (void)override_redirect;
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
    /* A (re)map starts a new server-side backing store: any pixmap the
     * previous map generation named is dead by now.  Normally the
     * matching UnmapNotify released it already (compositor_track_unmap
     * → top_release_buffers), but rapid minimize/restore spam can name
     * a pixmap in the race right after the server-side unmap — an id
     * that never binds again.  Dropping it here is the safety net that
     * keeps a restored window from staying invisible forever. */
    if (t->pm || t->glx_pix)
        top_release_buffers(t);
    if (compositor_warp_active(w)) {
        /* A restore genie is already carrying this window back out of
         * its dock button: compositor_warp_start() pinned it opaque so
         * no fade fights the strips.  The MapNotify arrives after that
         * pin (the map was requested before the warp started), and the
         * generic fade-in/pop-in below would clobber it — the window
         * would then fade and bounce on top of the genie.  The warp
         * owns this window's visibility; hand it over as-is. */
        t->alpha = 1.0;
        t->target = 1.0;
        t->pop_done = true;
        t->ghost = false;
        damage_add(t->x - 4, t->y - 4, t->wd + 8, t->ht + 8);
        return;
    }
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
    /* a layout glide dies with its window: top_release_buffers() below
     * already freed the move snapshot it drew from, so leaving the
     * flags set would make the window resume a bogus animation from
     * stale coordinates when it is mapped again (a restore). */
    t->layout_pending = false;
    t->layout_animating = false;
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
    GLuint gpu_snapshot = 0;
    bool from_gpu = gl_ready && t->glx_pix && t->gl_texture &&
        gl_copy_texture(t->gl_texture, t->wd, t->ht, &gpu_snapshot);
    Client *framed_client = wm_find_frame(t->w);
    int gpu_radius = from_gpu && framed_client
        ? frame_client_corner_radius(framed_client) : 0;
    /* Shell-owned rounded surfaces round their own corners via alpha;
     * a closing menu/toast ghost must not be clipped with the client
     * radius (16) either — see the draw path note above. */
    if (from_gpu && (sni_menu_is_window(t->w) ||
            session_menu_is_window(t->w) || osd_is_window(t->w) ||
            popover_is_window(t->w)))
        gpu_radius = 0;

    Picture source = None;
    int gx = t->x, gy = t->y, gw = t->wd, gh = t->ht;
    Pixmap pm = None;
    Picture pic = None;
    if (!from_gpu) {
        XRenderPictFormat *fmt =
            XRenderFindStandardFormat(dpy, PictStandardARGB32);
        bool from_scene = frame_no != 0 && t->drawn_no == frame_no && root_pic;
        if (!fmt)
            return false;
        if (from_scene) {
            source = root_pic;
            gx = t->dx;
            gy = t->dy;
            gw = t->dw;
            gh = t->dh;
        } else {
            XWindowAttributes wa;
            if (!t->pic || !XGetWindowAttributes(dpy, t->w, &wa) ||
                    wa.map_state != IsViewable)
                return false;
            source = t->pic;
            gx = wa.x;
            gy = wa.y;
            gw = wa.width;
            gh = wa.height;
        }
        pm = XCreatePixmap(dpy, root, (unsigned)gw, (unsigned)gh, 32);
        if (!pm)
            return false;
        pic = XRenderCreatePicture(dpy, pm, fmt, 0, nullptr);
        if (!pic) {
            XFreePixmap(dpy, pm);
            return false;
        }
        XRenderComposite(dpy, PictOpSrc, source, None, pic,
                         from_scene ? gx : 0, from_scene ? gy : 0, 0, 0,
                         0, 0, (unsigned)gw, (unsigned)gh);
    }
    XRectangle *shape = t->shape; /* the ghost keeps the window's outline */
    int shape_n = t->shape_n;
    t->shape = nullptr;
    top_release_buffers(t);      /* out with the old, in with the copy */
    t->shape = shape;
    t->shape_n = shape_n;
    top_unlink(t);
    t->w = None;                 /* no longer a window of its own */
    if (from_gpu)
        t->gl_texture = gpu_snapshot;
    else {
        t->pm = pm;
        t->pic = pic;
    }
    t->wd = gw;
    t->ht = gh;
    t->gx = gx;
    t->gy = gy;
    t->ghost = true;
    t->ghost_from_gl = from_gpu;
    t->ghost_radius = gpu_radius;
    t->frame_backing = framed_client != nullptr;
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
        GLuint move_gl_texture = t->move_gl_texture;
        int move_w = t->move_w, move_h = t->move_h;
        t->move_pm = None;
        t->move_pic = None;
        t->move_gl_texture = 0;
        top_release_buffers(t);
        t->move_pm = move_pm;
        t->move_pic = move_pic;
        t->move_gl_texture = move_gl_texture;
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
    if (!g_composite || !t || t->wd < 1 || t->ht < 1 ||
            max_width < 1 || max_height < 1)
        return nullptr;

    double scale = fmin((double)max_width / t->wd,
                        (double)max_height / t->ht);
    int width = (int)lround(t->wd * scale);
    int height = (int)lround(t->ht * scale);
    if (width < 1) width = 1;
    if (height < 1) height = 1;

    if (gl_ready)
        return gl_window_preview(t, width, height);
    if (!t->pic)
        return nullptr;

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
    if (!t || t->move_pic || t->move_gl_texture ||
            t->wd < 1 || t->ht < 1)
        return;
    if (gl_ready && gl_top_texture(t) &&
            gl_copy_texture(t->gl_texture, t->wd, t->ht,
                            &t->move_gl_texture)) {
        t->move_w = t->wd;
        t->move_h = t->ht;
        return;
    }
    if (!t->pic)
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
    if (t->move_gl_texture)
        glDeleteTextures(1, &t->move_gl_texture);
    t->move_pic = None;
    t->move_pm = None;
    t->move_gl_texture = 0;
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
        if (!t->move_pic && !t->move_gl_texture)
            return;
        t->layout_x = t->x;
        t->layout_y = t->y;
        t->layout_w = t->wd;
        t->layout_h = t->ht;
    }

    t->layout_pending = t->move_pic != None || t->move_gl_texture != 0;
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
 * panel_glass_alpha() — the panel bar's configured translucency
 * ([panel] alpha as a percent, 0..100; 0 = the classic opaque bar).
 * The compositor frosts the backdrop behind the bar only when this is
 * set: an opaque bar completely hides what sits behind it, so a blur
 * there would never be visible.  Like blur_enabled(), this is read per
 * frame rather than cached, so live config changes take effect at the
 * next paint; the cached GLX frost's config-generation key already
 * covers [panel] alpha changes (any config edit bumps the generation).
 */
static int panel_glass_alpha(void)
{
    return cfg_int("panel.alpha", 0, 0, 100);
}

/*
 * blur_region() — soften a rectangle of the current scene in place,
 * blended at <alpha> (1.0 = the plain in-place frost).
 *
 * Cheap-but-good blur: downscale the region into a small scratch
 * picture with the server's best filter, then scale it back up —
 * each step averages pixels, and two passes (down+up, repeated for
 * stronger settings) approximate a gaussian frost well enough for
 * glass surfaces.  This runs every frame for the panel strip, so it
 * must stay proportional to the blurred area, not the screen.
 */
static void blur_region(int x, int y, int w, int h, double alpha)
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
    if (alpha < 0.0) alpha = 0.0;
    if (alpha > 1.0) alpha = 1.0;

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

    /* Frost fade: while a bubble/toast fades out (draw_top draws its
     * texture at the window's own alpha) the frost must fade WITH it,
     * or a fully-blurred rectangle lingers behind the vanishing toast.
     * The final upscale pass then composites the frost OVER the still
     * sharp scene through a 1x1 repeating solid-alpha mask — the same
     * mask trick draw_top's fade_pic uses for window fades — so the
     * result is alpha*blurred + (1-alpha)*sharp.  Alpha 1.0 keeps the
     * plain in-place PictOpSrc frost, byte-for-byte today's behavior. */
    static Pixmap frost_pm;
    static Picture frost_mask;
    bool fading = alpha < 0.999;
    if (fading && !frost_mask) {
        XRenderPictFormat *fmt =
            XRenderFindStandardFormat(dpy, PictStandardARGB32);
        XRenderPictureAttributes ma = { .repeat = RepeatNormal };
        if (fmt)
            frost_pm = XCreatePixmap(dpy, root, 1, 1, 32);
        if (fmt && frost_pm)
            frost_mask = XRenderCreatePicture(dpy, frost_pm, fmt,
                                               CPRepeat, &ma);
        if (!frost_mask) {
            if (frost_pm) {
                XFreePixmap(dpy, frost_pm);
                frost_pm = None;
            }
            fading = false;                   /* no mask: full frost    */
        }
    }
    if (fading && frost_mask) {
        unsigned short a = (unsigned short)(alpha * 65535.0);
        XRenderColor m = { 0, 0, 0, a };
        XRenderFillRectangle(dpy, PictOpSrc, frost_mask, &m, 0, 0, 1, 1);
    }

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
        if (fading && frost_mask && i == passes - 1)
            XRenderComposite(dpy, PictOpOver, tmp, frost_mask, root_pic,
                             0, 0, 0, 0, x, y, (unsigned)w, (unsigned)h);
        else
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

bool compositor_needs_paint(void)
{
    if (tree_dirty || damage_n > 0 || damage_full || ghosts || warps)
        return true;
    if (taskbar_animating() || popover_is_open())
        return true;      /* the dock slide / popover glide: keep
                            repainting at the frame rate even while the
                            XMoveWindow round trip is still in flight */
    for (Top *t = tops; t; t = t->next) {
        if (!t->mapped || t->no_pic)
            continue;
        if (t->alpha != t->target || !t->pop_done || t->layout_animating ||
                t->move_pic || t->x != t->dx || t->y != t->dy ||
                t->wd != t->dw || t->ht != t->dh)
            return true;
    }
    return false;
}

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
 * compositor_warp_mode() — which direction <frame>'s genie runs
 * (WARP_MINIMIZE / WARP_RESTORE), or -1 when it has none.  Lets the
 * WM tell a still-funneling minimize from a finishing restore.
 */
int compositor_warp_mode(Window frame)
{
    Warp *w = warp_find(frame);
    return w ? w->mode : -1;
}

/*
 * compositor_warp_cancel() — drop <frame>'s animation silently (used
 * when the window unmanages or switches workspaces: nobody is left to
 * receive the completion).  The strips the genie painted last frame
 * and the window's own rectangle are marked damaged so the next paint
 * clears them — without it, a warp canceled in flight (e.g. the user
 * undoing a minimize mid-genie) leaves frozen strips on screen.
 */
void compositor_warp_cancel(Window frame)
{
    Warp **pp = &warps;
    while (*pp) {
        if ((*pp)->frame == frame) {
            Warp *dead = *pp;
            /* damage what this genie was painting before it goes */
            if (dead->px0 < dead->px1)
                damage_add(dead->px0, dead->py0,
                           dead->px1 - dead->px0,
                           dead->py1 - dead->py0);
            else
                damage_add(dead->fx - 4, dead->fy - 4,
                           dead->fw + 8, dead->fh + 8);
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
 * top_is_panel() — is this tracked toplevel the top panel bar?
 * The panel is a full-width strip pinned to the very top of the
 * screen; it is the one surface that gets the special square,
 * minimal-Material shadow treatment below.
 */
static bool top_is_panel(Top *t)
{
    return t->w == g_panel_win;
}

/*
 * top_is_chrome() — is this tracked toplevel shell chrome rather than a
 * client window?  The chrome set: the top panel, the XEmbed tray host,
 * the floating dock and its preview, the menus / popovers / bubbles we
 * spawn at a bar's edge, and the launcher and Settings overlays.
 *
 * Chrome ordering rule (the compositor side of it): a client window is
 * free to overlap the bars — geometry is never clamped away from them —
 * but the bars always render above any window.  The WM keeps the X
 * stack that way for input too (wm_restack_panel()); paint order here
 * is the backstop, re-asserting the same rule visually even if some
 * stacking race on the X side slipped a frame through.
 */
static bool top_is_chrome(Top *t)
{
    return top_is_panel(t) ||
           t->w == tray_window() ||
           t->w == taskbar_window() ||
           t->w == taskbar_preview_window() ||
           t->w == launcher_window() ||
           sni_menu_is_window(t->w) || session_menu_is_window(t->w) ||
           popover_is_window(t->w) || displays_dialog_is_window(t->w) ||
           osd_is_window(t->w) || settings_is_window(t->w);
}

/*
 * want_shadow() — should this window cast a soft shadow?
 * No shadow resource or nearly transparent windows: no. Full-screen
 * covers (launcher, fully maximized clients) and windows mid-genie-warp
 * sit flush or morph, so their shadow would smear.
 *
 * The panel is the exception: it always casts its own dedicated,
 * minimal Material shadow (tight margin, low strength, square corners —
 * see top_shadow_margin()/top_shadow_create()), the way a Material app
 * bar separates from the content scrolling under it.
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
    if (popover_is_window(t->w))
        return false;   /* glass strip: shadow bleeds past its corners */
    if (top_is_panel(t))                 /* the panel: its own minimal  */
        return true;                     /* Material shadow (below)     */
    if (h <= panel_height() + 4 && y <= 2)   /* other top strips: flush */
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

    /* Blur backdrops only for translucent surfaces.  Bubbles and toasts
     * fade out through their own alpha (draw_top's fading code below),
     * so their frost is blended at the SAME alpha — otherwise a
     * fully-blurred rectangle lingers behind the vanishing toast. */
    if (blur_enabled()) {
        if (t->w == taskbar_window()) {
            int x, y, w, h;
            if (taskbar_geometry(&x, &y, &w, &h) &&
                    damage_intersects(x, y, w, h))
                blur_region(x, y, w, h, 1.0);
        } else if (t->w == launcher_window()) {
            int dx, dy, dw, dh;
            launcher_dialog_rect(&dx, &dy, &dw, &dh);
            if (damage_intersects(dx - 8, dy - 8, dw + 16, dh + 16))
                blur_region(dx - 8, dy - 8, dw + 16, dh + 16, 1.0);
        } else if (top_is_panel(t) && panel_glass_alpha() > 0) {
            /* the glass bar ([panel] alpha): frost its full-width strip,
             * always at full strength — the bar itself never fades */
            if (damage_intersects(t->x, t->y, t->wd, t->ht))
                blur_region(t->x, t->y, t->wd, t->ht, 1.0);
        } else if (popover_is_window(t->w) || osd_is_window(t->w)) {
            if (damage_intersects(t->x - 8, t->y - 8,
                                  t->wd + 16, t->ht + 16))
                blur_region(t->x - 8, t->y - 8,
                            t->wd + 16, t->ht + 16,
                            t->alpha * t->opacity);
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
        if (!t->pm) {
            /* Never name a pixmap off an unviewable window: during
             * rapid minimize/restore a paint can race the UnmapNotify,
             * and a dead pixmap id would be cached (and rejected or
             * drawn stale) forever.  Retry next frame instead. */
            XWindowAttributes vwa;
            if (!XGetWindowAttributes(dpy, t->w, &vwa) ||
                    vwa.map_state != IsViewable)
                return;                      /* not viewable yet */
            t->pm = f_name_window_pixmap(dpy, t->w);
        }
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
    if (top_is_panel(t))
        radius = 0;             /* the panel bar is never rounded */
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

static double frame_backing(const Client *c);  /* Material backing helper */

static void gl_draw_warp(const Warp *w, Top *t)
{
    int bands = w->fh < warp_bands() ? w->fh : warp_bands();
    if (bands < 1)
        return;
    Client *warp_client = wm_find_frame(t->w);
    double warp_radius = frame_backing(warp_client);
    GalaxyColor warp_surface = theme_color(PAL_PANEL);
    for (int i = 0; i < bands; i++) {
        int src_y = i * w->fh / bands;
        int src_bottom = (i + 1) * w->fh / bands;
        int src_h = src_bottom - src_y;
        double v = (src_y + src_h * 0.5) / w->fh;
        double eased = warp_band_eased(w, v);
        int dest_w = (int)lround(w->fw * (1.0 - eased) + 4.0 * eased);
        if (dest_w < 1)
            dest_w = 1;
        double cx = (w->fx + w->fw / 2.0) * (1.0 - eased) +
                    w->tx * eased;
        double top_e = warp_band_eased(w, (double)src_y / w->fh);
        double bottom_e =
            warp_band_eased(w, (double)src_bottom / w->fh);
        int dest_y = (int)lround((w->fy + src_y) * (1.0 - top_e) +
                                 w->ty * top_e);
        int dest_bottom =
            (int)lround((w->fy + src_bottom) * (1.0 - bottom_e) +
                        w->ty * bottom_e);
        /* a genie band of a framed window rides on the Material backing
         * too — its texture row can carry the client's transparent
         * margins, which must read as shell surface, not desktop */
        if (warp_radius >= 0.0)
            gl_fill_rounded(warp_surface,
                            (int)lround(cx - dest_w / 2.0), dest_y,
                            dest_w, dest_bottom - dest_y, 1.0, 0.0);
        gl_draw_textured(t->gl_texture,
                         (int)lround(cx - dest_w / 2.0), dest_y,
                         dest_w, dest_bottom - dest_y, 1.0,
                         0.0, (double)src_y / w->fh,
                         1.0, (double)src_bottom / w->fh);
    }
}

/*
 * frame_backing() — the Material surface behind one WM frame.
 *
 * A redirected client window's pixels reach its frame's offscreen
 * pixmap with Src semantics: every pixel the client leaves
 * transparent — the CSD shadow margins of Electron/GTK apps,
 * translucent windows, plain unpainted padding — ERASES the
 * frame's own surface paint there.  Drawn over the desktop, those
 * holes would let the wallpaper bleed through the decorated
 * window.  This shell owns every decoration by policy, so the
 * backing is the same Material surface frame_draw() paints and
 * the frame's exact rounded outline; the frame texture (chrome +
 * client) blends over it and every hole reads as shell surface,
 * never as desktop.  Returns the corner radius to fill with.
 */
static double frame_backing(const Client *c)
{
    return c && !c->fullscreen ? frame_client_corner_radius((Client *)c) : -1.0;
}

static void frame_backing_fill(double radius, GalaxyColor surface,
                                int x, int y, int w, int h,
                                double alpha, double scale)
{
    if (radius < 0.0 || w <= 0 || h <= 0 || alpha <= 0.0)
        return;
    gl_fill_rounded(surface, x, y, w, h, alpha, radius * scale);
}

static void gl_draw_top(Top *t)
{
    if (!t->mapped)
        return;

    int x = t->x, y = t->y, w = t->wd, h = t->ht;
    bool fullscreen = wm_find_frame(t->w) != nullptr &&
                      x == 0 && y == 0 && w == sw && h == sh;
    /*
     * i3-style fullscreen: the top panel stays visible above a
     * fullscreen window (panel.fullscreen_show, default true).  The
     * unredirect fast path below draws the window straight to the
     * display and hides the composite overlay — the overlay is what
     * carries the panel's pixels — so it is only taken when the
     * config lets fullscreen windows cover the panel completely.
     * With the panel kept, the window is composited normally and the
     * panel (higher in the X stack) paints on top of it.
     */
    bool covers_panel = !cfg_bool("panel.fullscreen_show",
                                  DEFAULT_CONFIG_PANEL_FULLSCREEN_SHOW);
    if (fullscreen && !t->unredirected && covers_panel) {
        f_unredirect_window(dpy, t->w, COMPOSITE_REDIRECT_MANUAL);
        t->unredirected = true;
        gl_set_overlay_visible(false);
        return;
    }
    if (t->unredirected && (!fullscreen || !covers_panel)) {
        f_redirect_window(dpy, t->w, COMPOSITE_REDIRECT_MANUAL);
        t->unredirected = false;
        gl_set_overlay_visible(true);
        top_release_buffers(t);
        damage_full = true;
        return;
    }
    if (t->unredirected)
        return;
    /* A texture that could not be bound this frame (the pixmap naming
     * raced an unmap, or a transient GLX failure) must be retried —
     * without new damage the compositor would stop painting and leave
     * the window invisible until something else happened to damage
     * the screen.  Damage its rectangle so the next frame tries again
     * (gl_top_texture drops the dead pixmap, so the retry names a
     * fresh one).  no_pic means the window is genuinely unfetchable;
     * not retrying then avoids a pointless paint loop. */
    if (!t->no_pic && !gl_top_texture(t)) {
        if (!t->no_pic)
            damage_add(t->x - 4, t->y - 4, t->wd + 8, t->ht + 8);
        return;
    }
    if (t->ghost && !t->gl_texture && !gl_top_texture(t))
        return;

    if (t->ghost) {
        if (t->ghost_t0 < 0.0) {
            t->ghost_t0 = scene_time;
            t->ghost_a0 = t->alpha;
        }
        double duration = fade_seconds();
        double raw = duration > 0.0
            ? (scene_time - t->ghost_t0) / duration : 1.0;
        if (raw >= 1.0) {
            t->mapped = false;
            t->ghost = false;
            top_release_buffers(t);
            return;
        }
        t->alpha = t->ghost_a0 * (1.0 - anim_in_out_cubic(raw));
        double shrink = 1.0 - 0.04 * anim_out_cubic(raw);
        w = (int)lround(w * shrink);
        h = (int)lround(h * shrink);
        x = t->gx + (t->wd - w) / 2;
        y = t->gy + (t->ht - h) / 2;
        double alpha = t->alpha * (t->ghost_from_gl ? t->opacity : 1.0);
        if (t->frame_backing) {
            /* a fading frame fades its Material backing with it.  The
             * ghost_radius latches 0 for pixmap-source ghosts; those
             * need the square fill their texture is clipped to. */
            double br = t->ghost_radius > 0 ? t->ghost_radius : 0.0;
            frame_backing_fill(br, theme_color(PAL_PANEL),
                               x, y, w, h, alpha, shrink);
        }
        gl_draw_top_texture(t, t->gl_texture, x, y, w, h,
                            alpha, t->ghost_radius * shrink);
        return;
    }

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
        }
    }
    t->alpha += (t->target - t->alpha) * fade_step;
    if (fabs(t->target - t->alpha) < 0.02)
        t->alpha = t->target;
    double pop = top_pop_scale(t);
    int pop_w = (int)lround(w * pop);
    int pop_h = (int)lround(h * pop);
    x += (w - pop_w) / 2;
    y += (h - pop_h) / 2;
    t->dx = x;
    t->dy = y;
    t->dw = pop_w;
    t->dh = pop_h;
    Warp *warp = warp_find(t->w);
    if (warp) {
        warp->fx = x;
        warp->fy = y;
        warp->fw = w;
        warp->fh = h;
        gl_draw_warp(warp, t);
        return;
    }
    if (want_shadow(t, x, y, w, h) && top_shadow_create(t, w, h)) {
        int margin = top_shadow_margin(t);
        if (!t->shadow_glx_pix)
            gl_texture_from_pixmap(t->shadow_pm, true, &t->shadow_glx_pix,
                                   &t->shadow_gl_texture);
        gl_draw_textured(t->shadow_gl_texture, x - margin, y - margin,
                         w + 2 * margin, h + 2 * margin, 1.0,
                         0.0, 0.0, 1.0, 1.0);
    }
    double alpha = t->alpha * t->opacity;
    if (blur_enabled() && t->gl_has_alpha && alpha > 0.01) {
        if (t->w == taskbar_window()) {
            gl_blur_region(t, x, y, w, h, taskbar_corner_radius());
        } else if (t->w == launcher_window()) {
            int lx, ly, lw, lh;
            launcher_dialog_rect(&lx, &ly, &lw, &lh);
            gl_blur_region(t, lx, ly, lw, lh, 16.0);
        } else if (top_is_panel(t) && panel_glass_alpha() > 0) {
            /* the glass bar ([panel] alpha): frost its full-width strip
             * with square corners — the bar is never rounded, and its
             * own fade stays 1.0 so the frost never fades */
            gl_blur_region(t, x, y, w, h, 0.0);
        } else if (popover_is_window(t->w) || osd_is_window(t->w)) {
            gl_blur_region(t, x, y, w, h, 12.0);
        }
    }
    Client *framed_client = wm_find_frame(t->w);
    /* Only WM-framed clients have a compositor-owned radius. Unframed
     * popups must provide their own alpha corners; RGB pixels do not
     * contain enough information to infer a CSS border radius. */
    int radius = framed_client ? frame_client_corner_radius(framed_client) : 0;
    if (top_is_panel(t))
        radius = 0;             /* the panel bar is never rounded */
    /* Shell-owned surfaces — the tray/session menus, the OSD bubbles
     * and toasts, the popover strip — draw their own rounded frames
     * with alpha (gdraw_round_rect).  They are not wm clients, so
     * wm_find_frame() returns NULL and the generic path would clip
     * them with the *client* radius (16): tighter than the 12px shape
     * they draw, it eats the outer half of their 2px border stroke
     * in the corners — the border reads 2px on the sides and ~1px,
     * "erased", at the arcs.  Their own alpha already rounds the
     * corners; skip the double clipping entirely. */
    if (sni_menu_is_window(t->w) || session_menu_is_window(t->w) ||
            osd_is_window(t->w) || popover_is_window(t->w))
        radius = 0;
    GLuint texture = t->move_gl_texture
        ? t->move_gl_texture : t->gl_texture;
    if (framed_client) {
        t->frame_backing = true;    /* latch for the closing ghost */
        /* compositor-side Material backing — see frame_backing().  The
         * backing follows the same animated rect, pop scale, fade alpha
         * and corner radius as the texture draw right below. */
        frame_backing_fill(frame_backing(framed_client),
                           theme_color(PAL_PANEL),
                           x, y, pop_w, pop_h, alpha, pop);
    }
    gl_draw_top_texture(t, texture, x, y, pop_w, pop_h,
                        alpha, radius * pop);
    if (alpha > 0.01)
        t->drawn_no = frame_no;
}

static void gl_compositor_paint(double t)
{
    scene_time = t;
    static double previous;
    double elapsed = previous > 0.0 ? t - previous :
        (double)compositor_frame_interval_us() / 1000000.0;
    previous = t;
    double fs = fade_seconds();
    fade_step = 1.0 - pow(FADE_REMAINDER, elapsed / (fs < 0.05 ? 0.05 : fs));

    Window *children;
    unsigned n;
    if (!tree_query(&children, &n))
        return;
    gl_update_overlay_visibility();
    warp_advance(t);

    for (unsigned i = 0; i < n; i++) {
        Top *top = top_get(children[i]);
        top->seen = true;
        top->order = i;
        bool moving = top->x != top->dx || top->y != top->dy ||
                      top->wd != top->dw || top->ht != top->dh;
        if (moving || top->alpha != top->target || !top->pop_done ||
                top->layout_animating)
            damage_full = true;
    }

    Top **pp = &tops;
    while (*pp) {
        Top *dead;
        if ((*pp)->seen) {
            (*pp)->seen = false;
            pp = &(*pp)->next;
            continue;
        }
        dead = *pp;
        *pp = dead->next;
        top_release_buffers(dead);
        free(dead);
    }

    if (!compositor_needs_paint()) {
        dbg_skips++;
        dbg_note(t);
        return;
    }
    frame_no++;
    dbg_paints++;
    glClearColor(0.0, 0.0, 0.0, 1.0);
    glClear(GL_COLOR_BUFFER_BIT);

    Pixmap backdrop = wallpaper_pixmap();
    if (backdrop) {
        if (backdrop != wallpaper_texture_source) {
            compositor_release_wallpaper_texture();
            if (gl_texture_from_pixmap(backdrop, true, &wallpaper_glx,
                                       &wallpaper_texture))
                wallpaper_texture_source = backdrop;
        }
        gl_draw_textured(wallpaper_texture, 0, 0, sw, sh, 1.0,
                         0.0, 0.0, 1.0, 1.0);
    }

    Top **ghost_pp = &ghosts;
    while (*ghost_pp) {
        Top *ghost = *ghost_pp;
        gl_draw_top(ghost);
        if (!ghost->ghost) {
            *ghost_pp = ghost->next;
            free(ghost);
        } else {
            ghost_pp = &ghost->next;
        }
    }
    /* Chrome ordering rule: client windows first, then the shell's own
     * surfaces (panel, tray host, dock, menus, popovers, bubbles) on
     * top — even when a window overlaps the bars, the bars win. */
    for (unsigned i = 0; i < n; i++) {
        Top *tp = top_get(children[i]);
        if (!top_is_chrome(tp))
            gl_draw_top(tp);
    }
    for (unsigned i = 0; i < n; i++) {
        Top *tp = top_get(children[i]);
        if (top_is_chrome(tp))
            gl_draw_top(tp);
    }

    gl_debug_check("frame");
    glXSwapBuffers(dpy, gl_window);
    compositor_note_frame(t);
    damage_forget_regions();
    damage_reset();
    dbg_note(t);
}

/*
 * compositor_paint() — one scene repaint (called from main.c at the
 * frame rate).
 *
 * Damage-aware: everything that changed since the last painted frame is
 * collected first (window content via XDamage, window geometry and
 * animations here).
 * Nothing changed — the common idle case — skips drawing and the
 * screen copy entirely.  Otherwise the scene is repainted with the
 * destination clipped to the damaged rectangles, and only those are
 * copied to the visible root window.  A full repaint still happens when
 * the damage covers the screen (or XDamage is unavailable).
 *
 * Order: the static wallpaper first (bottom of the scene), then
 * every current toplevel in stacking order (bottom-to-top, each
 * preceded by the closing snapshots (ghosts) that used to occupy its
 * stacking slot).  Tops that did not appear in the tree this frame are
 * forgotten — they left the root.  The frame is flushed without a round
 * trip, keeping the animation loop from blocking on the X server.
 */
void compositor_paint(double t)
{
    if (!g_composite)
        return;
    if (gl_ready) {
        gl_compositor_paint(t);
        return;
    }
    if (!root_pic || !screen_pic)
        return;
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
    unsigned long long T1 = T0;   /* wallpaper is fully static */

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
    wallpaper_paint(root_pic);               /* static galaxy backdrop   */
    unsigned long long T2 = dbg_us();

    /* Chrome ordering rule: client windows first (bottom-to-top among
     * themselves), then the shell's own surfaces — panel, tray host,
     * dock, menus, popovers, bubbles — on top, whatever the X stack
     * says.  A window may overlap the bars; the bars still win.
     * ghost_paint(i) fires exactly once per tree index across the two
     * passes (the first pass consumes window slots, the second chrome
     * slots), so closing snapshots never double-draw. */
    for (unsigned i = 0; i < n; i++) {      /* bottom → top: the windows */
        Top *tp = top_get(children[i]);
        if (top_is_chrome(tp))
            continue;
        ghost_paint(i);                     /* what closed at this slot */
        tp->seen = false;                   /* was set by the pass above */
        draw_top(tp);
    }
    for (unsigned i = 0; i < n; i++) {      /* then the chrome, on top  */
        Top *tp = top_get(children[i]);
        if (!top_is_chrome(tp))
            continue;
        ghost_paint(i);                     /* its closing ghosts too   */
        tp->seen = false;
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
    compositor_note_frame(t);
    XFlush(dpy);
    damage_reset();
}