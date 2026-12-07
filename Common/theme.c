/*
 * theme.c — the galaxy drawing engine (Common/): fonts, palette and the
 * XRender/Xft primitives used by every shell module.
 *
 * All drawing goes through the win_* helpers so that everything
 * degrades to opaque rendering automatically when no compositor (hence
 * no visible alpha channel) is available.  Xft text goes through the
 * per-window XftDraw cache; XRender shapes go through the per-window
 * Picture cache — both are keyed by window id and evicted oldest-first.
 */
#include "galaxy/galaxy.h"

/* ------------------------------------------------------------------ */
/* Palette: Material Design tonal scheme                                */
/* ------------------------------------------------------------------ */

/*
 * palette — the shell's color roles, in Material Design terms:
 *
 *   PAL_CYAN   primary                PAL_TEXT      onSurface
 *   PAL_VIOLET secondary              PAL_TEXT_DIM  onSurfaceVariant
 *   PAL_PINK   tertiary                PAL_FRAME    outlineVariant
 *   PAL_BG     background              PAL_FRAME_BG surfaceContainerHigh
 *   PAL_PANEL  surfaceContainer        PAL_DANGER    error
 *
 * Values are generated at runtime by material_palette() from the
 * configured accent color and dark/light scheme (galaxy.conf
 * [theme] accent = / dark =), so the whole shell restyles from one
 * key.  Always fetch through pal()/pal_alpha(), which premultiply.
 */
static XRenderColor palette[PAL_COUNT];

/*
 * hsl_raw() — straight (non-premultiplied) HSL color.  The public
 * hsl_color() is the premultiplied variant used for launcher tiles.
 */
static XRenderColor hsl_raw(double h, double s, double l)
{
    double hp = fmod(fmod(h, 360.0) + 360.0, 360.0) / 60.0;  /* h into 0..6 */
    double c = (1.0 - fabs(2.0 * l - 1.0)) * s;              /* chroma     */
    double x = c * (1.0 - fabs(fmod(hp, 2.0) - 1.0));        /* ramp       */
    double r = 0, g = 0, b = 0;
    if      (hp < 1) { r = c; g = x; }                        /* 0-60   */
    else if (hp < 2) { r = x; g = c; }                        /* 60-120 */
    else if (hp < 3) { g = c; b = x; }
    else if (hp < 4) { g = x; b = c; }
    else if (hp < 5) { r = x; b = c; }
    else             { r = c; b = x; }                        /* 300-360 */
    double m = l - c / 2.0;                                   /* lift to l */
    return (XRenderColor){
        (unsigned short)((r + m) * 0xffff),
        (unsigned short)((g + m) * 0xffff),
        (unsigned short)((b + m) * 0xffff),
        0xffff,
    };
}

/*
 * material_palette() — build the whole palette from the configured
 * accent color, Material-You style: every role is a tone of the accent
 * hue (secondary/tertiary are slight hue rotations), with surface and
 * text tones swapped between the dark and light schemes.  Called by
 * theme_init() before anything draws.
 */
