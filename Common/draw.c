/*
 * draw.c — the Cairo canvas layer for panel surfaces (Common/).
 *
 * Owns one persistent off-screen ARGB32 image surface (the double
 * buffer) + cairo_t per shell-owned surface window, the Pango
 * font set and the theme color bridge.  Primitives draw into the
 * buffer; gdraw_flush() hands it to the wlroots backend, which copies
 * it into the surface's scene canvas (the wl_shm-buffer plan of
 * Docs/BACKEND.md section 1).  Because the buffer persists, a repaint
 * clipped to a dirty rectangle leaves everything outside the clip
 * exactly as the previous frame painted it.
 *
 * The whole shell's panel painting goes through here — Panel/,
 * Applets/, the overflow popover, the session menu and the internal
 * icons — so no panel-surface code calls Xrender or Xft directly
 * (`make check-cairo` verifies).
 */
#include "galaxy/draw.h"
#include "galaxy/cairo_draw.h"
#include "galaxy/wayland_internal.h"
#include <pango/pangocairo.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* Palette bridge                                                      */
/* ------------------------------------------------------------------ */

/*
 * gcolor() — build a straight-alpha color from 8-bit channels.
 */
GalaxyColor gcolor(int r, int g, int b, int a)
{
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    return (GalaxyColor){
        (double)r / 255.0, (double)g / 255.0, (double)b / 255.0,
        (double)a / 255.0,
    };
}

/*
 * pal_of() — the raw 8-bit channels of a palette role, shared by the
 * two bridge entry points.  The legacy XRender palette (Common/theme.c)
 * stays the single source of truth: pal() is opaque and premultiplied,
 * so un-premultiply by its 8-bit alpha (257 steps == 0..255).
 */
static GalaxyColor pal_of(PalId id, int a8)
{
    XRenderColor p = pal(id);                /* premultiplied, opaque */
    if (a8 < 0) a8 = 0;
    if (a8 > 255) a8 = 255;
    double a = p.alpha / 65535.0;            /* 1.0 for opaque roles   */
    if (a <= 0.0)
        return (GalaxyColor){ 0, 0, 0, (double)a8 / 255.0 };
    /* un-premultiply back to straight channels, then re-apply a8 */
    double r = p.red / 65535.0 / a;
    double g = p.green / 65535.0 / a;
    double b = p.blue / 65535.0 / a;
    /* clamp the tiny rounding overshoots premultiplication can cause */
    if (r > 1.0) r = 1.0;
    if (g > 1.0) g = 1.0;
    if (b > 1.0) b = 1.0;
    return (GalaxyColor){ r, g, b, (double)a8 / 255.0 };
}

GalaxyColor theme_color(PalId id)
{
    return pal_of(id, 255);
}

GalaxyColor theme_color_alpha(PalId id, int a8)
{
    return pal_of(id, a8);
}

GalaxyColor theme_icon_fallback(unsigned index)
{
    /* the COOL accent family only (blue, cyan, purple): the warm slots
     * (amber) and the semantic red are reserved for state, not for
     * decorative letter tiles — a mixed warm/cool dock read as
     * leftover palette in review.  Matches pal_icon_fallback(). */
    static const PalId roles[] = {
        PAL_PRIMARY, PAL_AQUA, PAL_SECONDARY,
    };
    return theme_color(roles[index % (sizeof roles / sizeof roles[0])]);
}

/* ------------------------------------------------------------------ */
/* Fonts (PangoCairo)                                                  */
/* ------------------------------------------------------------------ */

struct GFont {
    PangoFontDescription *desc;    /* family + weight + size       */
    PangoLayout *layout;            /* reused measurement/draw surface */
    int ascent, height;             /* pixel metrics                 */
};

static PangoFontMap *s_fontmap;                 /* one per process  */
static GFont s_fonts[FONT_COUNT];
static unsigned s_font_gen;                     /* config generation */
static bool s_fonts_ready;

