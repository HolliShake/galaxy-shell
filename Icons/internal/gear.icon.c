/*
 * gear.icon.c — resolution-independent settings gear.
 */
#include "icons.h"
#include <math.h>

void icon_gear_draw(Window w, int x, int y, int size, GalaxyColor color)
{
    if (size < 8)
        return;

    cairo_t *context = gdraw_context(w);
    if (!context)
        return;

    static const double angles[] = {-22.5, -15.0, -15.0, 15.0, 15.0, 22.5};
    static const double radii[] = {6.2, 6.2, 7.8, 7.8, 6.2, 6.2};
    const double radians = 0.01745329251994329577;
    const double pitch = 45.0;
    const double center_x = 8.0;
    const double center_y = 8.0;
    const double scale = (double)size / 16.0;

    cairo_save(context);
    cairo_translate(context, x, y);
    cairo_scale(context, scale, scale);
    cairo_new_path(context);

    for (int tooth = 0; tooth < 8; tooth++) {
        for (int point = 0; point < 6; point++) {
            double angle = (-90.0 + tooth * pitch + angles[point]) * radians;
            double px = center_x + radii[point] * cos(angle);
            double py = center_y + radii[point] * sin(angle);
            if (tooth == 0 && point == 0)
                cairo_move_to(context, px, py);
            else
                cairo_line_to(context, px, py);
        }
    }

    cairo_close_path(context);
    cairo_arc(context, center_x, center_y, 2.4, 0.0, 6.28318530717958647692);
    cairo_set_fill_rule(context, CAIRO_FILL_RULE_EVEN_ODD);
    gdraw_source(context, color);
    cairo_fill(context);
    cairo_restore(context);
}
