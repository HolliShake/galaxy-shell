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
#include "galaxy/cairo_draw.h"
#include "galaxy/draw.h"
#include <cairo.h>                    /* cairo_debug_reset_static_data    */
#include <fontconfig/fontconfig.h>   /* FcFini: release fc caches at exit */

/* ------------------------------------------------------------------ */
/* Palette: Gruvbox dark scheme                                           */
/* ------------------------------------------------------------------ */

/*
 * palette — the shell's semantic color roles:
 *
 *   PAL_PRIMARY orange                PAL_TEXT      foreground
 *   PAL_SECONDARY purple              PAL_TEXT_DIM  gray
 *   PAL_TERTIARY yellow               PAL_FRAME    outline
 *   PAL_BG     background              PAL_FRAME_BG raised surface
 *   PAL_PANEL  panel surface           PAL_DANGER    red
 *
 * The base palette is the fixed Gruvbox dark scheme; with
 * [gtk] follow_theme on, palette_apply_gtk() replaces the structural
 * roles with the active GTK theme's colors (Common/gtktheme.c) so the
 * shell-drawn surfaces match the theme the applets' own GTK windows
 * use — the whole point of "popovers respect the GTK theme".
 */
static XRenderColor palette[PAL_COUNT];

/*
 * gruvbox_rgb() — convert an opaque 24-bit RGB color to XRender form.
 */
static XRenderColor gruvbox_rgb(uint32_t hex)
{
    return rc8((int)((hex >> 16) & 0xff), (int)((hex >> 8) & 0xff),
               (int)(hex & 0xff), 255);
}

/*
 * mix_rgb() — blend two 24-bit colors; <t> = 0..255 walks a → b.
 */
static uint32_t mix_rgb(uint32_t a, uint32_t b, int t)
{
    if (t < 0) t = 0;
    if (t > 255) t = 255;
    int r = (int)((a >> 16 & 0xff) + (((b >> 16 & 0xff) - (a >> 16 & 0xff)) * t) / 255);
    int g = (int)((a >> 8 & 0xff) + (((b >> 8 & 0xff) - (a >> 8 & 0xff)) * t) / 255);
    int bl = (int)((a & 0xff) + (((b & 0xff) - (a & 0xff)) * t) / 255);
    return (uint32_t)((r & 0xff) << 16 | (g & 0xff) << 8 | (bl & 0xff));
}

/*
 * gruvbox_palette() — assign Gruvbox dark colors to the shell's
 * semantic roles: the base palette every theme mapping starts from and
 * the fallback whenever [gtk] follow_theme is off or the theme file
 * cannot be read.
 */
static void gruvbox_palette(void)
{
    palette[PAL_BG]        = gruvbox_rgb(0x282828);
    palette[PAL_PANEL]     = gruvbox_rgb(0x32302f);
    palette[PAL_FRAME_BG]  = gruvbox_rgb(0x3c3836);
    palette[PAL_TEXT]      = gruvbox_rgb(0xebdbb2);
    palette[PAL_TEXT_DIM]  = gruvbox_rgb(0xa89984);
    palette[PAL_FRAME]     = gruvbox_rgb(0x665c54);

    palette[PAL_PRIMARY]   = gruvbox_rgb(0xfe8019);
    palette[PAL_SECONDARY] = gruvbox_rgb(0xd3869b);
    palette[PAL_TERTIARY]  = gruvbox_rgb(0xfabd2f);
    palette[PAL_AQUA]      = gruvbox_rgb(0x8ec07c);
    palette[PAL_PRIMARY_CONTAINER] = gruvbox_rgb(0x504945);
    palette[PAL_ON_PRIMARY] = gruvbox_rgb(0xebdbb2);
    palette[PAL_DANGER]    = gruvbox_rgb(0xfb4934);
}

/*
 * palette_apply() — Gruvbox base, then the GTK theme's colors on the
 * roles it defines (<colors> null: Gruvbox only, the classic look).
 * A role the theme left at 0 keeps its Gruvbox slot, so a partial theme
 * degrades instead of turning the shell black.
 */
