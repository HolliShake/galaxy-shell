/*
 * stepper.c — reusable decrement/value/increment control.
 */
#include "components_internal.h"
#include <limits.h>

enum { STEPPER_BUTTON_W = 26, STEPPER_GAP = 6 };

bool galaxy_stepper_init(GalaxyStepper *stepper, int right, int y, int h,
                         const char *value)
{
    if (!stepper)
        return false;
    *stepper = (GalaxyStepper){0};
    if (!value || h < 2)
        return false;
    size_t length = strlen(value);
    if (length >= sizeof stepper->value)
        return false;

    XftFont *font = font_get(FONT_PANEL);
    int value_w = text_width(font, value);
    if (value_w < 0 || value_w > INT_MAX - 2 * STEPPER_BUTTON_W -
                                      2 * STEPPER_GAP)
        return false;
    int width = 2 * STEPPER_BUTTON_W + 2 * STEPPER_GAP + value_w;
    if (right < INT_MIN + width)
        return false;

    *stepper = (GalaxyStepper){
        .x = right - width,
        .y = y,
        .w = width,
        .h = h,
    };
    memcpy(stepper->value, value, length + 1);
    return true;
}

void galaxy_stepper_draw(Window window, const GalaxyStepper *stepper)
{
    if (!stepper || stepper->w < 2 || stepper->h < 2)
        return;

    int button_h = stepper->h - 4;
    if (button_h < 1)
        button_h = stepper->h;
    int button_y = stepper->y + (stepper->h - button_h) / 2;
    int plus_x = stepper->x + stepper->w - STEPPER_BUTTON_W;

    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, window)) {
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal(PAL_PRIMARY_CONTAINER),
                                  stepper->x, button_y,
                                  STEPPER_BUTTON_W, button_h, 8);
        galaxy_cairo_stroke_rounded(canvas.context,
                                    pal_alpha(PAL_FRAME, 0x90),
                                    stepper->x, button_y,
                                    STEPPER_BUTTON_W, button_h, 8, 1);
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal(PAL_PRIMARY_CONTAINER),
                                  plus_x, button_y,
                                  STEPPER_BUTTON_W, button_h, 8);
        galaxy_cairo_stroke_rounded(canvas.context,
                                    pal_alpha(PAL_FRAME, 0x90),
                                    plus_x, button_y,
                                    STEPPER_BUTTON_W, button_h, 8, 1);
        galaxy_cairo_end(&canvas);
    }

    XftFont *font = font_get(FONT_PANEL);
    int baseline = component_text_baseline(font, stepper->y, stepper->h);
    draw_text(window, font,
              stepper->x + STEPPER_BUTTON_W / 2 - text_width(font, "-") / 2,
              baseline, "-", pal(PAL_ON_PRIMARY));
    int value_x = stepper->x + STEPPER_BUTTON_W + STEPPER_GAP;
    draw_text(window, font, value_x, baseline, stepper->value, pal(PAL_TEXT));
    draw_text(window, font,
              plus_x + STEPPER_BUTTON_W / 2 - text_width(font, "+") / 2,
              baseline, "+", pal(PAL_ON_PRIMARY));
}

int galaxy_stepper_hit(const GalaxyStepper *stepper, int x, int y)
{
    if (!stepper || !component_inside(x, y, stepper->x, stepper->y,
                                      stepper->w, stepper->h))
        return 0;
    if (x < stepper->x + STEPPER_BUTTON_W)
        return -1;
    if (x >= stepper->x + stepper->w - STEPPER_BUTTON_W)
        return 1;
    return 0;
}
