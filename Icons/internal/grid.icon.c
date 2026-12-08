/*
 * grid.icon.c — pure-C 10x10 bitmap for the shared menu/launcher glyph.
 */
#include "icons.h"

static const unsigned short s_grid_rows[10] = {
    0x333, 0x333, 0x000, 0x000, 0x333,
    0x333, 0x000, 0x000, 0x333, 0x333
};

enum {
    ICON_AA_GRID = 4,
    ICON_AA_FULL = ICON_AA_GRID * ICON_AA_GRID
};

static unsigned bitmap_pixel_coverage(const InternalIconBitmap *bitmap,
                                      int size, int x, int y)
{
    unsigned covered = 0;
    for (int sy = 0; sy < ICON_AA_GRID; sy++) {
        int source_y = (int)(((int64_t)y * ICON_AA_GRID + sy) *
                             bitmap->height / ((int64_t)size * ICON_AA_GRID));
        unsigned short row = bitmap->rows[source_y];
        for (int sx = 0; sx < ICON_AA_GRID; sx++) {
            int source_x = (int)(((int64_t)x * ICON_AA_GRID + sx) *
                                 bitmap->width /
                                 ((int64_t)size * ICON_AA_GRID));
            if (row & (1u << (bitmap->width - 1 - source_x)))
                covered++;
        }
    }
    return covered;
}

static XRenderColor bitmap_coverage_color(XRenderColor color, unsigned coverage)
{
    return (XRenderColor){
        (unsigned short)(((unsigned int)color.red * coverage + ICON_AA_FULL / 2)
                         / ICON_AA_FULL),
        (unsigned short)(((unsigned int)color.green * coverage + ICON_AA_FULL / 2)
                         / ICON_AA_FULL),
        (unsigned short)(((unsigned int)color.blue * coverage + ICON_AA_FULL / 2)
                         / ICON_AA_FULL),
        (unsigned short)(((unsigned int)color.alpha * coverage + ICON_AA_FULL / 2)
                         / ICON_AA_FULL)
    };
}

static void bitmap_fill_edge(Window w, XRenderColor color,
                             int x, int y, int width)
{
    Picture picture = win_pic(w);
    if (picture)
        XRenderFillRectangle(dpy, PictOpOver, picture, &color,
                             x, y, (unsigned)width, 1);
}

/* Scale row masks with subpixel coverage so curved and diagonal edges blend smoothly. */
void icon_bitmap_draw(Window w, int x, int y, int size,
                      const InternalIconBitmap *bitmap, XRenderColor color)
{
    if (size < 1 || !bitmap || bitmap->width < 1 || bitmap->width > 16 ||
            bitmap->height < 1 || !bitmap->rows)
        return;

    for (int row = 0; row < size; row++) {
        int start = 0;
        while (start < size) {
            unsigned coverage = bitmap_pixel_coverage(bitmap, size, start, row);
            int end = start + 1;
            while (end < size &&
                    bitmap_pixel_coverage(bitmap, size, end, row) == coverage)
                end++;

            if (coverage == ICON_AA_FULL) {
                win_fill(w, color, x + start, y + row, end - start, 1);
            } else if (coverage) {
                XRenderColor edge = bitmap_coverage_color(color, coverage);
                bitmap_fill_edge(w, edge, x + start, y + row, end - start);
            }
            start = end;
        }
    }
}

void icon_grid_draw(Window w, int x, int y, int size, XRenderColor color)
{
    static const InternalIconBitmap bitmap = { 10, 10, s_grid_rows };
    icon_bitmap_draw(w, x, y, size, &bitmap, color);
}

/* Draw the shared launcher tile and center its resizable grid bitmap. */
void icon_launcher_draw(Window w, int x, int y, int size, int radius)
{
    if (size < 1)
        return;

    win_rounded(w, pal(PAL_PRIMARY_CONTAINER), rc8(0, 0, 0, 0),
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
        icon_grid_draw(w, grid_x, grid_y, grid_size, pal(PAL_PRIMARY));
    }
}