/*
 * fps.c — measured compositor frame rate for the panel's right segment.
 */
#include "applets.h"

static void label(char *text, size_t size)
{
    snprintf(text, size, "%d FPS", compositor_render_fps());
}

static int measure(char *text, size_t size)
{
    label(text, size);
    GFont *font = gfont_get(FONT_CLOCK);
    int label_width = gfont_text_width(font, text);
    int max_width = gfont_text_width(font, "999 FPS");
    return (label_width > max_width ? label_width : max_width)
           + 2 * applet_status_pad();
}

int applet_fps_width(void)
{
    char text[16];
    return measure(text, sizeof text);
}

int applet_fps_draw(Window w, int x)
{
    char text[16];
    int width = measure(text, sizeof text);
    int H = panel_height();

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, PAL_AQUA, true, true);
        GFont *font = gfont_get(FONT_CLOCK);
        gdraw_text(w, font, x + applet_status_pad(),
                   applet_status_baseline(font, 0, H), text,
                   applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, PAL_AQUA);
        gdraw_text(w, gfont_get(FONT_CLOCK), x + 10, H / 2 + 5, text,
                   theme_color(PAL_AQUA));
    }
    return x + width;
}
