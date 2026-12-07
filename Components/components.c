/*
 * components.c — reusable Material controls for GalaxyShell windows.
 *
 * Buttons, single-choice selects and editable comboboxes use the
 * shared theme primitives and leave window/event ownership to callers.
 */
#include "galaxy/components.h"
#include <ctype.h>
#include <limits.h>

#define MENU_GAP 4
#define MENU_PAD 4

static bool inside(int x, int y, int rx, int ry, int rw, int rh)
{
    return rw > 0 && rh > 0 && x >= rx && x < rx + rw &&
           y >= ry && y < ry + rh;
}

static int shape_radius(int h)
{
    int radius = h / 2;
    return radius < 14 ? radius : 14;
}

static void draw_label(Window window, const char *text, int x, int y,
                       int w, int h, XRenderColor color)
{
    if (!text || w < 1 || h < 1)
        return;
    XftFont *font = font_get(FONT_PANEL);
    int maxw = w - 12;
    if (maxw < 1)
        maxw = 1;
    char shown[256];
    size_t length = strlen(text);
    if (length >= sizeof shown)
        length = sizeof shown - 1;
    while (length && ((unsigned char)text[length] & 0xc0) == 0x80)
        length--;
    memcpy(shown, text, length);
    shown[length] = '\0';
    while (length && text_width(font, shown) > maxw) {
        length--;
        while (length && ((unsigned char)shown[length] & 0xc0) == 0x80)
            length--;
        shown[length] = '\0';
    }
    int tx = x + (w - text_width(font, shown)) / 2;
    draw_text(window, font, tx, y + h / 2 + 4, shown, color);
}

static bool options_valid(const char *const *options, size_t count, int row_h)
{
    if (count && !options)
        return false;
    if (row_h < 1 || count > (size_t)(INT_MAX - MENU_PAD * 2) / (size_t)row_h)
        return false;
    for (size_t i = 0; i < count; i++)
        if (!options[i])
            return false;
    return true;
}

static bool contains_folded(const char *text, const char *query)
{
    if (!query || !*query)
        return true;
    for (const char *start = text; *start; start++) {
        const unsigned char *a = (const unsigned char *)start;
        const unsigned char *b = (const unsigned char *)query;
        while (*a && *b && tolower(*a) == tolower(*b)) {
            a++;
            b++;
        }
        if (!*b)
            return true;
    }
    return false;
}

static bool combo_matches(const GalaxyComboBox *combo, size_t index)
{
    return contains_folded(combo->options[index], combo->text);
}

static size_t combo_match_count(const GalaxyComboBox *combo)
{
    size_t count = 0;
    for (size_t i = 0; i < combo->option_count; i++)
        if (combo_matches(combo, i))
            count++;
    return count;
}

static size_t combo_match_at(const GalaxyComboBox *combo, size_t row)
{
    for (size_t i = 0; i < combo->option_count; i++) {
        if (combo_matches(combo, i) && row-- == 0)
            return i;
    }
    return SIZE_MAX;
}

static void combo_choose(GalaxyComboBox *combo, size_t index)
{
    if (index >= combo->option_count)
        return;
    galaxy_combobox_set_text(combo, combo->options[index]);
    combo->selected = index;
    combo->open = false;
    combo->hovered = SIZE_MAX;
}

void galaxy_button_draw(Window window, const GalaxyButton *button)
{
    if (!button || button->w < 2 || button->h < 2)
        return;

    XRenderColor fill = rc8(0, 0, 0, 0);
    XRenderColor border = rc8(0, 0, 0, 0);
    XRenderColor text = pal(PAL_TEXT);
    int radius = shape_radius(button->h);

    if (button->disabled) {
        text = pal_alpha(PAL_TEXT_DIM, 0xa0);
        if (button->variant == GALAXY_BUTTON_OUTLINED)
            border = pal_alpha(PAL_FRAME, 0x70);
    } else {
        bool emphasized = button->hovered || button->pressed;
        switch (button->variant) {
        case GALAXY_BUTTON_FILLED:
            fill = emphasized ? pal(PAL_CYAN) : pal(PAL_PRIMARY_CONTAINER);
            text = emphasized ? pal(PAL_TEXT) : pal(PAL_ON_PRIMARY);
            break;
        case GALAXY_BUTTON_TONAL:
            fill = emphasized ? pal_alpha(PAL_CYAN, 0x38) : pal(PAL_PANEL);
            text = pal(PAL_TEXT);
            break;
        case GALAXY_BUTTON_OUTLINED:
            fill = emphasized ? pal_alpha(PAL_CYAN, 0x20) : rc8(0, 0, 0, 0);
            border = pal(PAL_FRAME);
            break;
        case GALAXY_BUTTON_TEXT:
            fill = emphasized ? pal_alpha(PAL_CYAN, 0x20) : rc8(0, 0, 0, 0);
            text = pal(PAL_CYAN);
            break;
        }
    }

    win_rounded(window, fill, border, button->x, button->y,
                button->w, button->h, radius);
    draw_label(window, button->label, button->x, button->y,
               button->w, button->h, text);
}

bool galaxy_button_hit(const GalaxyButton *button, int x, int y)
{
    return button && !button->disabled &&
           inside(x, y, button->x, button->y, button->w, button->h);
}

