/*
 * cairo_draw.c — direct Cairo painting onto a shell surface's scene
 * canvas, plus shared control geometry.
 *
 * The wlroots port of the cached Cairo-Xlib surface layer: there is
 * no per-window X surface to cache any more — backend_wayland.c owns
 * one persistent canvas per shell surface (the scene buffer's own
 * memory), and galaxy_cairo_begin() simply hands that cairo_t to the
 * painter.  galaxy_cairo_end() flushes the damage to the scene, so
 * the begin/end pair a frame or a launcher backdrop used around its
 * drawing is a no-op change for every call site.
 */
#include "galaxy/cairo_draw.h"
#include "galaxy/wayland_internal.h"
#include <math.h>

bool galaxy_cairo_begin(GalaxyCairo *canvas, GWindow window)
{
    if (!canvas || window == None)
        return false;
    *canvas = (GalaxyCairo){0};

    cairo_t *cr = galaxy_surface_context(window);
    if (!cr)
        return false;

    canvas->context = cr;
    canvas->window = window;
    return true;
}

void galaxy_cairo_end(GalaxyCairo *canvas)
{
    if (!canvas || !canvas->context)
        return;
    cairo_new_path(canvas->context);
    cairo_status_t status = cairo_status(canvas->context);
    if (status != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, GALAXY_NAME ": Cairo drawing failed: %s\n",
                cairo_status_to_string(status));
    }
    /* flush the whole canvas — the direct-draw users paint sparse
     * regions and keep no damage bookkeeping (the gdraw layer does,
     * and goes through galaxy_surface_blit instead) */
    galaxy_surface_flush(canvas->window, 0, 0, 0, 0);
    *canvas = (GalaxyCairo){0};
}

void galaxy_cairo_resize(GWindow window, int width, int height)
{
    galaxy_surface_resize_canvas(window, width, height);
}

void galaxy_cairo_forget(GWindow window)
{
    /* the canvas lives in the backend's surface record; nothing cached
     * here to drop */
    (void)window;
}

void galaxy_cairo_source(cairo_t *context, XRenderColor color)
{
    double alpha = color.alpha / 65535.0;
    if (alpha <= 0.0) {
        cairo_set_source_rgba(context, 0.0, 0.0, 0.0, 0.0);
        return;
    }

    double red = color.red / (double)color.alpha;
    double green = color.green / (double)color.alpha;
    double blue = color.blue / (double)color.alpha;
    cairo_set_source_rgba(context, fmin(red, 1.0), fmin(green, 1.0),
                          fmin(blue, 1.0), alpha);
}

void galaxy_cairo_rounded_path(cairo_t *context, double x, double y,
                               double width, double height, double radius)
{
    if (width <= 0.0 || height <= 0.0)
        return;
    double max_radius = fmin(width, height) / 2.0;
    if (radius < 0.0)
        radius = 0.0;
    if (radius > max_radius)
        radius = max_radius;
    if (radius == 0.0) {
        cairo_rectangle(context, x, y, width, height);
        return;
    }

    const double half_pi = 1.57079632679489661923;
    cairo_new_sub_path(context);
    cairo_arc(context, x + width - radius, y + radius,
              radius, -half_pi, 0.0);
    cairo_arc(context, x + width - radius, y + height - radius,
              radius, 0.0, half_pi);
    cairo_arc(context, x + radius, y + height - radius,
              radius, half_pi, 2.0 * half_pi);
    cairo_arc(context, x + radius, y + radius,
              radius, 2.0 * half_pi, 3.0 * half_pi);
    cairo_close_path(context);
}

void galaxy_cairo_fill_rounded(cairo_t *context, XRenderColor color,
                               double x, double y, double width, double height,
                               double radius)
{
    if (color.alpha == 0 || width <= 0.0 || height <= 0.0)
        return;
    galaxy_cairo_rounded_path(context, x, y, width, height, radius);
    galaxy_cairo_source(context, color);
    cairo_fill(context);
}

void galaxy_cairo_stroke_rounded(cairo_t *context, XRenderColor color,
                                 double x, double y, double width, double height,
                                 double radius, double line_width)
{
    if (color.alpha == 0 || width <= 0.0 || height <= 0.0 ||
            line_width <= 0.0)
        return;
    double inset = line_width / 2.0;
    galaxy_cairo_rounded_path(context, x + inset, y + inset,
                              width - line_width, height - line_width,
                              radius - inset);
    galaxy_cairo_source(context, color);
    cairo_set_line_width(context, line_width);
    cairo_stroke(context);
}
