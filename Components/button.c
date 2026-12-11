/*
 * button.c — Material button drawing and hit testing.
 */
#include "components_internal.h"

void galaxy_button_draw(Window window, const GalaxyButton *button)
{
    if (!button || button->w < 2 || button->h < 2)
        return;

    XRenderColor fill = rc8(0, 0, 0, 0);
    XRenderColor border = rc8(0, 0, 0, 0);
    XRenderColor text = pal(PAL_TEXT);
    int radius = button->radius > 0
        ? button->radius : component_shape_radius(button->h);

    if (button->disabled) {
        text = pal_alpha(PAL_TEXT_DIM, 0xa0);
        if (button->variant == GALAXY_BUTTON_OUTLINED)
            border = pal_alpha(PAL_FRAME, 0x70);
    } else {
        bool emphasized = button->hovered || button->pressed;
        switch (button->variant) {
        case GALAXY_BUTTON_FILLED:
            fill = emphasized ? pal(PAL_PRIMARY) : pal(PAL_PRIMARY_CONTAINER);
            text = emphasized ? pal(PAL_BG) : pal(PAL_ON_PRIMARY);
            break;
        case GALAXY_BUTTON_PRIMARY:
            fill = pal(PAL_PRIMARY);
            text = pal(PAL_BG);
            break;
        case GALAXY_BUTTON_TONAL:
            fill = emphasized ? pal_alpha(PAL_PRIMARY, 0x38) : pal(PAL_PANEL);
            text = pal(PAL_TEXT);
            break;
        case GALAXY_BUTTON_OUTLINED:
            fill = emphasized ? pal_alpha(PAL_PRIMARY, 0x20) : rc8(0, 0, 0, 0);
            border = pal(PAL_FRAME);
            break;
        case GALAXY_BUTTON_TEXT:
            fill = emphasized ? pal_alpha(PAL_PRIMARY, 0x20) : rc8(0, 0, 0, 0);
            text = pal(PAL_PRIMARY);
            break;
        }
    }

    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, window)) {
        galaxy_cairo_fill_rounded(canvas.context, fill, button->x, button->y,
                                  button->w, button->h, radius);
        galaxy_cairo_stroke_rounded(canvas.context, border, button->x,
                                    button->y, button->w, button->h, radius, 1);
        galaxy_cairo_end(&canvas);
    }
    component_draw_label_font(window, font_get(FONT_PANEL_BOLD), button->label,
                              button->x, button->y, button->w, button->h, text);
}

bool galaxy_button_hit(const GalaxyButton *button, int x, int y)
{
    return button && !button->disabled &&
           component_inside(x, y, button->x, button->y, button->w, button->h);
}
