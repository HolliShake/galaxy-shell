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

    win_rounded(w, pal_icon_fallback(index), rc8(0, 0, 0, 0x30),
                x, y, size, size, size / 4);
    const char *initial = name ? name : "";
    while (*initial == ' ')
        initial++;
    char tile[2] = {
        (char)toupper((unsigned char)(*initial ? *initial : '?')), '\0'
    };
    XftFont *font = font_get(FONT_LAUNCH_BOLD);
    if (font)
        draw_text(w, font, x + size / 2 - text_width(font, tile) / 2,
                  y + (size - font->height) / 2 + font->ascent,
                  tile, pal(PAL_BG));
}
