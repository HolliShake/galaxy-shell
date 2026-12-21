/*
 * choice_group.c — Material 3 filter chips.
 *
 * M3 anatomy: 8dp corners, a 1px outline on unselected chips, and the
 * selected chip as a secondary container with a LEADING CHECKMARK and
 * the label in the on-container color.  Chip height comes from the
 * caller (the Settings rows); the checkmark rescales with it.
 */
#include "components_internal.h"
#include <limits.h>

enum { CHOICE_PAD_X = 7, CHOICE_GAP = 6, CHOICE_MARK_W = 14 };

static int choice_width(GFont *font, const char *label, bool selected)
{
    int width = text_width(font, label);
    if (width < 0 || width > INT_MAX - CHOICE_PAD_X * 2)
        return -1;
    /* the selected chip leads with a checkmark + its gap */
    if (selected && width > INT_MAX - CHOICE_PAD_X * 2 - CHOICE_MARK_W)
        return -1;
    return width + CHOICE_PAD_X * 2 + (selected ? CHOICE_MARK_W : 0);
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

    GFont *font = font_get(FONT_PANEL_BOLD);
    int width = 0;
    for (size_t i = 0; i < option_count; i++) {
        int option_w = choice_width(font, options[i], i == selected);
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

/*
 * galaxy_choice_group_measure() — the total width the chips for
 * <options> would occupy (pads and gaps included), or -1 when it
 * cannot be computed.  Lets a caller decide BEFORE laying a group out
 * whether the chips fit beside their label or need a line of their own
 * (the Settings "Backdrop" row is the case that needs the second
 * line: four chips do not fit next to any label).  Measured with the
 * <selected> chip carrying its leading checkmark, so the row never
 * reflows when the selection moves.
 */
int galaxy_choice_group_measure(const char *const *options,
                                size_t option_count)
{
    if (!options || option_count == 0)
        return -1;
    GFont *font = font_get(FONT_PANEL_BOLD);
    int width = 0;
    for (size_t i = 0; i < option_count; i++) {
        int option_w = choice_width(font, options[i], i == 0);
        if (option_w < 0)
            return -1;
        if (width > INT_MAX - option_w)
            return -1;
        width += option_w;
        if (i + 1 < option_count) {
            if (width > INT_MAX - CHOICE_GAP)
                return -1;
            width += CHOICE_GAP;
        }
    }
    return width;
}

/*
 * galaxy_choice_group_init_left() — the left-anchored variant of
 * galaxy_choice_group_init: the group starts at <x> instead of ending
 * at <right>.  Used for chips that got a whole line of their own.
 */
bool galaxy_choice_group_init_left(GalaxyChoiceGroup *group, int x, int y,
                                    int h, const char *const *options,
                                    size_t option_count, size_t selected)
{
    if (!group)
        return false;
    *group = (GalaxyChoiceGroup){0};
    if (!options || option_count == 0 || h < 2 || x < 0 ||
            selected >= option_count ||
            !component_options_valid(options, option_count, h))
        return false;

    int width = galaxy_choice_group_measure(options, option_count);
    if (width < 0)
        return false;

    *group = (GalaxyChoiceGroup){
        .x = x,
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

    GFont *font = font_get(FONT_PANEL_BOLD);
    int x = group->x;
    GalaxyCairo canvas;
    bool drawing = galaxy_cairo_begin(&canvas, window);
    for (size_t i = 0; i < group->option_count; i++) {
        int width = choice_width(font, group->options[i], i == group->selected);
        if (width < 1)
            continue;
        if (drawing) {
            if (i == group->selected) {
                /* selected: secondary container, no outline (M3) */
                galaxy_cairo_fill_rounded(canvas.context,
                                          pal(PAL_PRIMARY_CONTAINER),
                                          x, group->y, width, group->h,
                                          COMPONENT_CORNER_S);
            } else {
                /* unselected: transparent chip, 1px outline (M3) */
                galaxy_cairo_stroke_rounded(
                    canvas.context, pal_alpha(PAL_FRAME, 0x90),
                    x, group->y, width, group->h, COMPONENT_CORNER_S, 1);
            }
        }
        x += width + CHOICE_GAP;
    }
    if (drawing)
        galaxy_cairo_end(&canvas);

    x = group->x;
    for (size_t i = 0; i < group->option_count; i++) {
        int width = choice_width(font, group->options[i], i == group->selected);
        if (width < 1)
            continue;
        bool selected = i == group->selected;
        /* the leading checkmark inside the selected chip */
        if (selected && drawing)
            component_draw_checkmark(canvas.context,
                                     x + CHOICE_PAD_X + 4,
                                     group->y + group->h / 2.0, 8,
                                     pal(PAL_ON_PRIMARY));
        XRenderColor color = selected
            ? pal(PAL_ON_PRIMARY) : pal(PAL_TEXT_DIM);
        draw_text(window, font,
                  x + CHOICE_PAD_X + (selected ? CHOICE_MARK_W : 0),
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

    GFont *font = font_get(FONT_PANEL_BOLD);
    int option_x = group->x;
    for (size_t i = 0; i < group->option_count; i++) {
        int width = choice_width(font, group->options[i], i == group->selected);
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
