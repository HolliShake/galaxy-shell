/*
 * choice_group.c — reusable row of selectable option chips.
 */
#include "components_internal.h"
#include <limits.h>

enum { CHOICE_PAD_X = 7, CHOICE_GAP = 6 };

static int choice_width(XftFont *font, const char *label)
{
    int width = text_width(font, label);
    if (width < 0 || width > INT_MAX - CHOICE_PAD_X * 2)
        return -1;
    return width + CHOICE_PAD_X * 2;
}

bool galaxy_choice_group_init(GalaxyChoiceGroup *group, int right, int y, int h,
                              const char *const *options, size_t option_count,
                              size_t selected)
{
    if (!group)
        return false;
    *group = (GalaxyChoiceGroup){0};
    if (!options || option_count == 0 || h < 2 ||
            selected >= option_count ||
            !component_options_valid(options, option_count, h))
        return false;

    XftFont *font = font_get(FONT_PANEL_BOLD);
    int width = 0;
    for (size_t i = 0; i < option_count; i++) {
        int option_w = choice_width(font, options[i]);
        if (option_w < 0 || option_w > INT_MAX - width)
            return false;
        width += option_w;
        if (i + 1 < option_count) {
            if (width > INT_MAX - CHOICE_GAP)
                return false;
            width += CHOICE_GAP;
        }
    }
    if (right < INT_MIN + width)
        return false;

    *group = (GalaxyChoiceGroup){
        .x = right - width,
        .y = y,
        .w = width,
        .h = h,
        .options = options,
        .option_count = option_count,
        .selected = selected,
    };
    return true;
}

void galaxy_choice_group_draw(Window window, const GalaxyChoiceGroup *group)
{
    if (!group || group->w < 1 || group->h < 2 ||
            !group->options || !group->option_count)
        return;

    XftFont *font = font_get(FONT_PANEL_BOLD);
    int x = group->x;
    GalaxyCairo canvas;
    bool drawing = galaxy_cairo_begin(&canvas, window);
    for (size_t i = 0; i < group->option_count; i++) {
        int width = choice_width(font, group->options[i]);
        if (width < 1)
            continue;
        if (drawing) {
            if (i == group->selected) {
                galaxy_cairo_fill_rounded(canvas.context,
                                          pal(PAL_PRIMARY_CONTAINER),
                                          x, group->y, width, group->h, 10);
            } else {
                galaxy_cairo_stroke_rounded(
                    canvas.context, pal_alpha(PAL_FRAME, 0x90),
                    x, group->y, width, group->h, 10, 1);
            }
        }
        x += width + CHOICE_GAP;
    }
    if (drawing)
        galaxy_cairo_end(&canvas);

    x = group->x;
    for (size_t i = 0; i < group->option_count; i++) {
        int width = choice_width(font, group->options[i]);
        if (width < 1)
            continue;
        XRenderColor color = i == group->selected
            ? pal(PAL_ON_PRIMARY) : pal(PAL_TEXT_DIM);
        draw_text(window, font, x + CHOICE_PAD_X,
                  component_text_baseline(font, group->y, group->h),
                  group->options[i], color);
        x += width + CHOICE_GAP;
    }
}

bool galaxy_choice_group_hit(const GalaxyChoiceGroup *group, int x, int y,
                             size_t *selected)
{
    if (!group || !selected || !group->options ||
            !component_inside(x, y, group->x, group->y, group->w, group->h))
        return false;

    XftFont *font = font_get(FONT_PANEL_BOLD);
    int option_x = group->x;
    for (size_t i = 0; i < group->option_count; i++) {
        int width = choice_width(font, group->options[i]);
        if (width < 1)
            continue;
        if (x >= option_x && x < option_x + width) {
            *selected = i;
            return true;
        }
        option_x += width + CHOICE_GAP;
    }
    return false;
}
