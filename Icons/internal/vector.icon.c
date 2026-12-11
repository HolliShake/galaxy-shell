/*
 * vector.icon.c — antialiased line primitives for small procedural icons.
 */
#include "icons.h"

void icon_strokes_draw(Window w, int x, int y, int size, GalaxyColor color,
                       double stroke_width,
                       const IconStrokeSegment *segments, int count)
{
    if (size < 1 || stroke_width <= 0.0 || !segments || count < 1)
        return;

    cairo_t *context = gdraw_context(w);
    if (!context)
        return;

    /* the design grid is 16 units: cairo_scale makes every stroke
     * resolution independent at the requested size */
    double scale = (double)size / 16.0;
    cairo_save(context);
    cairo_new_path(context);
    for (int i = 0; i < count; i++) {
        if (segments[i].x1 == segments[i].x2 &&
                segments[i].y1 == segments[i].y2)
            continue;
        cairo_move_to(context, x + segments[i].x1 * scale,
                      y + segments[i].y1 * scale);
        cairo_line_to(context, x + segments[i].x2 * scale,
                      y + segments[i].y2 * scale);
    }
    gdraw_source(context, color);
    cairo_set_line_width(context, stroke_width * scale);
    cairo_stroke(context);
    cairo_restore(context);
}