static void palette_apply(const GtkThemeColors *colors)
{
    gruvbox_palette();                        /* the base + the fallback  */

    if (!colors)
        return;
    if (colors->bg) {
        palette[PAL_BG]        = gruvbox_rgb(colors->bg);
        palette[PAL_PANEL]     = gruvbox_rgb(mix_rgb(colors->bg, colors->fg, 24));
        palette[PAL_FRAME_BG]  = gruvbox_rgb(mix_rgb(colors->bg, colors->fg, 48));
    }
    if (colors->base)
        palette[PAL_FRAME_BG]  = gruvbox_rgb(colors->base);
    if (colors->fg)
        palette[PAL_TEXT]      = gruvbox_rgb(colors->fg);
    if (colors->insensitive_fg)
        palette[PAL_TEXT_DIM]  = gruvbox_rgb(colors->insensitive_fg);
    else if (colors->fg && colors->bg)
        palette[PAL_TEXT_DIM]  = gruvbox_rgb(mix_rgb(colors->fg, colors->bg, 96));
    if (colors->borders)
        palette[PAL_FRAME]     = gruvbox_rgb(colors->borders);
    if (colors->selected_bg) {
        palette[PAL_PRIMARY]   = gruvbox_rgb(colors->selected_bg);
        palette[PAL_PRIMARY_CONTAINER] =
            gruvbox_rgb(mix_rgb(colors->selected_bg, colors->bg, 128));
    }
    if (colors->selected_fg)
        palette[PAL_ON_PRIMARY] = gruvbox_rgb(colors->selected_fg);
    /* PAL_SECONDARY / PAL_TERTIARY / PAL_AQUA / PAL_DANGER have no GTK
     * equivalents (decorative accents, the semantic red): they stay
     * Gruvbox so app tiles and warnings keep their character. */
}

/*
 * theme_palette_setup() — Gruvbox, or the active GTK theme's colors
 * when [gtk] follow_theme is on (the default): the palette the rest of
 * the shell draws from.  A theme that cannot be resolved falls back to
 * Gruvbox silently.
 */
static void theme_palette_setup(void)
{
    if (!cfg_bool("gtk.follow_theme", DEFAULT_CONFIG_GTK_FOLLOW_THEME)) {
        palette_apply(nullptr);
        return;
    }
    GtkThemeColors colors;
    const char *theme = cfg_str("gtk.theme", DEFAULT_CONFIG_GTK_THEME);
    if (!gtktheme_load(theme, &colors)) {
        palette_apply(nullptr);              /* no such theme: keep gruvbox */
        return;
    }
    palette_apply(&colors);
}

/*
 * palette_apply_gtk() — public mapping entry (galaxy.h): apply an
 * already-loaded GtkThemeColors onto the live palette.
 */
void palette_apply_gtk(const GtkThemeColors *colors)
{
    palette_apply(colors);
}

/*
 * theme_palette_refresh() — one generation check per second (main.c):
 * re-apply the palette when the config generation moved, so a live
 * [gtk] theme switch (Settings GUI save, SIGHUP reload) recolors the
 * shell-drawn surfaces without a restart.  Cheap when nothing changed.
 */
