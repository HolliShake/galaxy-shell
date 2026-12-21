/*
 * toggle.c — Material 3 switch.
 *
 * The M3 switch anatomy: a pill track with a 2px outline when OFF and
 * a primary fill when ON, and a knob that sits flush-left when OFF
 * and travels right when ON (the spec also grows it 2dp on the ON
 * side; the two sizes here keep that asymmetry readable at panel
 * scale).  The knob is on-primary over the ON track and
 * surface-colored over the OFF track.
 */
#include "components_internal.h"

void galaxy_toggle_draw(Window window, const GalaxyToggle *toggle)
{
    if (!toggle || toggle->w < 16 || toggle->h < 12)
        return;

    int track_r = toggle->h / 2;
    /* the M3 knob: 60% of the track height ON, 50% OFF, centered */
    int knob_on = toggle->h * 6 / 10;
    int knob_off = toggle->h / 2;
    if (knob_on < 4)
        knob_on = 4;
    if (knob_off < 3)
        knob_off = 3;

    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, window)) {
        if (toggle->active) {
            galaxy_cairo_fill_rounded(canvas.context, pal(PAL_AQUA),
                                      toggle->x, toggle->y,
                                      toggle->w, toggle->h, track_r);
            galaxy_cairo_fill_rounded(canvas.context, pal(PAL_BG),
                                      toggle->x + toggle->w - knob_on - 3,
                                      toggle->y + (toggle->h - knob_on) / 2,
                                      knob_on, knob_on, knob_on / 2);
        } else {
            /* OFF: 2px outline track, smaller surface knob flush-left */
            galaxy_cairo_stroke_rounded(
                canvas.context, pal_alpha(PAL_FRAME, 0xd0),
                toggle->x, toggle->y, toggle->w, toggle->h,
                track_r, 2);
            galaxy_cairo_fill_rounded(canvas.context, pal(PAL_TEXT_DIM),
                                      toggle->x + 3,
                                      toggle->y + (toggle->h - knob_off) / 2,
                                      knob_off, knob_off, knob_off / 2);
        }
        galaxy_cairo_end(&canvas);
    }
}

bool galaxy_toggle_hit(const GalaxyToggle *toggle, int x, int y)
{
    return toggle && component_inside(x, y, toggle->x, toggle->y,
                                      toggle->w, toggle->h);
}