static void material_palette(void)
{
    /* the source color: [theme] accent = #rrggbb */
    unsigned long accent = cfg_hex("theme.accent", 0x7b4dffUL);
    bool dark = cfg_bool("theme.dark", true);

    /* accent → HSL; keep the hue, normalize saturation into the
     * range where tonal generation looks Material rather than neon */
    XRenderColor ac = rc8((int)((accent >> 16) & 0xff),
                         (int)((accent >> 8) & 0xff),
                         (int)(accent & 0xff), 255);
    double rr = ac.red / 65535.0, gg = ac.green / 65535.0, bb = ac.blue / 65535.0;
    double mx = fmax(rr, fmax(gg, bb)), mn = fmin(rr, fmin(gg, bb));
    double hue = 0.0, sat = 0.0, lig = (mx + mn) / 2.0;
    (void)lig;
    if (mx != mn) {
        double d = mx - mn;
        sat = lig > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
        if (mx == rr)      hue = 60.0 * fmod((gg - bb) / d, 6.0);
        else if (mx == gg) hue = 60.0 * ((bb - rr) / d + 2.0);
        else               hue = 60.0 * ((rr - gg) / d + 4.0);
        if (hue < 0) hue += 360.0;
    }
    if (sat < 0.30) sat = 0.30;             /* too gray → still an accent */
    if (sat > 0.95) sat = 0.95;

    double sec_h = fmod(hue + 18.0, 360.0);  /* secondary hue rotation   */
    double ter_h = fmod(hue + 328.0, 360.0); /* tertiary (≈ hue − 32°)    */

    /* surfaces and text: tones flip between the two schemes */
    palette[PAL_BG]        = hsl_raw(hue, 0.18, dark ? 0.060 : 0.965);
    palette[PAL_PANEL]     = hsl_raw(hue, 0.20, dark ? 0.105 : 0.955);
    palette[PAL_FRAME_BG]  = hsl_raw(hue, 0.20, dark ? 0.130 : 0.925);
    palette[PAL_TEXT]      = hsl_raw(hue, 0.10, dark ? 0.920 : 0.130);
    palette[PAL_TEXT_DIM]  = hsl_raw(hue, 0.10, dark ? 0.680 : 0.420);
    palette[PAL_FRAME]     = hsl_raw(hue, 0.14, dark ? 0.300 : 0.620);

    /* accent tones: the dark scheme uses light tones and vice versa */
    palette[PAL_CYAN]      = hsl_raw(hue, sat,         dark ? 0.78 : 0.42);
    palette[PAL_VIOLET]    = hsl_raw(sec_h, sat * 0.8, dark ? 0.72 : 0.42);
    palette[PAL_PINK]      = hsl_raw(ter_h, sat * 0.75, dark ? 0.74 : 0.46);
    palette[PAL_TEAL]      = hsl_raw(fmod(hue + 40.0, 360.0), 0.50,
                                     dark ? 0.45 : 0.35);
    palette[PAL_PRIMARY_CONTAINER] = hsl_raw(hue, sat * 0.85,
                                             dark ? 0.32 : 0.89);
    palette[PAL_ON_PRIMARY] = hsl_raw(hue, 0.15, dark ? 0.98 : 0.13);

    /* error tones per the Material dark/light schemes */
    palette[PAL_DANGER]    = dark
        ? (XRenderColor){ 0xf2f2, 0xb8b8, 0xb5b5, 0xffff }   /* #F2B8B5 */
        : (XRenderColor){ 0xb3b3, 0x2626, 0x1e1e, 0xffff };  /* #B3261E */
}

/*
 * premul() — premultiply a straight-alpha color by its own alpha.
 * XRender stores colors premultiplied (channels ≤ alpha), so every
 * translucent color must pass through this before being rendered.
 */
static XRenderColor premul(XRenderColor c)
{
    if (c.alpha >= 0xffff)
        return c;                             /* opaque: nothing to do */
    return (XRenderColor){
        (unsigned short)((c.red   * c.alpha + 0x7fff) / 0xffff),
        (unsigned short)((c.green * c.alpha + 0x7fff) / 0xffff),
        (unsigned short)((c.blue  * c.alpha + 0x7fff) / 0xffff),
        c.alpha,
    };
}

/*
 * pal() — fetch a palette color, premultiplied and ready to render.
 */
XRenderColor pal(PalId id)
{
    return premul(palette[id]);
}

/*
 * pal_alpha() — fetch a palette color with a custom 8-bit alpha
 * (premultiplied).  This is how every glass surface derives its
 * translucency from the theme, e.g. pal_alpha(PAL_FRAME_BG, 0xd0).
 */
XRenderColor pal_alpha(PalId id, int a)
{
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    XRenderColor c = palette[id];            /* straight channels */
    return (XRenderColor){
        (unsigned short)((c.red   * a + 127) / 255),
        (unsigned short)((c.green * a + 127) / 255),
        (unsigned short)((c.blue  * a + 127) / 255),
        (unsigned short)(a * 257),
    };
}

