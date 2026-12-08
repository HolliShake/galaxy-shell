/*
 * session.icon.c — smooth user silhouette for the panel session button.
 */
#include "icons.h"

static int icon_unit(int size, int value)
{
    return (value * size + 8) / 16;
}

void icon_session_draw(Window w, int x, int y, int size, XRenderColor color)
{
    if (size < 6)
        return;

    int body_x = icon_unit(size, 1);
    int body_y = icon_unit(size, 8);
    int body_w = icon_unit(size, 15) - body_x;
    int body_h = icon_unit(size, 15) - body_y;
    int neck_x = icon_unit(size, 6);
    int neck_y = icon_unit(size, 5);
    int neck_w = icon_unit(size, 10) - neck_x;
    int neck_h = icon_unit(size, 9) - neck_y;
    int head_x = icon_unit(size, 5);
    int head_y = icon_unit(size, 1);
    int head_w = icon_unit(size, 11) - head_x;
    int head_h = icon_unit(size, 7) - head_y;

    GalaxyCairo canvas;
    if (!galaxy_cairo_begin(&canvas, w))
        return;
    galaxy_cairo_fill_rounded(canvas.context, color, x + body_x, y + body_y,
                              body_w, body_h, body_h / 2);
    galaxy_cairo_fill_rounded(canvas.context, color, x + neck_x, y + neck_y,
                              neck_w, neck_h, neck_w / 2);
    galaxy_cairo_fill_rounded(canvas.context, color, x + head_x, y + head_y,
                              head_w, head_h, head_h / 2);
    galaxy_cairo_end(&canvas);
}