/*
 * font_spec() — the per-id (family, bold, size) ramp.  Mirrors the
 * legacy Xft pattern table in theme.c exactly, so both text engines
 * pick the same faces while the port lands module by module.
 *
 * TYPOGRAPHY (this round's UI/UX pass, per Material 3's type scale
 * and Apple's HIG): the eleven ids map onto FIVE roles with three
 * weights, a deliberately small scale — a limited set of type styles
 * keeps the shell consistent and lets hierarchy come from weight and
 * emphasis, not from a forest of sizes:
 *
 *   role (M3 name)        ids                         recipe
 *   label                 PANEL/PANEL_BOLD, LAUNCH_    body size ±1
 *                         TINY, OSD_BODY
 *   title (bold)          CLOCK, TITLE, LAUNCH(_BOLD), +1 px, bold
 *                         OSD_TITLE
 *   headline (query)      LAUNCH_QUERY                 +5 px, bold —
 *                                                     short, high-
 *                                                     emphasis text
 *   display              OSD_BIG                      +10 px, bold —
 *                                                     the workspace
 *                                                     switcher numeral
 *   mono emphasis         CLOCK                        the mono family
 *
 * Sizes are offsets of the ONE [fonts] size knob so the whole scale
 * rescales together (the user-facing fonts.size stays 8..24, every
 * derived size clamped at 6 pt minimum — never below the readable
 * floor).  Text colors come through the palette roles and keep WCAG
 * 2.2 AA (4.5:1) on the sheet surfaces (theme.c's TEXT/TEXT_DIM).
 */
static void font_spec(enum GalaxyFont id, const char **family,
                      bool *bold, int *size)
{
    const char *fam = cfg_str("fonts.family", DEFAULT_CONFIG_FONTS_FAMILY);
    const char *mono = cfg_str("fonts.mono_family",
                               DEFAULT_CONFIG_FONTS_MONO_FAMILY);
    int sz = cfg_int("fonts.size", DEFAULT_CONFIG_FONTS_SIZE, 8, 24);
    *bold = false;
    switch (id) {
    case FONT_PANEL_BOLD:  *family = fam;  *bold = true;  *size = sz;     break;
    case FONT_PANEL:       *family = fam;                  *size = sz;     break;
    case FONT_CLOCK:       *family = mono; *bold = true;  *size = sz + 1; break;
    case FONT_TITLE:       *family = fam;  *bold = true;  *size = sz + 1; break;
    case FONT_LAUNCH_QUERY:*family = fam;  *bold = true;  *size = sz + 5; break;
    case FONT_LAUNCH:      *family = fam;                  *size = sz + 1; break;
    case FONT_LAUNCH_BOLD: *family = fam;  *bold = true;  *size = sz + 1; break;
    case FONT_LAUNCH_TINY: *family = fam;                  *size = sz - 1; break;
    case FONT_OSD_TITLE:   *family = fam;  *bold = true;  *size = sz + 1; break;
    case FONT_OSD_BODY:    *family = fam;                  *size = sz;     break;
    case FONT_OSD_BIG:     *family = fam;  *bold = true;  *size = sz + 10; break;
    default:               *family = fam;                  *size = sz;     break;
    }
    if (*size < 6)
        *size = 6;
}

static void font_release(GFont *f)
{
    if (f->layout)
        g_object_unref(f->layout);
    if (f->desc)
        pango_font_description_free(f->desc);
    *f = (GFont){0};
}

/*
 * fonts_build() — (re)create every Pango font description + layout
 * from the live config.  Called on first use and whenever the config
 * generation changes, so the Settings GUI's live font edits re-apply
 * to the panel the same way theme_reapply() drives the legacy set.
 */