/*
 * pal_name() — CSS-style "#rrggbb" of a palette entry; used for docs
 * and debugging output, never for drawing.  The palette is generated
 * at runtime, so the strings are computed on the fly.
 */
const char *pal_name(PalId id)
{
    static char names[PAL_COUNT][8];         /* one buffer per role */
    if (id < 0 || id >= PAL_COUNT)
        return "#000000";
    XRenderColor c = palette[id];
    snprintf(names[id], 8, "#%02x%02x%02x",
             c.red >> 8, c.green >> 8, c.blue >> 8);
    return names[id];
}

/* ------------------------------------------------------------------ */
/* Fonts                                                               */
/* ------------------------------------------------------------------ */

/* fonts — one open Xft font per GalaxyFont id (galaxy.h). */
static XftFont *fonts[FONT_COUNT];

/* font_pats — fontconfig patterns for each GalaxyFont id, built at
 * startup from the configured family and base size (galaxy.conf
 * [fonts] family = / mono_family = / size =). */
static char font_pats[FONT_COUNT][96];

/*
 * build_font_patterns() — derive every font pattern from the config:
 * one family + one base size, with a Material-style type ramp (the
 * query line and the OSD pill step up, footnotes step down, the clock
 * uses the mono family).
 */
static void build_font_patterns(void)
{
    const char *fam = cfg_str("fonts.family", "DejaVu Sans");
    const char *mono = cfg_str("fonts.mono_family", "DejaVu Sans Mono");
    int sz = cfg_int("fonts.size", 10, 8, 24);   /* base size */

    snprintf(font_pats[FONT_PANEL_BOLD],  96, "%s:weight=bold:size=%d", fam, sz);
    snprintf(font_pats[FONT_PANEL],       96, "%s:size=%d", fam, sz);
    snprintf(font_pats[FONT_CLOCK],       96, "%s:weight=bold:size=%d", mono, sz + 1);
    snprintf(font_pats[FONT_TITLE],       96, "%s:weight=bold:size=%d", fam, sz + 1);
    snprintf(font_pats[FONT_LAUNCH_QUERY],96, "%s:weight=bold:size=%d", fam, sz + 5);
    snprintf(font_pats[FONT_LAUNCH],      96, "%s:size=%d", fam, sz + 1);
    snprintf(font_pats[FONT_LAUNCH_BOLD], 96, "%s:weight=bold:size=%d", fam, sz + 1);
    snprintf(font_pats[FONT_LAUNCH_TINY], 96, "%s:size=%d", fam, sz - 1);
    snprintf(font_pats[FONT_OSD_TITLE],   96, "%s:weight=bold:size=%d", fam, sz + 1);
    snprintf(font_pats[FONT_OSD_BODY],    96, "%s:size=%d", fam, sz);
    snprintf(font_pats[FONT_OSD_BIG],     96, "%s:weight=bold:size=%d", fam, sz + 10);
}

/*
 * theme_init() — build the Material palette from the config and open
 * every font once.  Each pattern gets two fallbacks (generic DejaVu
 * Sans, then the classic fixed X font) so a missing style degrades to
 * a readable font instead of disabling all text on that surface.
 */
void theme_init(void)
{
    material_palette();                       /* palette from galaxy.conf */
    build_font_patterns();                    /* fonts from galaxy.conf  */

    for (int i = 0; i < FONT_COUNT; i++) {    /* one slot per font id */
        fonts[i] = XftFontOpenName(dpy, nscreen, font_pats[i]);
        if (!fonts[i])
            fonts[i] = XftFontOpenName(dpy, nscreen, "DejaVu Sans:size=10");
        if (!fonts[i])
            fonts[i] = XftFontOpenXlfd(dpy, nscreen, "-misc-fixed-medium-r-*--14-*-*-*-*-*-*-*");
        if (!fonts[i])
            fprintf(stderr, GALAXY_NAME ": cannot load font '%s', text disabled\n",
                    font_pats[i]);
    }
}

/*
 * font_get() — fetch an open font by id.  Callers must handle nullptr
 * (a failed load) by skipping the text draw.
 */
