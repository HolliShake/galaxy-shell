/*
 * fallback.icon.c — letter-tile fallback for taskbar apps without icons.
 */
#include "icons.h"
#include <ctype.h>

/* Draw a colored initial tile when a taskbar client has no app icon. */
void icon_fallback_draw(Window w, int x, int y, int size, unsigned index,
                        const char *name)
{
    if (size < 1)
        return;

    gdraw_round_rect(w, theme_icon_fallback(index),
                     gcolor(0, 0, 0, 0x30), x, y, size, size, size / 4);
    const char *initial = name ? name : "";
    while (*initial == ' ')
        initial++;
    char tile[2] = {
        (char)toupper((unsigned char)(*initial ? *initial : '?')), '\0'
    };
    GFont *font = gfont_get(FONT_LAUNCH_BOLD);
    if (font)
        gdraw_text(w, font, x + size / 2 - gfont_text_width(font, tile) / 2,
                   y + (size - gfont_height(font)) / 2 + gfont_ascent(font),
                   tile, theme_color(PAL_BG));
}
