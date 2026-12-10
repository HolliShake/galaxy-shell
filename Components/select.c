/*
 * select.c — single-choice select field and popup.
 */
#include "components_internal.h"

bool galaxy_select_init(GalaxySelect *select, int x, int y, int w, int h,
                        const char *const *options, size_t option_count,
                        size_t selected)
{
    if (!select || w < 2 || h < 2 ||
        !component_options_valid(options, option_count, h) ||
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
    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, window)) {
        galaxy_cairo_fill_rounded(canvas.context, pal_alpha(PAL_FRAME_BG, 0xe8),
                                  select->x, select->y, select->w, select->h,
                                  component_shape_radius(select->h));
        galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_FRAME), select->x,
                                    select->y, select->w, select->h,
                                    component_shape_radius(select->h), 1);
        if (select->open && select->option_count) {
            int menu_y = select->y + select->h + COMPONENT_MENU_GAP;
            int menu_h = (int)select->option_count * select->h +
                         COMPONENT_MENU_PAD * 2;
            galaxy_cairo_fill_rounded(canvas.context,
                                      pal_alpha(PAL_FRAME_BG, 0xf2),
                                      select->x, menu_y, select->w, menu_h, 10);
            galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_FRAME),
                                        select->x, menu_y, select->w, menu_h,
                                        10, 1);
            for (size_t i = 0; i < select->option_count; i++) {
                int row_y = menu_y + COMPONENT_MENU_PAD + (int)i * select->h;
                if (i == select->selected || i == select->hovered)
                    galaxy_cairo_fill_rounded(canvas.context,
                                              pal_alpha(PAL_PRIMARY_CONTAINER,
                                                        0xd8),
                                              select->x + 3, row_y,
                                              select->w - 6, select->h,
                                              component_shape_radius(select->h));
            }
        }
        component_draw_chevron(canvas.context,
                               select->x + select->w - 16,
                               select->y + select->h / 2,
                               7, select->open, pal(PAL_TEXT_DIM));
        galaxy_cairo_end(&canvas);
    }
    component_draw_label(window, label, select->x + 8, select->y,
                         select->w - 32, select->h, pal(PAL_TEXT));
    if (!select->open || !select->option_count)
        return;

    int menu_y = select->y + select->h + COMPONENT_MENU_GAP;
    for (size_t i = 0; i < select->option_count; i++) {
        int row_y = menu_y + COMPONENT_MENU_PAD + (int)i * select->h;
        component_draw_label(window, select->options[i], select->x + 8, row_y,
                             select->w - 16, select->h, pal(PAL_TEXT));
    }
}

bool galaxy_select_pointer(GalaxySelect *select, int x, int y)
{
    if (!select)
        return false;
    if (component_inside(x, y, select->x, select->y, select->w, select->h)) {
        select->open = !select->open;
        select->hovered = SIZE_MAX;
        return true;
    }
    if (!select->open)
        return false;

    int menu_y = select->y + select->h + COMPONENT_MENU_GAP + COMPONENT_MENU_PAD;
    for (size_t i = 0; i < select->option_count; i++) {
        int row_y = menu_y + (int)i * select->h;
        if (component_inside(x, y, select->x, row_y, select->w, select->h)) {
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
