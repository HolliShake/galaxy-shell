/*
 * title.c — the focused-window title applet (Applets/).
 *
 * Shows the name of the focused window, centered on the screen; when
 * nothing is focused it shows the shell wordmark instead.  The title is
 * truncated (from the right) when it would collide with the pills on the
 * left or the tray/clock on the right.  Display-only: no hit/click.
 */
#include "applets.h"

/*
 * applet_title_draw() — paint the centered title.
 *
 * <x> is the cursor where the pills ended; it is used as the left clamp
 * so a long title never slides under them.  The right side keeps a
 * 440 px reserve for the status group (sysmon, netstatus, audio,
 * battery, the tray and the clock).  Consumes no space — the
 * returned cursor is the incoming one (the tray/clock applets position
 * themselves from the screen width instead).
 */
int applet_title_draw(Window w, int x)
{
    int H = panel_height();                  /* panel height, for centering */

    /* focused client's name, or the shell wordmark when nothing is focused */
    const char *title = g_focused ? g_focused->name : GALAXY_NAME " — galaxy desktop";
    XftFont *f = font_get(FONT_PANEL);

    /* center on the screen, but never left of the pills + 20 px margin */
    int tx = sw / 2 - text_width(f, title) / 2;
    if (tx < x + 20)
        tx = x + 20;

    /* usable width before the right-side reserve must be sane; the
     * reserve clears the whole status group (sysmon .. clock) */
    int maxw = sw - 440 - tx - 20;
    if (maxw > 40) {
        /* truncate from the right until the remainder fits maxw */
        char buf[192];
        snprintf(buf, sizeof buf, "%s", title);
        while (*buf && text_width(f, buf) > maxw)
            buf[strlen(buf) - 1] = '\0';

        draw_text(w, f, tx, H / 2 + 4, buf,
                  g_focused ? pal(PAL_TEXT) : pal(PAL_TEXT_DIM));
    }
    return x;                                /* consumes no panel space */
}
