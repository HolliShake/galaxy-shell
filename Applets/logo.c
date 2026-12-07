/*
 * logo.c — the GALAXY logo applet (Applets/).
 *
 * The leftmost element of the panel: a twin-star diamond pair plus the
 * letterspaced "GALAXY" wordmark.  The whole logo area doubles as the
 * launcher button — a left click opens/closes the run dialog.
 */
#include "applets.h"

/* Hit rectangle for the launcher button, in panel-local coordinates.
 * Refreshed by every draw so clicks always match what is on screen. */
static int s_hit_x, s_hit_w;

/*
 * draw_letterspaced() — helper: render a string one character at a time
 * with <extra> pixels of letter-spacing between glyphs.  Xft has no
 * built-in tracking, so each glyph is measured (text_width) and the pen
 * advances by glyph width + spacing.
 */
static void draw_letterspaced(Window w, XftFont *f, int x, int y,
                              const char *s, int extra, XRenderColor c)
{
    /* Loop over the string one character at a time.  This assumes the
     * wordmark is plain ASCII; the logo never renders other scripts. */
    for (const char *p = s; *p; p++) {
        char one[2] = { *p, 0 };             /* current glyph as a C string */
        draw_text(w, f, x, y, one, c);
        x += text_width(f, one) + extra;     /* advance pen: width + tracking */
    }
}

/*
 * applet_logo_draw() — paint the twin star and the wordmark.
 *
 * Ignores the incoming cursor: the logo is pinned to a fixed 18 px inset
 * so the panel edge never collides with the diamonds.  Records the hit
 * rectangle (starting at panel x = 0, giving the empty margin a generous
 * click target) and returns the cursor past the wordmark plus the 26 px
 * gap that separates it from the workspace pills.
 */
int applet_logo_draw(Window w, int x)
{
    (void)x;                                 /* fixed left inset, see above */
    int H = GALAXY_PANEL_H;                  /* panel height, for centering */

    int lx = 18;                             /* left inset of the wordmark */
    /* twin star: big cyan diamond + small violet companion above-right */
    win_diamond(w, lx + 5, H / 2, 6, pal(PAL_PRIMARY));
    win_diamond(w, lx + 16, H / 2 - 6, 3, pal(PAL_SECONDARY));
    draw_letterspaced(w, font_get(FONT_PANEL_BOLD), lx + 30, H / 2 + 5,
                      "GALAXY", 3, pal(PAL_TEXT));

    /* the entire logo zone (including the inset) is the launcher button */
    s_hit_x = 0;
    s_hit_w = lx + 30 + 52;
    return s_hit_w + 26;                     /* width + gap to the pills */
}

/*
 * applet_logo_hit() — did a click land on the launcher button?
 * px is the panel-local x coordinate of the press.
 */
bool applet_logo_hit(int px)
{
    return px >= s_hit_x && px <= s_hit_x + s_hit_w;
}

/*
 * applet_logo_click() — toggle the launcher overlay open/closed.
 */
void applet_logo_click(void)
{
    launcher_toggle();
}
