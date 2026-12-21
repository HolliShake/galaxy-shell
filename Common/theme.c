/*
 * theme.c — the galaxy drawing engine (Common/): fonts, palette and
 * the win_* Cairo primitives used by every shell module.
 *
 * The wlroots port: every primitive paints into the shell surface's
 * scene canvas (the X11 per-window XftDraw / XRender Picture caches
 * are gone — the canvas is the scene buffer's memory), and text goes
 * through the canvas layer's Pango font set.  The win_* API is
 * unchanged, so the ported call sites keep their drawing math.
 */
#include "galaxy/galaxy.h"
#include "galaxy/cairo_draw.h"
#include "galaxy/draw.h"
#include "galaxy/wayland_internal.h"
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
/* Fonts (Pango, via the canvas layer's font set)                     */
/* ------------------------------------------------------------------ */

/* The Xft font set moved to the Pango font set of the canvas layer
 * (Common/draw.c): same ids, same (family, bold, size) ramp.  The
 * wrappers below keep the theme.c API — font_get() / text_width() /
 * draw_text() — so the ported call sites keep their math. */

void theme_init(void)
{
    theme_palette_setup();
    /* fonts build lazily with the canvas layer's font set (gdraw's
     * gfont_get), from the live config */
}

void theme_reapply(void)
{
    theme_palette_setup();
    gdraw_fonts_rebuild();          /* live font edits re-apply */
}

GFont *font_get(enum GalaxyFont id)
{
    return gfont_get(id);
}

int font_ascent(GFont *f)
{
    return gfont_ascent(f);
}

int font_height(GFont *f)
{
    return gfont_height(f);
}

/*
 * text_width() — advance width of a UTF-8 string in pixels; measures
 * with Pango so it matches what draw_text() actually paints.
 */
int text_width(GFont *f, const char *utf8)
{
    if (!f || !utf8)
        return 0;
    return gfont_text_width(f, utf8);
}

/*
 * draw_text() — draw UTF-8 text with its baseline at (x, y) on window
 * <w>, in XRender color <c> (converted to the canvas color space).
 * Painted straight onto the surface's scene canvas — the same buffer
 * the other legacy wrappers (win_fill/win_rounded) draw to — so a
 * legacy-API surface mixes shapes and text on one buffer.  Skips
 * silently on a NULL font/window/empty string so callers need no
 * guards.
 */
void draw_text(GWindow w, GFont *f, int x, int y, const char *utf8,
               XRenderColor c)
{
    if (!f || !utf8 || !*utf8 || w == None)
        return;
    double a = c.alpha / 65535.0;
    if (a <= 0.0)
        return;
    GalaxyColor color = {
        c.red / 65535.0 / a,
        c.green / 65535.0 / a,
        c.blue / 65535.0 / a,
        a,
    };
    if (color.r > 1.0) color.r = 1.0;
    if (color.g > 1.0) color.g = 1.0;
    if (color.b > 1.0) color.b = 1.0;
    gdraw_text_surface(w, f, x, y, utf8, color);
}

/* ------------------------------------------------------------------ */
/* Fills, gradients, rounded rectangles (the Cairo canvas)            */
/* ------------------------------------------------------------------ */

/*
 * canvas_op() — run one Cairo operation on window <w>'s scene canvas
 * with a straight-alpha color converted from the XRender premultiplied
 * form.  With g_composite always true on this backend there is no
 * "flatten alpha" path any more.
 */
static void color_to_straight(XRenderColor c, GalaxyColor *out)
{
    double a = c.alpha / 65535.0;
    if (a <= 0.0) {
        *out = (GalaxyColor){ 0, 0, 0, 0 };
        return;
    }
    double r = c.red / 65535.0 / a;
    double g = c.green / 65535.0 / a;
    double b = c.blue / 65535.0 / a;
    if (r > 1.0) r = 1.0;
    if (g > 1.0) g = 1.0;
    if (b > 1.0) b = 1.0;
    *out = (GalaxyColor){ r, g, b, a };
}

/*
 * win_fill() — solid rectangle, SOURCE semantics (replaces every
 * pixel; a transparent color clears).
 */
void win_fill(GWindow w, XRenderColor c, int x, int y, int wd, int ht)
{
    if (w == None || wd < 1 || ht < 1)
        return;
    cairo_t *cr = galaxy_surface_context(w);
    if (!cr)
        return;
    GalaxyColor color;
    color_to_straight(c, &color);
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
    cairo_rectangle(cr, x, y, wd, ht);
    cairo_fill(cr);
    cairo_restore(cr);
}

/*
 * win_fill_over() — solid rectangle, source-over blend.  Used where
 * the background underneath must show through.
 */
void win_fill_over(GWindow w, XRenderColor c, int x, int y, int wd, int ht)
{
    if (w == None || wd < 1 || ht < 1)
        return;
    cairo_t *cr = galaxy_surface_context(w);
    if (!cr)
        return;
    GalaxyColor color;
    color_to_straight(c, &color);
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
    cairo_rectangle(cr, x, y, wd, ht);
    cairo_fill(cr);
    cairo_restore(cr);
}

