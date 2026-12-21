/*
 * cairo_draw.h — direct Cairo painting onto a shell surface's scene
 * canvas (Common/cairo_draw.c), plus shared control geometry.
 *
 * The wlroots port of the cached Cairo-Xlib surface layer: the same
 * begin/end immediate-painting pattern frames.c, launcher.c and the
 * taskbar preview used on X11, but the target is the surface's own
 * ARGB32 canvas — the scene buffer's memory — so every draw goes
 * straight to the compositor without a window-system round trip.
 */
#ifndef GALAXY_CAIRO_DRAW_H
#define GALAXY_CAIRO_DRAW_H

#include "galaxy/galaxy.h"
#include <cairo/cairo.h>

typedef struct {
    cairo_t *context;            /* the surface's canvas (borrowed)     */
    GWindow window;
} GalaxyCairo;

bool galaxy_cairo_begin(GalaxyCairo *canvas, GWindow window);
void galaxy_cairo_end(GalaxyCairo *canvas);
void galaxy_cairo_resize(GWindow window, int width, int height);
void galaxy_cairo_forget(GWindow window);

void galaxy_cairo_source(cairo_t *context, XRenderColor color);
void galaxy_cairo_rounded_path(cairo_t *context, double x, double y,
                               double width, double height, double radius);
void galaxy_cairo_fill_rounded(cairo_t *context, XRenderColor color,
                               double x, double y, double width, double height,
                               double radius);
void galaxy_cairo_stroke_rounded(cairo_t *context, XRenderColor color,
                                 double x, double y, double width, double height,
                                 double radius, double line_width);

#endif
