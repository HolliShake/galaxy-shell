/*
 * combobox.c — editable, filtered combobox field and popup.
 */
#include "components_internal.h"

bool galaxy_combobox_init(GalaxyComboBox *combo, int x, int y, int w, int h,
                          const char *const *options, size_t option_count,
                          const char *placeholder)
{
    if (!combo || w < 2 || h < 2 ||
        !component_options_valid(options, option_count, h))
        return false;
    *combo = (GalaxyComboBox){
        .x = x, .y = y, .w = w, .h = h,
        .options = options, .option_count = option_count,
        .selected = SIZE_MAX, .hovered = SIZE_MAX,
    };
    if (placeholder)
        snprintf(combo->placeholder, sizeof combo->placeholder, "%s", placeholder);
    return true;
}

void galaxy_combobox_set_text(GalaxyComboBox *combo, const char *text)
{
    if (!combo)
        return;
    combo->selected = SIZE_MAX;
    combo->hovered = SIZE_MAX;
    if (!text) {
        combo->text[0] = '\0';
        return;
    }
    size_t length = strlen(text);
    if (length >= sizeof combo->text)
        length = sizeof combo->text - 1;
    while (length && ((unsigned char)text[length] & 0xc0) == 0x80)
        length--;
    memcpy(combo->text, text, length);
    combo->text[length] = '\0';
}

void galaxy_combobox_draw(Window window, const GalaxyComboBox *combo)
{
    if (!combo || combo->w < 2 || combo->h < 2)
        return;

    const char *label = combo->text[0] ? combo->text : combo->placeholder;
    XRenderColor label_color = combo->text[0] ? pal(PAL_TEXT) : pal(PAL_TEXT_DIM);
    size_t matches = component_combo_match_count(combo);
    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, window)) {
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal_alpha(PAL_FRAME_BG, 0xe8),
                                  combo->x, combo->y, combo->w, combo->h,
                                  component_shape_radius(combo->h));
        galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_FRAME), combo->x,
                                    combo->y, combo->w, combo->h,
                                    component_shape_radius(combo->h), 1);
        if (combo->open && matches) {
            int menu_y = combo->y + combo->h + COMPONENT_MENU_GAP;
            int menu_h = (int)matches * combo->h + COMPONENT_MENU_PAD * 2;
            galaxy_cairo_fill_rounded(canvas.context,
                                      pal_alpha(PAL_FRAME_BG, 0xf2),
                                      combo->x, menu_y, combo->w, menu_h, 10);
            galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_FRAME),
                                        combo->x, menu_y, combo->w, menu_h,
                                        10, 1);
            for (size_t row = 0; row < matches; row++) {
                size_t index = component_combo_match_at(combo, row);
                int row_y = menu_y + COMPONENT_MENU_PAD +
                            (int)row * combo->h;
                if (index == combo->selected || row == combo->hovered)
                    galaxy_cairo_fill_rounded(
                        canvas.context,
                        pal_alpha(PAL_PRIMARY_CONTAINER, 0xd8),
                        combo->x + 3, row_y, combo->w - 6, combo->h,
                        component_shape_radius(combo->h));
            }
        }
        component_draw_chevron(canvas.context,
                               combo->x + combo->w - 16,
                               combo->y + combo->h / 2,
                               7, combo->open, pal(PAL_TEXT_DIM));
        galaxy_cairo_end(&canvas);
    }
    component_draw_label(window, label, combo->x + 8, combo->y,
                         combo->w - 32, combo->h, label_color);
    if (!combo->open || !matches)
        return;

    int menu_y = combo->y + combo->h + COMPONENT_MENU_GAP;
    for (size_t row = 0; row < matches; row++) {
        size_t index = component_combo_match_at(combo, row);
        int row_y = menu_y + COMPONENT_MENU_PAD + (int)row * combo->h;
        component_draw_label(window, combo->options[index], combo->x + 8,
                             row_y, combo->w - 16, combo->h, pal(PAL_TEXT));
    }
}

bool galaxy_combobox_pointer(GalaxyComboBox *combo, int x, int y)
{
    if (!combo)
        return false;
    if (component_inside(x, y, combo->x, combo->y, combo->w, combo->h)) {
        combo->open = !combo->open;
        combo->hovered = SIZE_MAX;
        return true;
    }
    if (!combo->open)
        return false;

    size_t matches = component_combo_match_count(combo);
    int menu_y = combo->y + combo->h + COMPONENT_MENU_GAP + COMPONENT_MENU_PAD;
    for (size_t row = 0; row < matches; row++) {
        int row_y = menu_y + (int)row * combo->h;
        if (component_inside(x, y, combo->x, row_y, combo->w, combo->h)) {
            component_combo_choose(combo, component_combo_match_at(combo, row));
            return true;
        }
    }
    combo->open = false;
    combo->hovered = SIZE_MAX;
    return true;
}

static void combo_backspace(GalaxyComboBox *combo)
{
    size_t length = strlen(combo->text);
    if (!length)
        return;
    do {
        length--;
    } while (length && ((unsigned char)combo->text[length] & 0xc0) == 0x80);
    combo->text[length] = '\0';
    combo->selected = SIZE_MAX;
    combo->hovered = SIZE_MAX;
    combo->open = true;
}

bool galaxy_combobox_key(GalaxyComboBox *combo, XKeyEvent *event)
{
    if (!combo || !event)
        return false;

    char input[32];
    KeySym key = NoSymbol;
    int length = XLookupString(event, input, sizeof input - 1, &key, nullptr);
    if (key == XK_Escape) {
        combo->open = false;
        combo->hovered = SIZE_MAX;
        return true;
    }
    if (key == XK_BackSpace || key == XK_Delete) {
        combo_backspace(combo);
        return true;
    }
    if (key == XK_Up || key == XK_Down) {
        size_t matches = component_combo_match_count(combo);
        if (!matches)
            return true;
        if (!combo->open) {
            combo->open = true;
            combo->hovered = key == XK_Up ? matches - 1 : 0;
        } else if (key == XK_Up) {
            combo->hovered = combo->hovered == SIZE_MAX || combo->hovered == 0
                ? matches - 1 : combo->hovered - 1;
        } else {
            combo->hovered = combo->hovered == SIZE_MAX ||
                             combo->hovered + 1 >= matches
                ? 0 : combo->hovered + 1;
        }
        return true;
    }
    if (key == XK_Return || key == XK_KP_Enter) {
        size_t matches = component_combo_match_count(combo);
        if (matches)
            component_combo_choose(combo, component_combo_match_at(combo,
                combo->hovered < matches ? combo->hovered : 0));
        return true;
    }
    if (length > 0 && !(event->state & (ControlMask | Mod1Mask))) {
        input[length] = '\0';
        size_t current = strlen(combo->text);
        size_t available = sizeof combo->text - current - 1;
        if ((size_t)length > available)
            length = (int)available;
        while (length > 0 &&
               ((unsigned char)input[length] & 0xc0) == 0x80)
            length--;
        if (length > 0) {
            memcpy(combo->text + current, input, (size_t)length);
            combo->text[current + (size_t)length] = '\0';
            combo->selected = SIZE_MAX;
            combo->hovered = SIZE_MAX;
            combo->open = true;
        }
        return true;
    }
    return false;
}