static void fonts_build(void)
{
    if (!s_fontmap) {
        s_fontmap = pango_cairo_font_map_get_default();
        if (!s_fontmap)
            return;                            /* Pango unavailable */
        /* a reference of our own, so gdraw_shutdown() can drop the
         * process-wide singleton safely (see there) */
        g_object_ref(s_fontmap);
    }
    PangoContext *ctx = pango_font_map_create_context(s_fontmap);
    if (!ctx)
        return;
    /* honor the HiDPI factor for text sizing as well */
    double scale = gdraw_scale();
    pango_cairo_context_set_resolution(ctx, 96.0 * (scale > 0.0 ? scale : 1.0));

    for (int i = 0; i < FONT_COUNT; i++) {
        font_release(&s_fonts[i]);
        const char *family;
        bool bold;
        int size;
        font_spec((enum GalaxyFont)i, &family, &bold, &size);

        GFont *f = &s_fonts[i];
        f->desc = pango_font_description_new();
        if (!f->desc)
            continue;
        pango_font_description_set_family(f->desc, family);
        pango_font_description_set_weight(
            f->desc, bold ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
        pango_font_description_set_absolute_size(
            f->desc, (double)size * PANGO_SCALE);

        f->layout = pango_layout_new(ctx);
        if (!f->layout) {
            pango_font_description_free(f->desc);
            f->desc = nullptr;
            continue;
        }
        pango_layout_set_font_description(f->layout, f->desc);

        /* pixel metrics: measure a tall reference string once */
        pango_layout_set_text(f->layout, "Ag\xE2\x80\xA6", -1);
        int w = 0, h = 0;
        pango_layout_get_pixel_size(f->layout, &w, &h);
        f->ascent = PANGO_PIXELS(pango_layout_get_baseline(f->layout));
        f->height = h > 0 ? h : size + 2;
        if (f->ascent <= 0)
            f->ascent = f->height * 3 / 4;
    }
    g_object_unref(ctx);
    s_font_gen = config_generation();
    s_fonts_ready = true;
}

GFont *gfont_get(enum GalaxyFont id)
{
    if (id < 0 || id >= FONT_COUNT)
        return nullptr;
    if (!s_fonts_ready || s_font_gen != config_generation())
        fonts_build();
    return s_fonts[id].desc ? &s_fonts[id] : nullptr;
}

int gfont_text_width(GFont *f, const char *utf8)
{
    if (!f || !f->layout || !utf8 || !*utf8)
        return 0;
    pango_layout_set_width(f->layout, -1);
    pango_layout_set_ellipsize(f->layout, PANGO_ELLIPSIZE_NONE);
    /* The layout is shared per font; drop any markup attributes a previous
     * user left behind (set_text does not clear them). */
    pango_layout_set_attributes(f->layout, nullptr);
    pango_layout_set_text(f->layout, utf8, -1);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(f->layout, &w, &h);
    return w;
}

/*
 * gfont_text_width_markup() — measure text that will be painted with
 * gdraw_text_markup (the tags weight nothing but do affect layout).
 */
int gfont_text_width_markup(GFont *f, const char *markup)
{
    if (!f || !f->layout || !markup || !*markup)
        return 0;
    pango_layout_set_width(f->layout, -1);
    pango_layout_set_ellipsize(f->layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_markup(f->layout, markup, -1);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(f->layout, &w, &h);
    pango_layout_set_attributes(f->layout, nullptr);
    pango_layout_set_text(f->layout, "", -1);    /* reset for next user */
    return w;
}

int gfont_text_markup_height(GFont *f, int max_width, const char *markup)
{
    if (!f || !f->layout || max_width < 1 || !markup || !*markup)
        return 0;
    pango_layout_set_markup(f->layout, markup, -1);
    pango_layout_set_width(f->layout, max_width * PANGO_SCALE);
    pango_layout_set_wrap(f->layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_ellipsize(f->layout, PANGO_ELLIPSIZE_NONE);
    int width = 0, height = 0;
    pango_layout_get_pixel_size(f->layout, &width, &height);
    pango_layout_set_width(f->layout, -1);
    pango_layout_set_ellipsize(f->layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_attributes(f->layout, nullptr);
    pango_layout_set_text(f->layout, "", -1);
    return height;
}

int gfont_ascent(GFont *f)
{
    return f ? f->ascent : 0;
}

int gfont_height(GFont *f)
{
    return f ? f->height : 0;
}

/* ------------------------------------------------------------------ */
/* Per-window off-screen buffers                                       */
/* ------------------------------------------------------------------ */

enum { CANVAS_CACHE = 24 };                     /* panel + popover + menus */

typedef struct {
    Window window;                  /* None = unused slot              */
    cairo_surface_t *buffer;        /* persistent ARGB32 image surface */
    cairo_t *cr;                     /* its context                     */
    int width, height;              /* buffer size in device px        */
    double scale;                   /* device scale at creation        */
    unsigned long last_used;
} Canvas;

static Canvas s_canvas[CANVAS_CACHE];
static unsigned long s_canvas_clock;
static double s_scale = 0.0;                    /* 0 = read from config  */

/*
 * gdraw_scale() — the HiDPI factor ([display] scale, 1.0..3.0).  Read
 * through a generation cache like panel_height(); gdraw_set_scale()
 * overrides (and re-creates buffers at the new factor).
 */
double gdraw_scale(void)
{
    static unsigned gen = 0;
    if (s_scale <= 0.0 || gen != config_generation()) {
        s_scale = cfg_int("display.scale", 100, 100, 300) / 100.0;
        gen = config_generation();
    }
    return s_scale;
}

void gdraw_set_scale(double scale)
{
    if (scale <= 0.0)
        scale = 1.0;
    if (scale > 3.0)
        scale = 3.0;
    if (fabs(scale - gdraw_scale()) < 0.001)
        return;
    s_scale = scale;
    for (int i = 0; i < CANVAS_CACHE; i++) {    /* buffers rebuild lazily */
        if (s_canvas[i].window) {
            cairo_destroy(s_canvas[i].cr);
            cairo_surface_destroy(s_canvas[i].buffer);
            s_canvas[i] = (Canvas){ .window = s_canvas[i].window };
        }
    }
}

/*
 * gdraw_fonts_rebuild() — drop the font set so the next text draw
 * rebuilds it from the live config (theme_reapply() drives this for a
 * live font change; the font set also rebuilds by itself when the
 * config generation moves).
 */
void gdraw_fonts_rebuild(void)
{
    for (int i = 0; i < FONT_COUNT; i++)
        font_release(&s_fonts[i]);
    s_fonts_ready = false;
}

static void canvas_clear(Canvas *c)
{
    if (c->cr)
        cairo_destroy(c->cr);
    if (c->buffer)
        cairo_surface_destroy(c->buffer);
    *c = (Canvas){0};
}

static Canvas *canvas_find(Window w)
{
    for (int i = 0; i < CANVAS_CACHE; i++)
        if (s_canvas[i].window == w)
            return &s_canvas[i];
    return nullptr;
}

/*
 * canvas_get() — fetch (or lazily create) the double buffer of <w> at
 * the window's CURRENT geometry — the backend's surface table owns
 * the geometry now (the X11 query replacement).  Creation applies the
 * HiDPI device scale; resizing keeps the content policy simple
 * (callers repaint right after a resize anyway) and just reallocates.
 */
static Canvas *canvas_get(Window w)
{
    if (w == None || !g_running)
        return nullptr;
    Canvas *c = canvas_find(w);
    if (c && c->buffer) {
        if (fabs(c->scale - gdraw_scale()) < 0.001)
            return c;
        /* display.scale changed in the config: rebuild at the new factor
         * (the window slot is kept, as gdraw_set_scale() does). */
        cairo_destroy(c->cr);
        cairo_surface_destroy(c->buffer);
        c->cr = nullptr;
        c->buffer = nullptr;
    }

    int win_w = 1, win_h = 1;
    if (!galaxy_surface_size(w, &win_w, &win_h))
        return nullptr;
    if (win_w < 1 || win_h < 1)
        return nullptr;

    if (!c) {
        Canvas *slot = &s_canvas[0];
        for (int i = 1; i < CANVAS_CACHE; i++) {
            if (!s_canvas[i].window ||
                    s_canvas[i].last_used < slot->last_used)
                slot = &s_canvas[i];
        }
        if (slot->window)
            canvas_clear(slot);
        slot->window = w;
        c = slot;
    }

    double scale = gdraw_scale();
    int pw = (int)(win_w * scale + 0.5);
    int ph = (int)(win_h * scale + 0.5);
    c->buffer = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
    if (cairo_surface_status(c->buffer) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(c->buffer);
        c->buffer = nullptr;
        c->window = None;
        return nullptr;
    }
    if (scale != 1.0)
        cairo_surface_set_device_scale(c->buffer, scale, scale);
    c->cr = cairo_create(c->buffer);
    if (cairo_status(c->cr) != CAIRO_STATUS_SUCCESS) {
        cairo_destroy(c->cr);
        cairo_surface_destroy(c->buffer);
        c->cr = nullptr;
        c->buffer = nullptr;
        c->window = None;
        return nullptr;
    }
    c->width = win_w;
    c->height = win_h;
    c->scale = scale;
    c->last_used = ++s_canvas_clock;           /* fresh: not the LRU victim */
    cairo_set_antialias(c->cr, CAIRO_ANTIALIAS_BEST);
    cairo_set_line_cap(c->cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(c->cr, CAIRO_LINE_JOIN_ROUND);
    return c;
}

void gdraw_resize(Window w, int width, int height)
{
    Canvas *c = canvas_find(w);
    if (!c || width < 1 || height < 1 ||
            (c->width == width && c->height == height && c->buffer))
        return;
    cairo_destroy(c->cr);
    cairo_surface_destroy(c->buffer);
    c->cr = nullptr;
    c->buffer = nullptr;
    c->width = width;                          /* recreated on next use */
    c->height = height;
}

void gdraw_forget(Window w)
{
    Canvas *c = canvas_find(w);
    if (c)
        canvas_clear(c);
}

void gdraw_shutdown(void)
{
    for (int i = 0; i < CANVAS_CACHE; i++)
        canvas_clear(&s_canvas[i]);
    for (int i = 0; i < FONT_COUNT; i++)
        font_release(&s_fonts[i]);
    s_fonts_ready = false;
    /* The default PangoCairo font map owns every loaded face, its
     * fontconfig patterns and the matching data — thousands of
     * allocations LeakSanitizer blames on fontconfig at exit.  Unset the
     * default (which releases Pango's own reference) and drop ours; the
     * map is then destroyed before theme_shutdown() calls FcFini().  A
     * later text draw would simply build a fresh one via fonts_build(). */
    if (s_fontmap) {
        pango_cairo_font_map_set_default(nullptr);
        g_object_unref(s_fontmap);
        s_fontmap = nullptr;
    }
}

/*
 * gdraw_flush() — hand the buffer to the wlroots backend: it is copied
 * ONCE into the surface's scene canvas (a full-frame SOURCE copy, so
 * translucent pixels keep their alpha), which is the scene buffer's
 * own memory.
 */
void gdraw_flush(Window w)
{
    Canvas *c = canvas_get(w);
    if (!c || !c->buffer)
        return;
    galaxy_surface_blit(w, c->buffer, c->scale);
    c->last_used = ++s_canvas_clock;
}

/* Clip stack — one entry per buffer, depth 4 is plenty. */
void gdraw_clip_push(Window w, int x, int y, int wd, int ht)
{
    Canvas *c = canvas_get(w);
    if (!c)
        return;
    if (wd < 1 || ht < 1)
        wd = ht = 0;
    cairo_save(c->cr);
    if (wd > 0 && ht > 0)
        cairo_rectangle(c->cr, x, y, wd, ht);
    else
        cairo_new_sub_path(c->cr);             /* empty clip: draw nothing */
    cairo_clip(c->cr);
    c->last_used = ++s_canvas_clock;
}

void gdraw_clip_pop(Window w)
{
    Canvas *c = canvas_find(w);
    if (c && c->cr)
        cairo_restore(c->cr);
}

/*
 * gdraw_clip_rects() — clip to the union of N rectangles in ONE save:
 * the entry point the bounded dirty-rectangle set (GalaxyDirty,
 * Common/dirty.c) uses to limit a repaint to the damaged pixels.  All
 * the rectangles go into ONE path first and a single cairo_clip() then
 * takes the path's fill area — the union of the rectangles, exactly
 * what a multi-region dirty set needs (the rectangles are disjoint by
 * construction).  The clip cannot be applied per rectangle:
 * cairo_clip() consumes the current path, so successive
 * rectangle+clip pairs would INTERSECT the rectangles and a dirty pass
 * over disjoint damage would end up clipping everything out.  Like
 * gdraw_clip_push(), pair with gdraw_clip_pop(); n <= 0 or
 * all-degenerate rectangles clip everything out (the same degenerate
 * contract gdraw_clip_push() has for empty rectangles).
 */
void gdraw_clip_rects(Window w, const GalaxyRect *rects, int n)
{
    Canvas *c = canvas_get(w);
    if (!c)
        return;
    cairo_save(c->cr);
    bool any = false;
    if (rects && n > 0)
        for (int i = 0; i < n; i++) {
            if (rects[i].width < 1 || rects[i].height < 1)
                continue;
            cairo_rectangle(c->cr, rects[i].x, rects[i].y,
                            rects[i].width, rects[i].height);
            any = true;
        }
    if (any)
        cairo_clip(c->cr);
    else {
        cairo_new_sub_path(c->cr);         /* empty clip: draw nothing */
        cairo_clip(c->cr);
    }
    c->last_used = ++s_canvas_clock;
}

/* ------------------------------------------------------------------ */
/* Primitives                                                           */
/* ------------------------------------------------------------------ */

/*
 * flatten() — the software-path policy: without a compositor there is
 * no visible alpha channel, so translucent colors become opaque (and
 * fully transparent ones become opaque black), exactly like the
 * legacy force() did for XRender.
 */
static GalaxyColor flatten(GalaxyColor c)
{
    if (g_composite)
        return c;
    if (c.a <= 0.0)
        return (GalaxyColor){ 0, 0, 0, 1.0 };
    return (GalaxyColor){ c.r, c.g, c.b, 1.0 };
}

void gdraw_source(cairo_t *cr, GalaxyColor c)
{
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

cairo_t *gdraw_context(Window w)
{
    Canvas *c = canvas_get(w);
    if (!c)
        return nullptr;
    c->last_used = ++s_canvas_clock;
    return c->cr;
}

void gdraw_fill(Window w, GalaxyColor c, int x, int y, int wd, int ht)
{
    if (wd < 1 || ht < 1)
        return;
    Canvas *cv = canvas_get(w);
    if (!cv)
        return;
    cairo_save(cv->cr);
    cairo_set_operator(cv->cr, CAIRO_OPERATOR_SOURCE);
    gdraw_source(cv->cr, flatten(c));
    cairo_rectangle(cv->cr, x, y, wd, ht);
    cairo_fill(cv->cr);
    cairo_restore(cv->cr);
    cv->last_used = ++s_canvas_clock;
}

void gdraw_fill_over(Window w, GalaxyColor c, int x, int y, int wd, int ht)
{
    if (wd < 1 || ht < 1)
        return;
    Canvas *cv = canvas_get(w);
    if (!cv)
        return;
    cairo_save(cv->cr);
    cairo_set_operator(cv->cr, CAIRO_OPERATOR_OVER);
    gdraw_source(cv->cr, flatten(c));
    cairo_rectangle(cv->cr, x, y, wd, ht);
    cairo_fill(cv->cr);
    cairo_restore(cv->cr);
    cv->last_used = ++s_canvas_clock;
}

void gdraw_gradient(Window w, int x, int y, int wd, int ht,
                    GalaxyColor c0, GalaxyColor c1, bool horizontal)
{
    if (wd < 1 || ht < 1)
        return;
    Canvas *c = canvas_get(w);
    if (!c)
        return;
    c0 = flatten(c0);
    c1 = flatten(c1);
    cairo_pattern_t *p = horizontal
        ? cairo_pattern_create_linear(x, 0, x + wd, 0)
        : cairo_pattern_create_linear(0, y, 0, y + ht);
    cairo_pattern_add_color_stop_rgba(p, 0.0, c0.r, c0.g, c0.b, c0.a);
    cairo_pattern_add_color_stop_rgba(p, 1.0, c1.r, c1.g, c1.b, c1.a);
    cairo_save(c->cr);
    cairo_set_operator(c->cr, CAIRO_OPERATOR_OVER);
    cairo_set_source(c->cr, p);
    cairo_rectangle(c->cr, x, y, wd, ht);
    cairo_fill(c->cr);
    cairo_restore(c->cr);
    cairo_pattern_destroy(p);
    c->last_used = ++s_canvas_clock;
}

/*
 * gdraw_round_rect() — the one shared arc-based rounded rectangle.
 * Geometry via galaxy_cairo_rounded_path (Common/cairo_draw.c) so
 * every rounded shape in the shell uses the identical path.
 */
void gdraw_round_rect(Window w, GalaxyColor fill, GalaxyColor border,
                      int x, int y, int wd, int ht, int r)
{
    if (wd < 2 || ht < 2)
        return;
    Canvas *c = canvas_get(w);
    if (!c)
        return;

    fill = flatten(fill);
    cairo_save(c->cr);
    cairo_set_operator(c->cr, CAIRO_OPERATOR_OVER);
    if (border.a > 0.0) {
        /* Fill first, then stroke the border on top.  The old way —
         * fill the outer rect with the border color and refill an
         * inset-1 copy — left a 1px *diagonal* sliver in the corners
         * (same arc center, radius - 1), which antialiasing split
         * into two ~50% pixels that vanish against the fill and the
         * compositor shadow: corners looked erased.  A stroke of the
         * same rounded path at line width 2 keeps the ring a uniform
         * 2px wide all the way around, corners included. */
        border = flatten(border);
        galaxy_cairo_rounded_path(c->cr, x + 1, y + 1, wd - 2, ht - 2,
                                  (r > 1) ? r - 1 : 0);
        gdraw_source(c->cr, fill);
        cairo_fill(c->cr);
        cairo_set_line_width(c->cr, 2.0);
        galaxy_cairo_rounded_path(c->cr, x + 1, y + 1, wd - 2, ht - 2,
                                  (r > 1) ? r - 1 : 0);
        gdraw_source(c->cr, border);
        cairo_stroke(c->cr);
    } else {
        galaxy_cairo_rounded_path(c->cr, x, y, wd, ht, r);
        gdraw_source(c->cr, fill);
        cairo_fill(c->cr);
    }
    cairo_restore(c->cr);
    c->last_used = ++s_canvas_clock;
}

/*
 * gdraw_stroke_round_rect() — outline-only rounded rectangle (the
 * inactive pill / fallback tile ring shape).
 */
void gdraw_stroke_round_rect(Window w, GalaxyColor border,
                             int x, int y, int wd, int ht, int r,
                             double line_width)
{
    if (wd < 2 || ht < 2 || line_width <= 0.0)
        return;
    Canvas *c = canvas_get(w);
    if (!c)
        return;
    cairo_save(c->cr);
    cairo_set_operator(c->cr, CAIRO_OPERATOR_OVER);
    double inset = line_width / 2.0;
    galaxy_cairo_rounded_path(c->cr, x + inset, y + inset,
                              wd - line_width, ht - line_width,
                              (r > inset) ? r - inset : 0.0);
    gdraw_source(c->cr, flatten(border));
    cairo_set_line_width(c->cr, line_width);
    cairo_stroke(c->cr);
    cairo_restore(c->cr);
    c->last_used = ++s_canvas_clock;
}

void gdraw_diamond(Window w, int cx, int cy, int r, GalaxyColor c)
{
    if (r < 1)
        return;
    Canvas *cv = canvas_get(w);
    if (!cv)
        return;
    cairo_save(cv->cr);
    cairo_set_operator(cv->cr, CAIRO_OPERATOR_OVER);
    cairo_move_to(cv->cr, cx, cy - r);
    cairo_line_to(cv->cr, cx + r, cy);
    cairo_line_to(cv->cr, cx, cy + r);
    cairo_line_to(cv->cr, cx - r, cy);
    cairo_close_path(cv->cr);
    gdraw_source(cv->cr, flatten(c));
    cairo_fill(cv->cr);
    cairo_restore(cv->cr);
    cv->last_used = ++s_canvas_clock;
}

/*
 * gdraw_polygon() — fill an arbitrary closed polygon (points given in
 * drawing order).  The powerline-style workspace segments are built
 * on it: their chevron tails and heads are ordinary hexagons.
 */
void gdraw_polygon(Window w, const GalaxyPoint *pts, int n, GalaxyColor c)
{
    if (n < 3 || !pts)
        return;
    Canvas *cv = canvas_get(w);
    if (!cv)
        return;
    cairo_save(cv->cr);
    cairo_set_operator(cv->cr, CAIRO_OPERATOR_OVER);
    cairo_move_to(cv->cr, pts[0].x, pts[0].y);
    for (int i = 1; i < n; i++)
        cairo_line_to(cv->cr, pts[i].x, pts[i].y);
    cairo_close_path(cv->cr);
    gdraw_source(cv->cr, flatten(c));
    cairo_fill(cv->cr);
    cairo_restore(cv->cr);
    cv->last_used = ++s_canvas_clock;
}

/*
 * gdraw_panel_module() — compact status-block styling: a translucent
 * raised surface (glass over the frosted backdrop when [material] blur
 * is on), a quiet outline, and a narrow accent rail on the left — the
 * macOS-Menubar-chip look the module style aims for.
 */
void gdraw_panel_module(Window w, int x, int y, int wd, int ht, PalId accent)
{
    if (wd < 8 || ht < 8)
        return;
    gdraw_round_rect(w, theme_color_alpha(PAL_FRAME_BG, 0xb0),
                     theme_color_alpha(PAL_FRAME, 0x70), x, y, wd, ht, ht / 3);
    int mark_h = ht / 2;
    if (mark_h < 4)
        mark_h = 4;
    gdraw_round_rect(w, theme_color(accent),
                     (GalaxyColor){0}, x + 4, y + (ht - mark_h) / 2,
                     2, mark_h, 1);
}

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

/*
 * text_prepare() — set the layout text (plus optional ellipsis bound)
 * on the buffer's canvas context and position it so its BASELINE sits
 * at (x, y).  One helper keeps the two text entry points identical.
 */
static void text_prepare(Window w, GFont *f, int x, int y, const char *utf8,
                         int max_w, bool allow_empty, cairo_t **cr_out,
                         PangoLayout **layout)
{
    if (!f || !f->layout || !utf8 || (!*utf8 && !allow_empty))
        return;
    Canvas *c = canvas_get(w);
    if (!c)
        return;

    PangoLayout *pl = f->layout;
    /* Shared layout: clear stale markup attributes before reusing it.
     * gdraw_text_markup applies its own right after this returns. */
    pango_layout_set_attributes(pl, nullptr);
    pango_layout_set_text(pl, allow_empty && !*utf8 ? " " : utf8, -1);
    if (max_w > 0) {
        pango_layout_set_ellipsize(pl, PANGO_ELLIPSIZE_END);
        pango_layout_set_width(pl, max_w * PANGO_SCALE);
        if (allow_empty)
            pango_layout_set_wrap(pl, PANGO_WRAP_WORD_CHAR);
    } else {
        pango_layout_set_ellipsize(pl, PANGO_ELLIPSIZE_NONE);
        pango_layout_set_width(pl, -1);
    }
    int baseline = PANGO_PIXELS(pango_layout_get_baseline(pl));
    cairo_save(c->cr);
    cairo_set_operator(c->cr, CAIRO_OPERATOR_OVER);
    cairo_move_to(c->cr, x, y - baseline);
    pango_cairo_update_layout(c->cr, pl);
    *cr_out = c->cr;
    *layout = pl;
    c->last_used = ++s_canvas_clock;
}

void gdraw_text(Window w, GFont *f, int x, int y, const char *utf8,
                GalaxyColor c)
{
    cairo_t *cr = nullptr;
    PangoLayout *pl = nullptr;
    text_prepare(w, f, x, y, utf8, 0, false, &cr, &pl);
    if (!cr)
        return;
    gdraw_source(cr, flatten(c));
    pango_cairo_show_layout(cr, pl);
    cairo_restore(cr);
}

/*
 * gdraw_text_surface() — the direct-canvas variant of gdraw_text: the
 * glyphs are painted straight onto <w>'s own scene canvas (the buffer
 * win_fill / galaxy_cairo_begin draw to) instead of the offscreen gdraw
 * double buffer, which only reaches the screen after gdraw_flush().
 * Uses the same shared PangoLayout, so metrics (text_width) and paint
 * stay identical between both entry points.
 */
void gdraw_text_surface(Window w, GFont *f, int x, int y, const char *utf8,
                        GalaxyColor c)
{
    if (!f || !f->layout || !utf8 || !*utf8 || w == None)
        return;
    cairo_t *cr = galaxy_surface_context(w);
    if (!cr)
        return;
    PangoLayout *pl = f->layout;
    pango_layout_set_attributes(pl, nullptr);
    pango_layout_set_text(pl, utf8, -1);
    pango_layout_set_ellipsize(pl, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_width(pl, -1);
    int baseline = PANGO_PIXELS(pango_layout_get_baseline(pl));
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_move_to(cr, x, y - baseline);
    pango_cairo_update_layout(cr, pl);
    gdraw_source(cr, flatten(c));
    pango_cairo_show_layout(cr, pl);
    cairo_restore(cr);
}

/*
 * gdraw_text_markup() — draw Pango markup (the notification body's
 * <b>/<i>/<u>/<a> subset after sanitization).  Same contract as
 * gdraw_text; the tags style the glyphs, the buffer layout works the
 * same.  nullptr/empty markup draws nothing.
 */
void gdraw_text_markup(Window w, GFont *f, int x, int y, int max_w,
                       const char *markup, GalaxyColor c)
{
    if (!markup || !*markup)
        return;
    cairo_t *cr = nullptr;
    PangoLayout *pl = nullptr;
    text_prepare(w, f, x, y, "", max_w, true, &cr, &pl);
    if (!cr)
        return;
    pango_layout_set_markup(pl, markup, -1);
    gdraw_source(cr, flatten(c));
    pango_cairo_show_layout(cr, pl);
    cairo_restore(cr);
}

/*
 * gdraw_clear() — erase the whole buffer (transparent), the first
 * step of every rounded-corner surface: unlike gdraw_fill with a
 * transparent color (which paints nothing), this resets the buffer.
 */
void gdraw_clear(Window w)
{
    Canvas *c = canvas_get(w);
    if (!c)
        return;
    cairo_save(c->cr);
    cairo_set_operator(c->cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(c->cr);
    cairo_restore(c->cr);
    c->last_used = ++s_canvas_clock;
}

void gdraw_text_ellipsis(Window w, GFont *f, int x, int y, int max_w,
                         const char *utf8, GalaxyColor c)
{
    cairo_t *cr = nullptr;
    PangoLayout *pl = nullptr;
    text_prepare(w, f, x, y, utf8, max_w, false, &cr, &pl);
    if (!cr)
        return;
    gdraw_source(cr, flatten(c));
    pango_cairo_show_layout(cr, pl);
    cairo_restore(cr);
}

/* ------------------------------------------------------------------ */
/* Images                                                              */
/* ------------------------------------------------------------------ */

/*
 * gdraw_blit_surface() — paint an ARGB32 image surface at (x, y),
 * scaled to fit <size> square, aspect preserved.  Used for theme
 * icons and StatusNotifierItem pixmaps.
 */
void gdraw_blit_surface(Window w, cairo_surface_t *image,
                        int x, int y, int size)
{
    if (!image || size < 1)
        return;
    Canvas *c = canvas_get(w);
    if (!c)
        return;

    int iw = cairo_image_surface_get_width(image);
    int ih = cairo_image_surface_get_height(image);
    if (iw < 1 || ih < 1)
        return;

    double fit = (double)size / (iw > ih ? iw : ih);
    double dw = iw * fit, dh = ih * fit;
    cairo_save(c->cr);
    cairo_set_operator(c->cr, CAIRO_OPERATOR_OVER);
    cairo_translate(c->cr, x + (size - dw) / 2, y + (size - dh) / 2);
    cairo_scale(c->cr, fit, fit);
    cairo_set_source_surface(c->cr, image, 0, 0);
    cairo_paint(c->cr);
    cairo_restore(c->cr);
    c->last_used = ++s_canvas_clock;
}