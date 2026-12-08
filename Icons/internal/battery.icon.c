/*
 * battery.icon.c — resizable battery outline and charge level.
 */
#include "icons.h"

/* Draw a capacity-scaled battery body and terminal at the requested size. */
void icon_battery_draw(Window w, int x, int y, int width, int height,
                       int capacity, XRenderColor outline, XRenderColor fill)
{
    if (width < 4 || height < 4)
        return;
    if (capacity < 0)
        capacity = 0;
    if (capacity > 100)
        capacity = 100;

    int nub_width = width / 13;
    if (nub_width < 1)
        nub_width = 1;
    int body_width = width - nub_width;
    int nub_height = height * 5 / 13;
    if (nub_height < 1)
        nub_height = 1;
    int inset = height / 6;
    if (inset < 1)
        inset = 1;
    int inner_width = body_width - 2 * inset;
    int inner_height = height - 2 * inset;
    int fill_width = inner_width * capacity / 100;
    int radius = height / 3;

    GalaxyCairo canvas;
    if (!galaxy_cairo_begin(&canvas, w))
        return;
    cairo_t *context = canvas.context;
    galaxy_cairo_stroke_rounded(context, outline, x, y, body_width, height,
                                radius, 1.5);
    int nub_radius = nub_width / 2;
    if (nub_radius > nub_height / 2)
        nub_radius = nub_height / 2;
    galaxy_cairo_fill_rounded(context, outline, x + body_width,
                              y + (height - nub_height) / 2,
                              nub_width, nub_height, nub_radius);
    if (fill_width > 0 && inner_width > 0 && inner_height > 0)
        galaxy_cairo_fill_rounded(context, fill, x + inset, y + inset,
                                  fill_width, inner_height, inset);
    galaxy_cairo_end(&canvas);
}
