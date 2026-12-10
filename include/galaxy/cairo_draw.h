#ifndef GALAXY_CAIRO_DRAW_H
#define GALAXY_CAIRO_DRAW_H

#include "galaxy/galaxy.h"
#include <cairo/cairo-xlib.h>

typedef struct {
    cairo_surface_t *surface;
    cairo_t *context;
    Window window;
} GalaxyCairo;

bool galaxy_cairo_begin(GalaxyCairo *canvas, Window window);
void galaxy_cairo_end(GalaxyCairo *canvas);
void galaxy_cairo_resize(Window window, int width, int height);
void galaxy_cairo_forget(Window window);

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
