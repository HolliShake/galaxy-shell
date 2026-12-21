/*
 * button.c — Material 3 button drawing and hit testing.
 *
 * M3 mapping of the variants:
 *   FILLED    primary container → primary on press, on-primary label
 *   PRIMARY   always primary (the emphasized call to action)
 *   TONAL     secondary container surface, on-surface label
 *   OUTLINED  transparent + 1px outline, primary label
 *   TEXT      transparent, primary label
 *
 * Hover and press are expressed the M3 way: the container color stays
 * and an on-color STATE LAYER is composited over it (component_state_
 * layer) instead of a color swap — pressed is simply a stronger layer
 * than hovered.  Disabled content drops to 38% opacity, filled shapes
 * keep the M3 12% on-surface disabled container.
 */
#include "components_internal.h"

/* M3 state-layer opacities (8%/12% in the spec), biased up for the
 * dark Gruvbox theme where the spec values are invisible. */
enum { STATE_HOVER = 0x26, STATE_PRESSED = 0x3d };

void galaxy_button_draw(Window window, const GalaxyButton *button)
{
    if (!button || button->w < 2 || button->h < 2)
        return;

    XRenderColor fill = rc8(0, 0, 0, 0);
    XRenderColor border = rc8(0, 0, 0, 0);
    XRenderColor text = pal(PAL_TEXT);
    /* the on-color the state layer scrims with */
    XRenderColor on = pal(PAL_ON_PRIMARY);
    /* default: the semi-rounded square look (h/4, 4..10px) */
    int radius = button->radius > 0
        ? button->radius : component_square_radius(button->h);

    if (button->disabled) {
        text = component_disabled(pal(PAL_TEXT));
        switch (button->variant) {
        case GALAXY_BUTTON_FILLED:
        case GALAXY_BUTTON_PRIMARY:
        case GALAXY_BUTTON_TONAL:
            /* M3: disabled filled = 12% on-surface container */
            fill = component_state_layer(rc8(0, 0, 0, 0),
                                         pal(PAL_TEXT), 0x1f);
            break;
        case GALAXY_BUTTON_OUTLINED:
            border = component_disabled(pal(PAL_FRAME));
            break;
        case GALAXY_BUTTON_TEXT:
            text = component_disabled(pal(PAL_PRIMARY));
            break;
        }
    } else {
        switch (button->variant) {
        case GALAXY_BUTTON_FILLED:
            fill = pal(PAL_PRIMARY_CONTAINER);
            text = pal(PAL_ON_PRIMARY);
            on = pal(PAL_ON_PRIMARY);
            break;
        case GALAXY_BUTTON_PRIMARY:
            fill = pal(PAL_PRIMARY);
            text = pal(PAL_BG);
            on = pal(PAL_BG);
            break;
        case GALAXY_BUTTON_TONAL:
            fill = pal(PAL_PANEL);
            text = pal(PAL_TEXT);
            on = pal(PAL_TEXT);
            break;
        case GALAXY_BUTTON_OUTLINED:
            fill = rc8(0, 0, 0, 0);
            border = pal(PAL_FRAME);
            text = pal(PAL_PRIMARY);
            on = pal(PAL_PRIMARY);
            break;
        case GALAXY_BUTTON_TEXT:
            fill = rc8(0, 0, 0, 0);
            text = pal(PAL_PRIMARY);
            on = pal(PAL_PRIMARY);
            break;
        }
        /* the M3 state layer: hovered is the weaker scrim, pressed
         * the stronger one, over the SAME container color */
        if (button->pressed)
            fill = component_state_layer(fill, on, STATE_PRESSED);
        else if (button->hovered)
            fill = component_state_layer(fill, on, STATE_HOVER);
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

/*
 * galaxy_button_init_square() — the square semi-rounded button the
 * shell's macOS/Hyprland look uses for actions and icon buttons:
 * width = height (sized so <label> fits with padding), corner radius
 * h/4 clamped to 4..10px.  Centered at (cx, cy).
 */
bool galaxy_button_init_square(GalaxyButton *button, int cx, int cy,
                               const char *label,
                               GalaxyButtonVariant variant)
{
    if (!button || !label)
        return false;
    GFont *font = font_get(FONT_PANEL_BOLD);
    int text_w = text_width(font, label);
    if (text_w < 0)
        return false;
    /* the larger of label width + horizontal padding and the standard
     * control height — a square either way */
    int side = text_w + 32;
    if (side < 36)
        side = 36;
    *button = (GalaxyButton){
        .x = cx - side / 2,
        .y = cy - side / 2,
        .w = side,
        .h = side,
        .radius = component_square_radius(side),
        .label = label,
        .variant = variant,
    };
    return true;
}

void galaxy_button_set_label(GalaxyButton *button, const char *label)
{
    if (button && label)
        button->label = label;
}
