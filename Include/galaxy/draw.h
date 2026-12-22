/*
 * draw.h — the Cairo canvas layer for panel surfaces
 * (Include/galaxy/, implemented in Common/draw.c).
 *
 * The mandatory drawing layer for Panel/, Applets/ and the panel
 * popovers: every pixel those modules paint goes through this thin
 * wrapper, so drawing is uniform, antialiased, backend-independent
 * (X11 windows today, wl_shm buffers on a Wayland backend later) and
 * easy to test.  No panel-surface code may call Xrender or Xft
 * directly — `make check-cairo` enforces it.
 *
 * Model: each shell-owned window has one persistent off-screen ARGB32
 * image surface (the double buffer) with its own cairo_t.  Primitives
 * draw into that buffer; gdraw_flush() blits the buffer onto the X11
 * window once per frame through the shared Cairo Xlib surface cache
 * (Common/cairo_draw.c).  Because the buffer persists between frames,
 * a repaint may be clipped to a dirty rectangle: everything outside
 * the clip simply keeps last frame's pixels, and the blit is still a
 * full-frame source copy, which is exactly what a partial repaint
 * needs.
 *
 * Text is rendered through PangoCairo (gfont_* + gdraw_text*), keeping
 * the fontconfig family and size ramp from [fonts] in galaxy.conf, so
 * panel measurements and panel painting always agree.  Colors are
 * straight-alpha doubles (GalaxyColor); the Gruvbox palette is
 * bridged by theme_color()/theme_color_alpha().  Translucency is
 * flattened automatically on the software (non-composited) path, the
 * same policy the legacy XRender helpers applied.
 */
#ifndef GALAXY_DRAW_H
#define GALAXY_DRAW_H

#include "galaxy/galaxy.h"
#include <cairo/cairo.h>

/* ------------------------------------------------------------------ */
/* Colors                                                              */
/* ------------------------------------------------------------------ */

/* Straight (non-premultiplied) RGBA, channels 0..1 — the type every
 * panel-surface primitive takes.  Cairo-friendly by construction. */
typedef struct {
    double r, g, b, a;
} GalaxyColor;

/* Build a color from 8-bit channels (a = 255 opaque). */
GalaxyColor gcolor(int r, int g, int b, int a);

/* Theme bridge: the sheet palette as canvas colors.  These are the
 * panel-world counterparts of pal()/pal_alpha() (Common/theme.c);
 * live theme reapply swaps the palette underneath them. */
GalaxyColor theme_color(PalId id);
GalaxyColor theme_color_alpha(PalId id, int a8);   /* custom 8-bit alpha */
GalaxyColor theme_icon_fallback(unsigned index);   /* letter-tile accents */
GalaxyColor theme_glass_veil(void);   /* the ONE unified glass veil:
                                      * PAL_PANEL at 0xb4 — every
                                      * frosted surface reads at the
                                      * same level (frost + veil) */

/* ------------------------------------------------------------------ */
/* Fonts (PangoCairo)                                                  */
/* ------------------------------------------------------------------ */

/* One open Pango font description per GalaxyFont id — the same type
 * ramp as the legacy Xft set (see enum GalaxyFont in galaxy.h). */
typedef struct GFont GFont;

/* Fetch the font for <id>; rebuilt automatically when the config
 * generation changes, so live font changes in Settings re-apply. */
GFont *gfont_get(enum GalaxyFont id);

/* Pixel metrics that match what gdraw_text paints. */
int gfont_text_width(GFont *f, const char *utf8);
int gfont_ascent(GFont *f);                       /* baseline offset */
int gfont_height(GFont *f);

/* ------------------------------------------------------------------ */
/* The per-window canvas (double buffered)                             */
/* ------------------------------------------------------------------ */

/* Buffer lifecycle.  Resize on ConfigureNotify / panel height changes;
 * forget before destroying the window.  The HiDPI scale factor comes
 * from [display] scale and applies automatically on (re)creation. */
void gdraw_resize(Window w, int width, int height);
void gdraw_forget(Window w);
void gdraw_set_scale(double scale);               /* rebuilds buffers */
double gdraw_scale(void);
/* Drop the font set so the next text draw rebuilds it from the live
 * config (theme_reapply() drives the live font edits). */
void gdraw_fonts_rebuild(void);

/* Blit the off-screen buffer onto the window.  One call per frame,
 * after the primitives; a full-frame source copy, so translucent
 * pixels keep their alpha for the compositor. */
void gdraw_flush(Window w);

/* Dirty-region repaint support: restrict every following primitive
 * (and nothing else) to the given rectangle until popped. */
void gdraw_clip_push(Window w, int x, int y, int wd, int ht);
void gdraw_clip_pop(Window w);

