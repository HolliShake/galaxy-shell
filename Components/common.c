/*
 * common.c — drawing, geometry and option helpers shared by Components/.
 */
#include "components_internal.h"
#include <ctype.h>
#include <limits.h>

bool component_inside(int x, int y, int rx, int ry, int rw, int rh)
{
    return rw > 0 && rh > 0 && x >= rx && x < rx + rw &&
           y >= ry && y < ry + rh;
}

int component_shape_radius(int h)
{
    int radius = h / 2;
    return radius < 14 ? radius : 14;
}

int component_text_baseline(GFont *font, int y, int h)
{
    return font
        ? y + (h - font_height(font)) / 2 + font_ascent(font)
        : y + h / 2;
}

void component_draw_label(Window window, const char *text, int x, int y,
                          int w, int h, XRenderColor color)
{
    component_draw_label_font(window, font_get(FONT_PANEL), text,
                              x, y, w, h, color);
}

void component_draw_label_font(Window window, GFont *font, const char *text,
                               int x, int y, int w, int h, XRenderColor color)
{
    if (!font || !text || w < 1 || h < 1)
        return;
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
    draw_text(window, font, tx, component_text_baseline(font, y, h),
              shown, color);
}

void component_draw_chevron(cairo_t *context, double center_x, double center_y,
                            double size, bool up, XRenderColor color)
{
    if (!context || size <= 0.0 || color.alpha == 0)
        return;
    double half = size / 2.0;
    double direction = up ? -1.0 : 1.0;
    cairo_new_path(context);
    cairo_move_to(context, center_x - half, center_y - direction * half / 2.0);
    cairo_line_to(context, center_x, center_y + direction * half / 2.0);
    cairo_line_to(context, center_x + half, center_y - direction * half / 2.0);
    galaxy_cairo_source(context, color);
    cairo_set_line_width(context, 1.5);
    cairo_stroke(context);
}

bool component_options_valid(const char *const *options, size_t count, int row_h)
{
    if (count && !options)
        return false;
    if (row_h < 1 ||
        count > (size_t)(INT_MAX - COMPONENT_MENU_PAD * 2) / (size_t)row_h)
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

bool component_combo_matches(const GalaxyComboBox *combo, size_t index)
{
    return contains_folded(combo->options[index], combo->text);
}

size_t component_combo_match_count(const GalaxyComboBox *combo)
{
    size_t count = 0;
    for (size_t i = 0; i < combo->option_count; i++)
        if (component_combo_matches(combo, i))
            count++;
    return count;
}

size_t component_combo_match_at(const GalaxyComboBox *combo, size_t row)
{
    for (size_t i = 0; i < combo->option_count; i++) {
        if (component_combo_matches(combo, i) && row-- == 0)
            return i;
    }
    return SIZE_MAX;
}

void component_combo_choose(GalaxyComboBox *combo, size_t index)
{
    if (index >= combo->option_count)
        return;
    galaxy_combobox_set_text(combo, combo->options[index]);
    combo->selected = index;
    combo->open = false;
    combo->hovered = SIZE_MAX;
}