XftFont *font_get(enum GalaxyFont id)
{
    if (id < 0 || id >= FONT_COUNT)
        return nullptr;
    return fonts[id];
}

/*
 * text_width() — advance width of a UTF-8 string in pixels; measures
 * with Xft so it matches what draw_text() actually paints.
 */
int text_width(XftFont *f, const char *utf8)
{
    if (!f || !utf8)
        return 0;
    XGlyphInfo ext;
    XftTextExtentsUtf8(dpy, f, (const FcChar8 *)utf8, (int)strlen(utf8), &ext);
    return ext.xOff;
}

/*
 * draw_text() — draw UTF-8 text with its baseline at (x, y) on window
 * <w>, in premultiplied XRender color <c>.  Skips silently on a NULL
 * font/window/empty string so callers need no guards.
 */
void draw_text(Window w, XftFont *f, int x, int y, const char *utf8, XRenderColor c)
{
    if (!f || !utf8 || !*utf8)
        return;
    XftDraw *d = xft_for(w);                  /* cached per-window draw */
    if (!d)
        return;
    XftColor fc;
    fc.pixel = 0;                             /* pixel unused by XRender */
    fc.color = c;
    XftDrawStringUtf8(d, &fc, f, x, y, (const FcChar8 *)utf8, (int)strlen(utf8));
}

/* ------------------------------------------------------------------ */
/* Per-window XftDraw / Picture caches                                 */
/* ------------------------------------------------------------------ */

/* Cache capacity for both caches; 64 windows is far more than the shell
 * itself ever creates (panel + launcher + OSD + frames). */
#define WIN_CACHE 64

/* ft_cache — window → open XftDraw, created on first text draw. */
static struct { Window w; XftDraw *d; } ft_cache[WIN_CACHE];
static int n_ft = 0;                          /* entries in use */

/* pic_cache — window → open XRender Picture, created on first shape. */
static struct { Window w; Picture p; } pic_cache[WIN_CACHE];
static int n_pic = 0;                        /* entries in use */

/*
 * xft_for() — fetch (or lazily create) the XftDraw for window <w>.
 * The draw object binds Xft text rendering to the window's visual and
 * colormap, which is why it cannot be shared across windows.  When the
 * cache is full the oldest entry is evicted — created first, dropped
 * first keeps the hot surfaces (panel, launcher) resident.
 */
XftDraw *xft_for(Window w)
{
    /* linear scan: the cache is tiny; a hash would cost more than it
     * saves for a few dozen entries at most */
    for (int i = 0; i < n_ft; i++)
        if (ft_cache[i].w == w)
            return ft_cache[i].d;
    XWindowAttributes wa;
    if (!XGetWindowAttributes(dpy, w, &wa))
        return nullptr;
    Colormap cm = (wa.colormap && wa.colormap != None) ? wa.colormap
                                                       : DefaultColormap(dpy, nscreen);
    XftDraw *d = XftDrawCreate(dpy, w, wa.visual, cm);
    if (!d)
        return nullptr;
    if (n_ft == WIN_CACHE) {          /* evict the oldest entry */
        XftDrawDestroy(ft_cache[0].d);
        memmove(&ft_cache[0], &ft_cache[1], sizeof ft_cache - sizeof ft_cache[0]);
        n_ft--;
    }
    ft_cache[n_ft].w = w;
    ft_cache[n_ft].d = d;
    n_ft++;
    return d;
}

/*
 * xft_forget() — drop window <w> from the XftDraw cache.
 * Must be called before destroying the window, or the stale draw
 * would keep referencing a dead resource.
 */
void xft_forget(Window w)
{
    for (int i = 0; i < n_ft; i++) {
        if (ft_cache[i].w == w) {
            XftDrawDestroy(ft_cache[i].d);
            memmove(&ft_cache[i], &ft_cache[i + 1],
                    (n_ft - i - 1) * sizeof ft_cache[0]);
            n_ft--;
            return;
        }
    }
}

