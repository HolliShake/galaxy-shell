/*
 * grid.icon.c — pure-C 10x10 bitmap for the shared menu/launcher glyph.
 */
#include "icons.h"

static const unsigned short s_grid_rows[10] = {
    0x333, 0x333, 0x000, 0x000, 0x333,
    0x333, 0x000, 0x000, 0x333, 0x333
};

/* Scale the mask as Cairo paths so arbitrary bitmap sizes get smooth edges. */
void icon_bitmap_draw(Window w, int x, int y, int size,
                      const InternalIconBitmap *bitmap, GalaxyColor color)
{
    if (size < 1 || !bitmap || bitmap->width < 1 || bitmap->width > 16 ||
            bitmap->height < 1 || !bitmap->rows)
        return;

    cairo_t *context = gdraw_context(w);
    if (!context)
        return;

    cairo_save(context);
    cairo_translate(context, x, y);
    cairo_scale(context, (double)size / bitmap->width,
                (double)size / bitmap->height);
    for (int row = 0; row < bitmap->height; row++) {
        int col = 0;
        while (col < bitmap->width) {
            while (col < bitmap->width &&
                   !(bitmap->rows[row] & (1u << (bitmap->width - 1 - col))))
                col++;
            int start = col;
            while (col < bitmap->width &&
                   (bitmap->rows[row] & (1u << (bitmap->width - 1 - col))))
                col++;
            if (col > start)
                cairo_rectangle(context, start, row, col - start, 1);
        }
    }
    gdraw_source(context, color);
    cairo_fill(context);
    cairo_restore(context);
}

void icon_grid_draw(Window w, int x, int y, int size, GalaxyColor color)
{
    static const InternalIconBitmap bitmap = { 10, 10, s_grid_rows };
    icon_bitmap_draw(w, x, y, size, &bitmap, color);
}

/* Draw the shared launcher tile and center its resizable grid bitmap. */
void icon_launcher_draw(Window w, int x, int y, int size, int radius)
{
    if (size < 1)
        return;

    gdraw_round_rect(w, theme_color(PAL_PRIMARY_CONTAINER), (GalaxyColor){0},
                     x, y, size, size, radius);

    int dot = size / 10;
    if (dot < 1)
        dot = 1;
    int gap = dot;
    if (3 * dot + 2 * gap > size)
        gap = 0;
    if (3 * dot > size)
        dot = size / 3;
    int grid_size = 3 * dot + 2 * gap;
    if (grid_size > 0) {
        int grid_x = x + (size - grid_size) / 2;
        int grid_y = y + (size - grid_size) / 2;
        icon_grid_draw(w, grid_x, grid_y, grid_size, theme_color(PAL_PRIMARY));
    }
}
