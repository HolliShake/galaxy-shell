/*
 * combobox.c — Material 3 editable, filtered dropdown.
 *
 * M3 anatomy: the field is an outlined 12dp-corner surface with a
 * trailing dropdown arrow; the filtered menu is an elevated
 * surface-container (no outline — elevation replaces it) whose rows
 * carry a LEADING CHECKMARK on the selected entry and a hover state
 * layer, exactly like M3 menu specs.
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
                                  COMPONENT_CORNER_M);
        galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_FRAME), combo->x,
                                    combo->y, combo->w, combo->h,
                                    COMPONENT_CORNER_M, 1);
        if (combo->open && matches) {
            int menu_y = combo->y + combo->h + COMPONENT_MENU_GAP;
            int menu_h = (int)matches * combo->h + COMPONENT_MENU_PAD * 2;
            /* elevated menu: opaque surface, no outline (M3) */
            galaxy_cairo_fill_rounded(canvas.context,
                                      pal_alpha(PAL_FRAME_BG, 0xff),
                                      combo->x, menu_y, combo->w, menu_h,
                                      COMPONENT_CORNER_M);
            for (size_t row = 0; row < matches; row++) {
                size_t index = component_combo_match_at(combo, row);
                int row_y = menu_y + COMPONENT_MENU_PAD +
                            (int)row * combo->h;
                XRenderColor bg = rc8(0, 0, 0, 0);
                if (index == combo->selected)
                    bg = pal(PAL_PRIMARY_CONTAINER);
                else if (row == combo->hovered)
                    bg = component_state_layer(pal_alpha(PAL_FRAME_BG, 0xff),
                                               pal(PAL_TEXT), 0x1f);
                if (bg.alpha)
                    galaxy_cairo_fill_rounded(
                        canvas.context, bg,
                        combo->x + 3, row_y, combo->w - 6, combo->h,
                        COMPONENT_CORNER_XS);
                if (index == combo->selected)
                    component_draw_checkmark(canvas.context,
                                             combo->x + 16,
                                             row_y + combo->h / 2.0, 9,
                                             pal(PAL_ON_PRIMARY));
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
        /* the selected row's label starts after its leading checkmark */
        int lead = index == combo->selected ? 12 : 0;
        component_draw_label(window, combo->options[index],
                             combo->x + 8 + lead, row_y,
                             combo->w - 16 - lead, combo->h,
                             index == combo->selected ? pal(PAL_ON_PRIMARY)
                                                      : pal(PAL_TEXT));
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

bool galaxy_combobox_key(GalaxyComboBox *combo, const GalaxyKeyEvent *event)
{
    if (!combo || !event)
        return false;

    uint32_t key = event->keysym;
    char input[8];
    int length = 0;
    if (event->unicode && !(event->modifiers & (GMOD_CONTROL | GMOD_ALT))) {
        /* encode the produced character as UTF-8 (1..4 bytes) */
        uint32_t cp = event->unicode;
        if (cp < 0x80) {
            input[0] = (char)cp;
            length = 1;
        } else if (cp < 0x800) {
            input[0] = (char)(0xc0 | (cp >> 6));
            input[1] = (char)(0x80 | (cp & 0x3f));
            length = 2;
        } else if (cp < 0x10000) {
            input[0] = (char)(0xe0 | (cp >> 12));
            input[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
            input[2] = (char)(0x80 | (cp & 0x3f));
            length = 3;
        } else {
            input[0] = (char)(0xf0 | (cp >> 18));
            input[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
            input[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
            input[3] = (char)(0x80 | (cp & 0x3f));
            length = 4;
        }
    }
    if (key == 0xff1b) {                    /* Escape */
        combo->open = false;
        combo->hovered = SIZE_MAX;
        return true;
    }
    if (key == 0xff08 || key == 0xffff) {  /* BackSpace, Delete */
        combo_backspace(combo);
        return true;
    }
    if (key == 0xff52 || key == 0xff54) {  /* Up, Down */
        size_t matches = component_combo_match_count(combo);
        if (!matches)
            return true;
        if (!combo->open) {
            combo->open = true;
            combo->hovered = key == 0xff52 ? matches - 1 : 0;
        } else if (key == 0xff52) {
            combo->hovered = combo->hovered == SIZE_MAX || combo->hovered == 0
                ? matches - 1 : combo->hovered - 1;
        } else {
            combo->hovered = combo->hovered == SIZE_MAX ||
                             combo->hovered + 1 >= matches
                ? 0 : combo->hovered + 1;
        }
        return true;
    }
    if (key == 0xff0d || key == 0xff8d) {  /* Return, KP_Enter */
        size_t matches = component_combo_match_count(combo);
        if (matches)
            component_combo_choose(combo, component_combo_match_at(combo,
                combo->hovered < matches ? combo->hovered : 0));
        return true;
    }
    if (length > 0) {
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