/* Clip to the union of N rectangles in one save — the entry point the
 * bounded dirty-rectangle set (GalaxyDirty, Common/dirty.c) uses for
 * partial repaints: everything outside the union keeps the previous
 * frame's pixels.  Pair with gdraw_clip_pop(); n <= 0 (or all
 * degenerate rectangles) clips everything out, like the degenerate
 * gdraw_clip_push() case. */
void gdraw_clip_rects(Window w, const GalaxyRect *rects, int n);

/* ------------------------------------------------------------------ */
/* Primitives (all window-relative, drawing into the off-screen buffer)*/
/* ------------------------------------------------------------------ */

void gdraw_fill(Window w, GalaxyColor c, int x, int y, int wd, int ht);
void gdraw_fill_over(Window w, GalaxyColor c, int x, int y, int wd, int ht);
void gdraw_gradient(Window w, int x, int y, int wd, int ht,
                   GalaxyColor c0, GalaxyColor c1, bool horizontal);
/* The one shared rounded rectangle (arc-based path); border.a <= 0
 * skips the ring, like win_rounded()'s border.alpha == 0. */
void gdraw_round_rect(Window w, GalaxyColor fill, GalaxyColor border,
                      int x, int y, int wd, int ht, int r);
/* Outline-only rounded rectangle (inactive pill / tile ring shape). */
void gdraw_stroke_round_rect(Window w, GalaxyColor border,
                             int x, int y, int wd, int ht, int r,
                             double line_width);
void gdraw_diamond(Window w, int cx, int cy, int r, GalaxyColor c);
/* One vertex of a polygon (gdraw_polygon). */
typedef struct { int x, y; } GalaxyPoint;
void gdraw_polygon(Window w, const GalaxyPoint *pts, int n, GalaxyColor c);
/* Compact status-block styling with a colored accent rail — the
 * right-segment module look. */
void gdraw_panel_module(Window w, int x, int y, int wd, int ht, PalId accent);

/* ------------------------------------------------------------------ */
/* Text (PangoCairo)                                                   */
/* ------------------------------------------------------------------ */

/* Draw UTF-8 text with its BASELINE at (x, y) — the same contract the
 * legacy Xft draw_text() had, so ported call sites keep their math. */
void gdraw_text(Window w, GFont *f, int x, int y, const char *utf8,
                GalaxyColor c);

/* Direct-canvas variant: paint the glyphs straight onto <w>'s own
 * scene canvas — the same buffer win_fill/galaxy_cairo_begin draw to —
 * instead of the offscreen gdraw double buffer.  The legacy-API
 * surfaces (launcher, frames, settings) mix win_* shapes with text;
 * this keeps their whole paint on one buffer.  Flushing stays the
 * caller's job, exactly as with win_*. */
void gdraw_text_surface(Window w, GFont *f, int x, int y, const char *utf8,
                         GalaxyColor c);

/* Same, but ellipsize ("…") the tail so it never exceeds <max_w> —
 * end-ellipsis without the byte-trim loop. */
void gdraw_text_ellipsis(Window w, GFont *f, int x, int y, int max_w,
                         const char *utf8, GalaxyColor c);

/* Pango markup rendering (the notification body's <b>/<i>/<u>/<a>
 * subset, sanitized by the caller).  Same contract as gdraw_text plus
 * an ellipsize width. */
void gdraw_text_markup(Window w, GFont *f, int x, int y, int max_w,
                      const char *markup, GalaxyColor c);
int  gfont_text_width_markup(GFont *f, const char *markup);
int  gfont_text_markup_height(GFont *f, int max_width, const char *markup);

/* Erase the whole buffer to transparent — the first step of every
 * rounded-corner surface (a transparent gdraw_fill paints nothing). */
void gdraw_clear(Window w);

/* ------------------------------------------------------------------ */
/* Images (theme icons, SNI pixmaps)                                   */
/* ------------------------------------------------------------------ */

/* Paint a Cairo image surface (ARGB32) at (x, y) with its pixel size,
 * scaled to fit <size> x <size> preserving aspect. */
void gdraw_blit_surface(Window w, cairo_surface_t *image,
                        int x, int y, int size);

/* ------------------------------------------------------------------ */
/* Icon renderers' low-level access (Icons/internal/)                  */
/* ------------------------------------------------------------------ */

/* The canvas context of a window, for icon renderers that build
 * scaled Cairo paths themselves (cairo_scale for resolution
 * independence).  null when the buffer could not be created. */
cairo_t *gdraw_context(Window w);
void gdraw_source(cairo_t *cr, GalaxyColor c);    /* set_source_rgba */

/* Release all buffers, fonts and Pango state at shell exit. */
void gdraw_shutdown(void);

#endif /* GALAXY_DRAW_H */