bool galaxy_select_init(GalaxySelect *select, int x, int y, int w, int h,
                        const char *const *options, size_t option_count,
                        size_t selected)
{
    if (!select || w < 2 || h < 2 ||
        !options_valid(options, option_count, h) ||
        (selected != SIZE_MAX && selected >= option_count))
        return false;
    *select = (GalaxySelect){
        .x = x, .y = y, .w = w, .h = h,
        .options = options, .option_count = option_count,
        .selected = selected, .hovered = SIZE_MAX,
    };
    return true;
}

void galaxy_select_draw(Window window, const GalaxySelect *select)
{
    if (!select || select->w < 2 || select->h < 2)
        return;

    const char *label = select->selected < select->option_count
        ? select->options[select->selected] : "";
    win_rounded(window, pal_alpha(PAL_FRAME_BG, 0xe8), pal(PAL_FRAME),
                select->x, select->y, select->w, select->h,
                shape_radius(select->h));
    draw_label(window, label, select->x + 8, select->y,
               select->w - 32, select->h, pal(PAL_TEXT));
    draw_text(window, font_get(FONT_PANEL), select->x + select->w - 20,
              select->y + select->h / 2 + 4, "v", pal(PAL_TEXT_DIM));

    if (!select->open || !select->option_count)
        return;

    int menu_y = select->y + select->h + MENU_GAP;
    int menu_h = (int)select->option_count * select->h + MENU_PAD * 2;
    win_rounded(window, pal_alpha(PAL_FRAME_BG, 0xf2), pal(PAL_FRAME),
                select->x, menu_y, select->w, menu_h, 10);
    for (size_t i = 0; i < select->option_count; i++) {
        int row_y = menu_y + MENU_PAD + (int)i * select->h;
        if (i == select->selected || i == select->hovered)
            win_rounded(window, pal_alpha(PAL_PRIMARY_CONTAINER, 0xd8),
                        rc8(0, 0, 0, 0), select->x + 3, row_y,
                        select->w - 6, select->h, shape_radius(select->h));
        draw_label(window, select->options[i], select->x + 8, row_y,
                   select->w - 16, select->h, pal(PAL_TEXT));
    }
}

bool galaxy_select_pointer(GalaxySelect *select, int x, int y)
{
    if (!select)
        return false;
    if (inside(x, y, select->x, select->y, select->w, select->h)) {
        select->open = !select->open;
        select->hovered = SIZE_MAX;
        return true;
    }
    if (!select->open)
        return false;

    int menu_y = select->y + select->h + MENU_GAP + MENU_PAD;
    for (size_t i = 0; i < select->option_count; i++) {
        int row_y = menu_y + (int)i * select->h;
        if (inside(x, y, select->x, row_y, select->w, select->h)) {
            select->selected = i;
            select->open = false;
            select->hovered = SIZE_MAX;
            return true;
        }
    }
    select->open = false;
    select->hovered = SIZE_MAX;
    return true;
}

bool galaxy_combobox_init(GalaxyComboBox *combo, int x, int y, int w, int h,
                          const char *const *options, size_t option_count,
                          const char *placeholder)
{
    if (!combo || w < 2 || h < 2 ||
        !options_valid(options, option_count, h))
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
    win_rounded(window, pal_alpha(PAL_FRAME_BG, 0xe8), pal(PAL_FRAME),
                combo->x, combo->y, combo->w, combo->h,
                shape_radius(combo->h));
    draw_label(window, label, combo->x + 8, combo->y,
               combo->w - 32, combo->h, label_color);
    draw_text(window, font_get(FONT_PANEL), combo->x + combo->w - 20,
              combo->y + combo->h / 2 + 4, "v", pal(PAL_TEXT_DIM));

    size_t matches = combo_match_count(combo);
    if (!combo->open || !matches)
        return;

    int menu_y = combo->y + combo->h + MENU_GAP;
    int menu_h = (int)matches * combo->h + MENU_PAD * 2;
    win_rounded(window, pal_alpha(PAL_FRAME_BG, 0xf2), pal(PAL_FRAME),
                combo->x, menu_y, combo->w, menu_h, 10);
    for (size_t row = 0; row < matches; row++) {
        size_t index = combo_match_at(combo, row);
        int row_y = menu_y + MENU_PAD + (int)row * combo->h;
        if (index == combo->selected || row == combo->hovered)
            win_rounded(window, pal_alpha(PAL_PRIMARY_CONTAINER, 0xd8),
                        rc8(0, 0, 0, 0), combo->x + 3, row_y,
                        combo->w - 6, combo->h, shape_radius(combo->h));
        draw_label(window, combo->options[index], combo->x + 8, row_y,
                   combo->w - 16, combo->h, pal(PAL_TEXT));
    }
}

bool galaxy_combobox_pointer(GalaxyComboBox *combo, int x, int y)
{
    if (!combo)
        return false;
    if (inside(x, y, combo->x, combo->y, combo->w, combo->h)) {
        combo->open = !combo->open;
        combo->hovered = SIZE_MAX;
        return true;
    }
    if (!combo->open)
        return false;

    size_t matches = combo_match_count(combo);
    int menu_y = combo->y + combo->h + MENU_GAP + MENU_PAD;
    for (size_t row = 0; row < matches; row++) {
        int row_y = menu_y + (int)row * combo->h;
        if (inside(x, y, combo->x, row_y, combo->w, combo->h)) {
            combo_choose(combo, combo_match_at(combo, row));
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
        size_t matches = combo_match_count(combo);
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
        size_t matches = combo_match_count(combo);
        if (matches)
            combo_choose(combo, combo_match_at(combo,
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
