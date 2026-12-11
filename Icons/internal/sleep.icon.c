/*
 * sleep.icon.c — smooth crescent-and-sparkle glyph for the session menu.
 */
#include "icons.h"
#include <math.h>

void icon_sleep_draw(Window w, int x, int y, int size, GalaxyColor color)
{
    enum { ARC_SEGMENTS = 16 };
    IconStrokeSegment arc[ARC_SEGMENTS];
    for (int i = 0; i < ARC_SEGMENTS; i++) {
        double a1 = (-55.0 - i * 250.0 / ARC_SEGMENTS) *
                    0.017453292519943295;
        double a2 = (-55.0 - (i + 1) * 250.0 / ARC_SEGMENTS) *
                    0.017453292519943295;
        arc[i] = (IconStrokeSegment){
            8.0 + 5.2 * cos(a1), 8.0 + 5.2 * sin(a1),
            8.0 + 5.2 * cos(a2), 8.0 + 5.2 * sin(a2)
        };
    }
    icon_strokes_draw(w, x, y, size, color, 3.2, arc, ARC_SEGMENTS);

    /* the sparkle: a tiny four-pointed star at the crescent's tip */
    double center_x = x + 14.0 * size / 16.0;
    double center_y = y + 6.0 * size / 16.0;
    double radius = size >= 12 ? 1.5 : 1.0;
    cairo_t *context = gdraw_context(w);
    if (!context)
        return;
    cairo_save(context);
    cairo_move_to(context, center_x, center_y - radius);
    cairo_line_to(context, center_x + radius, center_y);
    cairo_line_to(context, center_x, center_y + radius);
    cairo_line_to(context, center_x - radius, center_y);
    cairo_close_path(context);
    gdraw_source(context, color);
    cairo_fill(context);
    cairo_restore(context);
}