/*
 * win_pic() — fetch (or lazily create) the XRender Picture for window
 * <w>.  All shape drawing (win_fill/grad/rounded/diamond) goes through
 * this picture; eviction works exactly like the XftDraw cache above.
 */
Picture win_pic(Window w)
{
    for (int i = 0; i < n_pic; i++)
        if (pic_cache[i].w == w)
            return pic_cache[i].p;
    XWindowAttributes wa;
    if (!XGetWindowAttributes(dpy, w, &wa))
        return None;
    XRenderPictFormat *fmt = XRenderFindVisualFormat(dpy, wa.visual);
    if (!fmt)
        return None;
    Picture p = XRenderCreatePicture(dpy, w, fmt, 0, nullptr);
    if (n_pic == WIN_CACHE) {         /* evict the oldest entry */
        XRenderFreePicture(dpy, pic_cache[0].p);
        memmove(&pic_cache[0], &pic_cache[1], sizeof pic_cache - sizeof pic_cache[0]);
        n_pic--;
    }
    pic_cache[n_pic].w = w;
    pic_cache[n_pic].p = p;
    n_pic++;
    return p;
}

/*
 * pic_forget() — drop window <w> from the Picture cache; the counter-
 * part of xft_forget() for shapes.
 */
void pic_forget(Window w)
{
    for (int i = 0; i < n_pic; i++) {
        if (pic_cache[i].w == w) {
            XRenderFreePicture(dpy, pic_cache[i].p);
            memmove(&pic_cache[i], &pic_cache[i + 1],
                    (n_pic - i - 1) * sizeof pic_cache[0]);
            n_pic--;
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Fills, gradients, rounded rectangles                                */
/* ------------------------------------------------------------------ */

/*
 * force() — make a color renderable without a compositor.
 * With compositing (g_composite) colors pass through untouched.  On
 * the software path there is no visible alpha channel, so translucent
 * colors are made opaque and un-premultiplied — otherwise every glass
 * surface would render as a dark smear.
 */
static XRenderColor force(XRenderColor c)
{
    if (g_composite)
        return c;
    if (c.alpha == 0)
        return (XRenderColor){ 0, 0, 0, 0xffff };   /* fully transparent → black */
    unsigned long r = (unsigned long)c.red   * 0xffffUL / c.alpha;
    unsigned long g = (unsigned long)c.green * 0xffffUL / c.alpha;
    unsigned long b = (unsigned long)c.blue  * 0xffffUL / c.alpha;
    return (XRenderColor){
        (unsigned short)(r > 0xffff ? 0xffff : r),
        (unsigned short)(g > 0xffff ? 0xffff : g),
        (unsigned short)(b > 0xffff ? 0xffff : b),
        0xffff,
    };
}

/*
 * win_fill() — solid rectangle, PictOpSrc (replaces every pixel).
 */
void win_fill(Window w, XRenderColor c, int x, int y, int wd, int ht)
{
    Picture p = win_pic(w);
    if (p) {
        XRenderColor cc = force(c);
        XRenderFillRectangle(dpy, PictOpSrc, p, &cc, x, y,
                             (unsigned)wd, (unsigned)ht);
    }
}

/*
 * win_fill_over() — solid rectangle, PictOpOver (source-over blend).
 * Used where the background underneath must show through.
 */
void win_fill_over(Window w, XRenderColor c, int x, int y, int wd, int ht)
{
    Picture p = win_pic(w);
    if (p) {
        XRenderColor cc = force(c);
        XRenderFillRectangle(dpy, PictOpOver, p, &cc, x, y,
                             (unsigned)wd, (unsigned)ht);
    }
}

/*
 * win_grad() — linear gradient drawn as 1-px strips.
 *
 * XRender's gradient pictures were avoided on purpose: per-strip
 * fills let us keep exact control of the (premultiplied) ramp and work
 * everywhere.  One strip per row (vertical) or column (horizontal);
 * a 1-px strip count degenerates to a plain fill.  Drawing to a parent
 * window is clipped by children, so callers keep gradients clear of
 * client areas.
 */
void win_grad(Window w, int x, int y, int wd, int ht,
              XRenderColor c0, XRenderColor c1, bool horizontal)
{
    Picture p = win_pic(w);
    if (!p)
        return;
    c0 = force(c0);
    c1 = force(c1);
    int n = horizontal ? wd : ht;             /* number of strips */
    if (n <= 1) {                             /* degenerate: solid fill */
        XRenderFillRectangle(dpy, PictOpSrc, p, &c0, x, y, (unsigned)wd, (unsigned)ht);
        return;
    }
    for (int i = 0; i < n; i++) {             /* one strip per step */
        double t = (double)i / (n - 1);      /* 0..1 along the gradient */
        XRenderColor c = {                   /* lerp every channel */
            (unsigned short)(c0.red   + (c1.red   - c0.red)   * t),
            (unsigned short)(c0.green + (c1.green - c0.green) * t),
            (unsigned short)(c0.blue  + (c1.blue  - c0.blue)  * t),
            (unsigned short)(c0.alpha + (c1.alpha - c0.alpha) * t),
        };
        XRenderFillRectangle(dpy, PictOpSrc, p, &c,
                             horizontal ? x + i : x,
                             horizontal ? y : y + i,
                             horizontal ? 1u : (unsigned)wd,
                             horizontal ? (unsigned)ht : 1u);
    }
}

/*
 * tri_batch() — render a batch of triangles in one call, solid color.
 * PictOpOver, not PictOpSrc: masked Src operations overwrite everything
 * outside the mask with the op's neutral element (transparent black),
 * erasing the window.  For opaque colors Over is identical inside the
 * mask and leaves dst untouched outside it.
 */
static void tri_batch(Picture dst, XRenderColor c, XTriangle *tris, int n)
{
    Picture src = XRenderCreateSolidFill(dpy, &c);
    XRenderPictFormat *fmt = XRenderFindStandardFormat(dpy, PictStandardARGB32);
    XRenderCompositeTriangles(dpy, PictOpOver, src, dst, fmt, 0, 0, tris, n);
    XRenderFreePicture(dpy, src);
}

/*
 * px() — pack pixel coordinates into the fixed-point type XRender
 * triangles want.
 */
static XPointFixed px(double x, double y)
{
    return (XPointFixed){ XDoubleToFixed(x), XDoubleToFixed(y) };
}

/*
 * rounded_shape() — filled rounded rectangle, no border.
 *
 * Strategy: a vertical band plus a horizontal band (covering the whole
 * rect except the four corner squares), then each corner is filled
 * with a fan of SEG triangles approximating a quarter disc.  Falls
 * back to a plain fill when the radius is too small or too large for
 * the bands to make sense.
 */
static void rounded_shape(Window w, XRenderColor c, int x, int y, int wd, int ht, int r)
{
    if (r * 2 > wd)                          /* keep the radius inside */
        r = wd / 2;
    if (r * 2 > ht)
        r = ht / 2;
    if (r < 1 || wd - 2 * r < 0 || ht - 2 * r < 0) {
        win_fill(w, c, x, y, wd, ht);         /* too small: plain fill */
        return;
    }
    c = force(c);
    Picture p = win_pic(w);
    if (!p)
        return;

    if (wd - 2 * r > 0)
        win_fill(w, c, x + r, y, wd - 2 * r, ht);   /* vertical band   */
    if (ht - 2 * r > 0)
        win_fill(w, c, x, y + r, wd, ht - 2 * r);   /* horizontal band */

    enum { SEG = 32 };                       /* smoother quarter-disc edges */
    XTriangle tris[4 * SEG];
    int n = 0;
    const double corners[4][4] = {
        /* { cx, cy, start_angle_deg, dir }   quarter discs */
        { x + r,         y + r,          180.0,  1.0 },  /* top-left     */
        { x + wd - r,    y + r,          270.0,  1.0 },  /* top-right     */
        { x + wd - r,    y + ht - r,       0.0,  1.0 },  /* bottom-right  */
        { x + r,         y + ht - r,      90.0,  1.0 },  /* bottom-left   */
    };
    for (int k = 0; k < 4; k++) {            /* walk the four corners */
        double cx = corners[k][0], cy = corners[k][1], a0 = corners[k][2];
        for (int i = 0; i < SEG; i++) {      /* fan triangles */
            double a1 = (a0 + (double)i * 90.0 / SEG)       * M_PI / 180.0;
            double a2 = (a0 + (double)(i + 1) * 90.0 / SEG) * M_PI / 180.0;
            tris[n].p1 = px(cx, cy);                          /* the center */
            tris[n].p2 = px(cx + r * cos(a1), cy + r * sin(a1));
            tris[n].p3 = px(cx + r * cos(a2), cy + r * sin(a2));
            n++;
        }
    }
    tri_batch(p, c, tris, n);
}

/*
 * win_rounded() — filled rounded rectangle with an optional 1-px border
 * ring.  A border is drawn simply by rendering the ring shape first
 * and the inset fill shape on top (radius shrunk by the 1-px inset).
 * border.alpha == 0 skips the ring entirely.
 */
void win_rounded(Window w, XRenderColor fill, XRenderColor border,
                 int x, int y, int wd, int ht, int r)
{
    if (wd < 2 || ht < 2)
        return;
    if (border.alpha) {
        rounded_shape(w, border, x, y, wd, ht, r);
        int ir = (r > 1) ? r - 1 : 0;
        rounded_shape(w, fill, x + 1, y + 1, wd - 2, ht - 2, ir);
    } else {
        rounded_shape(w, fill, x, y, wd, ht, r);
    }
}

/*
 * win_diamond() — four-pointed star glyph centered at (cx, cy): four
 * triangles from the center to the points (cx±r, cy) / (cx, cy±r).
 * The shell's star motif for logos, tray dots and title-bar glyphs.
 */
void win_diamond(Window w, int cx, int cy, int r, XRenderColor c)
{
    Picture p = win_pic(w);
    if (!p || r < 1)
        return;
    c = force(c);
    XTriangle fan[4];
    fan[0].p1 = px(cx, cy);         fan[0].p2 = px(cx - r, cy);     fan[0].p3 = px(cx, cy - r);
    fan[1].p1 = px(cx, cy - r);     fan[1].p2 = px(cx + r, cy);     fan[1].p3 = px(cx, cy);
    fan[2].p1 = px(cx, cy);         fan[2].p2 = px(cx + r, cy);     fan[2].p3 = px(cx, cy + r);
    fan[3].p1 = px(cx, cy + r);     fan[3].p2 = px(cx - r, cy);     fan[3].p3 = px(cx, cy);
    tri_batch(p, c, fan, 4);
}

/*
 * hsl_color() — convert HSL (h in degrees, s/l in 0..1) to a
 * premultiplied XRenderColor; the launcher's letter tiles use it to
 * hue-rotate through the aurora.  Standard fast HSL→RGB with the
 * sector-wise chroma ramp.
 */
XRenderColor hsl_color(double h, double s, double l, int a)
{
    double hp = fmod(fmod(h, 360.0) + 360.0, 360.0) / 60.0;  /* h into 0..6 */
    double c = (1.0 - fabs(2.0 * l - 1.0)) * s;              /* chroma     */
    double x = c * (1.0 - fabs(fmod(hp, 2.0) - 1.0));        /* ramp       */
    double r = 0, g = 0, b = 0;
    if      (hp < 1) { r = c; g = x; }                        /* 0-60   */
    else if (hp < 2) { r = x; g = c; }                        /* 60-120 */
    else if (hp < 3) { g = c; b = x; }                        /* ...    */
    else if (hp < 4) { g = x; b = c; }
    else if (hp < 5) { r = x; b = c; }
    else             { r = c; b = x; }                        /* 300-360 */
    double m = l - c / 2.0;                                   /* lift to l */
    return rc8((int)((r + m) * 255.0), (int)((g + m) * 255.0),
               (int)((b + m) * 255.0), a);
}
