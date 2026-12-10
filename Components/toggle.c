/*
 * toggle.c — reusable on/off switch control.
 */
#include "components_internal.h"

void galaxy_toggle_draw(Window window, const GalaxyToggle *toggle)
{
    if (!toggle || toggle->w < 8 || toggle->h < 8)
        return;

    int knob_w = toggle->h - 2;
    int knob_h = toggle->h - 4;
    if (knob_w + 4 > toggle->w || knob_h < 2)
        return;

    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, window)) {
        if (toggle->active) {
            galaxy_cairo_fill_rounded(canvas.context, pal(PAL_AQUA),
                                      toggle->x, toggle->y,
                                      toggle->w, toggle->h, toggle->h / 2);
            galaxy_cairo_fill_rounded(canvas.context, pal(PAL_BG),
                                      toggle->x + toggle->w - knob_w - 2,
                                      toggle->y + 2, knob_w, knob_h,
                                      knob_h / 2);
        } else {
            galaxy_cairo_stroke_rounded(
                canvas.context, pal_alpha(PAL_FRAME, 0xc0),
                toggle->x, toggle->y, toggle->w, toggle->h,
                toggle->h / 2, 1);
            galaxy_cairo_fill_rounded(canvas.context, pal(PAL_TEXT_DIM),
                                      toggle->x + 2, toggle->y + 2,
                                      knob_w, knob_h, knob_h / 2);
        }
        galaxy_cairo_end(&canvas);
    }
}

bool galaxy_toggle_hit(const GalaxyToggle *toggle, int x, int y)
{
    return toggle && component_inside(x, y, toggle->x, toggle->y,
                                      toggle->w, toggle->h);
}
