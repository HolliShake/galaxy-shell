/*
 * title.c — the focused-window title applet (Applets/).
 *
 * Shows the name of the focused window, centered in the panel's center
 * segment; when nothing is focused it shows the shell wordmark
 * instead.  The segment layout hands the applet its box through
 * panel_center_box(): the title centers inside it and truncates (from
 * the right) when the box is too narrow, so it can never slide under
 * the left or right segments.  Display-only: no hit/click.
 */
#include "applets.h"

/* The title being shown; cached so width() and draw() agree exactly. */
static char s_title[192];

/* Return the current title (focused client or the shell wordmark). */
static const char *current_title(void)
{
    const char *t = g_focused ? g_focused->name
                              : GALAXY_NAME " — galaxy desktop";
    snprintf(s_title, sizeof s_title, "%s", t);
    return s_title;
}

int applet_title_width(void)
{
    XftFont *f = font_get(FONT_PANEL);
    return text_width(f, current_title()) + 16;   /* breathing room */
}

/*
 * applet_title_draw() — paint the title centered in the center box.
 *
 * The center segment's box comes from panel_center_box(); the text is
 * truncated from the right until it fits, so the three segments can
 * never collide regardless of title length.  Consumes no cursor —
 * the box owns the geometry, not the cursor threading.
 */
int applet_title_draw(Window w, int x)
{
    int H = panel_height();                  /* panel height, for centering */

    const char *title = current_title();
    XftFont *f = font_get(FONT_PANEL);

    int bx, bw;
    panel_center_box(&bx, &bw);              /* the center segment's box */

    /* center inside the box, clamp to its edges */
    int tw = text_width(f, title);
    int tx = bx + (bw - tw) / 2;
    if (tx < bx)
        tx = bx;

    if (tw > bw) {
        /* truncate from the right until the remainder fits the box */
        char buf[192];
        snprintf(buf, sizeof buf, "%s", title);
        while (*buf && text_width(f, buf) > bw)
            buf[strlen(buf) - 1] = '\0';
        draw_text(w, f, bx, H / 2 + 4, buf,
                  g_focused ? pal(PAL_TEXT) : pal(PAL_TEXT_DIM));
    } else {
        draw_text(w, f, tx, H / 2 + 4, title,
                  g_focused ? pal(PAL_TEXT) : pal(PAL_TEXT_DIM));
    }
    return x;                                /* consumes no cursor space */
}
