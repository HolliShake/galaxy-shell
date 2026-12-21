/*
 * stepper.c — Material 3 number stepper.
 *
 * The M3 shape: two tonal-container ICON BUTTONS — square
 * semi-rounded (side/4, the shell's macOS/Hyprland control look) —
 * and between them the value as plain label text (M3 steppers keep
 * the value unboxed).  The +/- glyphs use the on-container color on
 * the tonal surface.
 */
#include "components_internal.h"
#include <limits.h>

enum { STEPPER_BUTTON_W = 26, STEPPER_GAP = 8 };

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

    GFont *font = font_get(FONT_PANEL);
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
    memcpy(stepper->value, value, length);
    stepper->value[length] = '\0';
    return true;
}

void galaxy_stepper_draw(Window window, const GalaxyStepper *stepper)
{
    if (!stepper || stepper->w < 2 || stepper->h < 2)
        return;

    /* the icon buttons are semi-rounded squares as tall as the row */
    int button_d = stepper->h;
    if (button_d > 2 * STEPPER_BUTTON_W)
        button_d = 2 * STEPPER_BUTTON_W;
    if (button_d < 4)
        return;
    int button_y = stepper->y + (stepper->h - button_d) / 2;
    int plus_x = stepper->x + stepper->w - button_d;
    int radius = component_square_radius(button_d);

    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, window)) {
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal(PAL_PRIMARY_CONTAINER),
                                  stepper->x, button_y,
                                  button_d, button_d, radius);
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal(PAL_PRIMARY_CONTAINER),
                                  plus_x, button_y,
                                  button_d, button_d, radius);
        galaxy_cairo_end(&canvas);
    }

    GFont *font = font_get(FONT_PANEL);
    int icon_baseline = button_y + (button_d - font_height(font)) / 2
                        + font_ascent(font);
    draw_text(window, font,
              stepper->x + button_d / 2 - text_width(font, "-") / 2,
              icon_baseline, "-", pal(PAL_ON_PRIMARY));
    int value_x = stepper->x + button_d + STEPPER_GAP;
    draw_text(window, font, value_x,
              component_text_baseline(font, stepper->y, stepper->h),
              stepper->value, pal(PAL_TEXT));
    draw_text(window, font,
              plus_x + button_d / 2 - text_width(font, "+") / 2,
              icon_baseline, "+", pal(PAL_ON_PRIMARY));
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