void theme_palette_refresh(void)
{
    static unsigned applied_gen = 0;
    if (applied_gen == config_generation())
        return;
    applied_gen = config_generation();
    theme_palette_setup();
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

/* Cycle fallback app tiles through the Gruvbox accent colors. */
XRenderColor pal_icon_fallback(unsigned int index)
{
    static const PalId roles[] = {
        PAL_PRIMARY, PAL_SECONDARY, PAL_TERTIARY, PAL_AQUA, PAL_DANGER,
    };
    return pal(roles[index % (sizeof roles / sizeof roles[0])]);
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
 * panel_height() — the top panel's height in pixels, from galaxy.conf
 * [panel] height (clamped 28..56, default 36).  Every module asks this
 * function instead of using a fixed constant, so the Settings GUI can
 * change the bar height while the shell runs.  The value is cached per
 * config generation: bumping the config re-reads it.
 */
int panel_height(void)
{
    static int cached = 0;
    static unsigned gen = 0;
    if (!cached || gen != config_generation()) {
        cached = cfg_int("panel.height", DEFAULT_CONFIG_PANEL_HEIGHT, 28, 56);
        if (cached < 28) cached = 28;
        gen = config_generation();
    }
    return cached;
}

/*
 * pal_name() — CSS-style "#rrggbb" of a palette entry; used for docs
 * and debugging output, never for drawing.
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
    const char *fam = cfg_str("fonts.family", DEFAULT_CONFIG_FONTS_FAMILY);
    const char *mono = cfg_str("fonts.mono_family",
                               DEFAULT_CONFIG_FONTS_MONO_FAMILY);
    int sz = cfg_int("fonts.size", DEFAULT_CONFIG_FONTS_SIZE, 8, 24);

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
 * theme_init() — build the palette from the config (Gruvbox, or the
 * active GTK theme's colors when [gtk] follow_theme is on) and open
 * every font once.  Each pattern gets two fallbacks (generic DejaVu
 * Sans, then the classic fixed X font) so a missing style degrades to
 * a readable font instead of disabling all text on that surface.
 */
void theme_init(void)
{
    theme_palette_setup();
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
 * theme_reapply() — re-read the theme config and reopen everything it
 * drives: the palette (Gruvbox or the GTK theme's colors) and the
 * font set.  Used by the Settings GUI for live theme flips; callers
 * repaint their surfaces afterwards.  Fonts are closed before
 * reopening so nothing leaks.
 */
void theme_reapply(void)
{
    theme_palette_setup();
    build_font_patterns();
    for (int i = 0; i < FONT_COUNT; i++) {
        if (fonts[i]) {
            XftFontClose(dpy, fonts[i]);
            fonts[i] = nullptr;
        }
    }
    for (int i = 0; i < FONT_COUNT; i++) {
        fonts[i] = XftFontOpenName(dpy, nscreen, font_pats[i]);
        if (!fonts[i])
            fonts[i] = XftFontOpenName(dpy, nscreen, "DejaVu Sans:size=10");
        if (!fonts[i])
            fonts[i] = XftFontOpenXlfd(dpy, nscreen,
                "-misc-fixed-medium-r-*--14-*-*-*-*-*-*-*");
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
    galaxy_cairo_forget(w);
    gdraw_forget(w);                           /* the canvas double buffer */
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
 * Strategy: disjoint center and side bands plus a fan of SEG triangles
 * for each quarter disc.  Every part uses source-over so translucent
 * fills do not acquire a cross-shaped overdraw pattern.
 */
static void rounded_shape(Window w, XRenderColor c, int x, int y, int wd, int ht, int r)
{
    if (r * 2 > wd)                          /* keep the radius inside */
        r = wd / 2;
    if (r * 2 > ht)
        r = ht / 2;
    if (r < 1 || wd - 2 * r < 0 || ht - 2 * r < 0) {
        win_fill_over(w, c, x, y, wd, ht);    /* too small: plain fill */
        return;
    }
    c = force(c);
    Picture p = win_pic(w);
    if (!p)
        return;

    if (wd - 2 * r > 0)
        win_fill_over(w, c, x + r, y, wd - 2 * r, ht);
    if (ht - 2 * r > 0)
    {
        win_fill_over(w, c, x, y + r, r, ht - 2 * r);
        win_fill_over(w, c, x + wd - r, y + r, r, ht - 2 * r);
    }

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
 * win_panel_module() — compact status-block styling for the right
 * panel segment: raised surface, quiet outline and a narrow accent rail.
 */
void win_panel_module(Window w, int x, int y, int wd, int ht, PalId accent)
{
    if (wd < 8 || ht < 8)
        return;
    win_rounded(w, pal_alpha(PAL_FRAME_BG, 0xd8),
                pal_alpha(PAL_FRAME, 0x70), x, y, wd, ht, 5);
    int mark_h = ht / 2;
    if (mark_h < 4)
        mark_h = 4;
    win_rounded(w, pal(accent), rc8(0, 0, 0, 0),
                x + 4, y + (ht - mark_h) / 2, 2, mark_h, 1);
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
 * theme_shutdown() — release every font, cached XftDraw and cached
 * Picture at shell exit so the process ends with no live allocations
 * (this is what keeps the build clean under AddressSanitizer).
 */
void theme_shutdown(void)
{
    gdraw_shutdown();         /* Cairo buffers + Pango fonts first (they
                               * may still hold fontconfig patterns) */
    for (int i = 0; i < FONT_COUNT; i++) {
        if (fonts[i]) {
            XftFontClose(dpy, fonts[i]);
            fonts[i] = nullptr;
        }
    }
    for (int i = 0; i < n_ft; i++) {
        XftDrawDestroy(ft_cache[i].d);
        ft_cache[i].w = None;
        ft_cache[i].d = nullptr;
    }
    n_ft = 0;
    for (int i = 0; i < n_pic; i++) {
        if (pic_cache[i].p)
            XRenderFreePicture(dpy, pic_cache[i].p);
        pic_cache[i].w = None;
        pic_cache[i].p = None;
    }
    n_pic = 0;
    /* Release fontconfig's own caches (Xft allocates through it); the
     * pattern allocations LSan reports without this are all inside
     * libfontconfig.  Safe after every Xft font is closed. */
    FcFini();
    /* cairo also keeps a static cache of "toy" font faces — the two the
     * wallpaper's cairo_select_font_face() calls created stay in it until
     * this.  Only valid after the last surface and context are gone; this
     * is the final module shutdown, so nothing of ours is alive. */
    cairo_debug_reset_static_data();
}