/*
 * win_grad() — linear gradient (a real Cairo linear gradient now —
 * the X11 original drew it as 1-px strips because XRender gradients
 * were deliberately avoided; the Cairo ramp matches that lerp).
 */
void win_grad(GWindow w, int x, int y, int wd, int ht,
              XRenderColor c0, XRenderColor c1, bool horizontal)
{
    if (w == None || wd < 1 || ht < 1)
        return;
    cairo_t *cr = galaxy_surface_context(w);
    if (!cr)
        return;
    GalaxyColor s0, s1;
    color_to_straight(c0, &s0);
    color_to_straight(c1, &s1);
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_pattern_t *pat;
    if (horizontal)
        pat = cairo_pattern_create_linear(x, y, x + wd, y);
    else
        pat = cairo_pattern_create_linear(x, y, x, y + ht);
    cairo_pattern_add_color_stop_rgba(pat, 0.0, s0.r, s0.g, s0.b, s0.a);
    cairo_pattern_add_color_stop_rgba(pat, 1.0, s1.r, s1.g, s1.b, s1.a);
    cairo_set_source(cr, pat);
    cairo_rectangle(cr, x, y, wd, ht);
    cairo_fill(cr);
    cairo_pattern_destroy(pat);
    cairo_restore(cr);
}

/*
 * win_rounded() — filled rounded rectangle with an optional 1-px
 * border ring: the ring shape first, the inset fill on top (radius
 * shrunk by the 1-px inset), the same visual the XRender triangle fan
 * produced.  border.alpha == 0 skips the ring entirely.
 */
void win_rounded(GWindow w, XRenderColor fill, XRenderColor border,
                 int x, int y, int wd, int ht, int r)
{
    if (w == None || wd < 2 || ht < 2)
        return;
    cairo_t *cr = galaxy_surface_context(w);
    if (!cr)
        return;
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    if (border.alpha) {
        GalaxyColor ring;
        color_to_straight(border, &ring);
        galaxy_cairo_rounded_path(cr, x, y, wd, ht, r);
        cairo_set_source_rgba(cr, ring.r, ring.g, ring.b, ring.a);
        cairo_fill(cr);
        int ir = (r > 1) ? r - 1 : 0;
        GalaxyColor body;
        color_to_straight(fill, &body);
        galaxy_cairo_rounded_path(cr, x + 1, y + 1, wd - 2, ht - 2, ir);
        cairo_set_source_rgba(cr, body.r, body.g, body.b, body.a);
        cairo_fill(cr);
    } else {
        GalaxyColor body;
        color_to_straight(fill, &body);
        galaxy_cairo_rounded_path(cr, x, y, wd, ht, r);
        cairo_set_source_rgba(cr, body.r, body.g, body.b, body.a);
        cairo_fill(cr);
    }
    cairo_restore(cr);
}

/*
 * win_panel_module() — compact status-block styling for the right
 * panel segment: a translucent raised surface (glass over the frosted
 * backdrop), a quiet outline and a narrow accent rail.
 */
void win_panel_module(GWindow w, int x, int y, int wd, int ht, PalId accent)
{
    if (wd < 8 || ht < 8)
        return;
    win_rounded(w, pal_alpha(PAL_FRAME_BG, 0xb0),
                pal_alpha(PAL_FRAME, 0x70), x, y, wd, ht, ht / 3);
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
void win_diamond(GWindow w, int cx, int cy, int r, XRenderColor c)
{
    if (w == None || r < 1)
        return;
    cairo_t *cr = galaxy_surface_context(w);
    if (!cr)
        return;
    GalaxyColor color;
    color_to_straight(c, &color);
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_source_rgba(cr, color.r, color.g, color.b, color.a);
    cairo_move_to(cr, cx, cy);
    cairo_line_to(cr, cx - r, cy);
    cairo_line_to(cr, cx, cy - r);
    cairo_close_path(cr);
    cairo_move_to(cr, cx, cy - r);
    cairo_line_to(cr, cx + r, cy);
    cairo_line_to(cr, cx, cy);
    cairo_close_path(cr);
    cairo_move_to(cr, cx, cy);
    cairo_line_to(cr, cx + r, cy);
    cairo_line_to(cr, cx, cy + r);
    cairo_close_path(cr);
    cairo_move_to(cr, cx, cy + r);
    cairo_line_to(cr, cx - r, cy);
    cairo_line_to(cr, cx, cy);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_restore(cr);
}

/*
 * theme_shutdown() — release the canvas layer's buffers and fonts at
 * shell exit so the process ends with no live allocations (this is
 * what keeps the build clean under AddressSanitizer).
 */
void theme_shutdown(void)
{
    gdraw_shutdown();         /* Cairo buffers + Pango fonts first (they
                               * may still hold fontconfig patterns) */
    /* Release fontconfig's own caches (Pango allocates through it); the
     * pattern allocations LSan reports without this are all inside
     * libfontconfig. */
    FcFini();
    cairo_debug_reset_static_data();
}
