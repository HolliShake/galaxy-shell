/*
 * select.c — Material 3 exposed dropdown (single choice).
 *
 * M3 anatomy: the field is an outlined 12dp-corner surface with a
 * trailing dropdown arrow; the open menu is an elevated
 * surface-container (no outline — elevation replaces it) whose rows
 * carry a LEADING CHECKMARK on the selected entry and a hover state
 * layer, exactly like M3 menu specs.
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
                                  COMPONENT_CORNER_M);
        galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_FRAME), select->x,
                                    select->y, select->w, select->h,
                                    COMPONENT_CORNER_M, 1);
        if (select->open && select->option_count) {
            int menu_y = select->y + select->h + COMPONENT_MENU_GAP;
            int menu_h = (int)select->option_count * select->h +
                         COMPONENT_MENU_PAD * 2;
            /* elevated menu: opaque surface, no outline (M3) */
            galaxy_cairo_fill_rounded(canvas.context,
                                      pal_alpha(PAL_FRAME_BG, 0xff),
                                      select->x, menu_y, select->w, menu_h,
                                      COMPONENT_CORNER_M);
            for (size_t i = 0; i < select->option_count; i++) {
                int row_y = menu_y + COMPONENT_MENU_PAD + (int)i * select->h;
                XRenderColor row = rc8(0, 0, 0, 0);
                if (i == select->selected)
                    row = pal(PAL_PRIMARY_CONTAINER);
                else if (i == select->hovered)
                    row = component_state_layer(pal_alpha(PAL_FRAME_BG, 0xff),
                                                pal(PAL_TEXT), 0x1f);
                if (row.alpha)
                    galaxy_cairo_fill_rounded(canvas.context, row,
                                              select->x + 3, row_y,
                                              select->w - 6, select->h,
                                              COMPONENT_CORNER_XS);
                if (i == select->selected)
                    component_draw_checkmark(canvas.context,
                                             select->x + 16,
                                             row_y + select->h / 2.0, 9,
                                             pal(PAL_ON_PRIMARY));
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
        /* the selected row's label starts after its leading checkmark */
        int lead = i == select->selected ? 12 : 0;
        component_draw_label(window, select->options[i],
                             select->x + 8 + lead, row_y,
                             select->w - 16 - lead, select->h,
                             i == select->selected ? pal(PAL_ON_PRIMARY)
                                                   : pal(PAL_TEXT));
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
