/*
 * clock.c — the date + clock applet (Applets/).
 *
 * The rightmost element of the panel: a bright mono time with the
 * date (weekday and day-of-month by default) in a dim body font.
 * Both strings are strftime formats from
 * galaxy.conf ([clock] date_format / time_format — the Settings GUI's
 * 12/24 h switch lives here too).  Refreshed once per second by the
 * main loop's panel_update() call.  A left click opens the full-date
 * OSD popup.
 */
#include "applets.h"

/*
 * measure() — build both strings and compute the group width
 * (date + 10 px gap + clock).  Shared by the width hook and draw();
 * measured through Pango so layout and painting agree.
 */
static int measure(char *date, size_t date_n, char *clock_s, size_t clock_n)
{
    time_t t = time(nullptr);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(date, date_n,
             cfg_str("clock.date_format", DEFAULT_CONFIG_CLOCK_DATE_FORMAT),
             &tmv);                              /* e.g. "Mon 07"      */
    strftime(clock_s, clock_n,
             cfg_str("clock.time_format", DEFAULT_CONFIG_CLOCK_TIME_FORMAT),
             &tmv);                              /* e.g. "20:15"       */

    int dw = gfont_text_width(gfont_get(FONT_PANEL), date) + 10;
    int cw = gfont_text_width(gfont_get(FONT_CLOCK), clock_s);
    return dw + cw + 20;
}

int applet_clock_width(void)
{
    char date[64], clock_s[64];
    return measure(date, sizeof date, clock_s, sizeof clock_s);
}

/*
 * applet_clock_draw() — render "<weekday> <day>" and "HH:MM" at the
 * incoming cursor: date first (dim), then the clock (bright).  The
 * hit rectangle covers both and is registered for clicks.
 */
int applet_clock_draw(Window w, int x)
{
    int H = panel_height();                  /* panel height, for centering */

    char date[64], clock_s[64];
    (void)measure(date, sizeof date, clock_s, sizeof clock_s);

    int dw = gfont_text_width(gfont_get(FONT_PANEL), date) + 10;
    int width = dw + gfont_text_width(gfont_get(FONT_CLOCK), clock_s) + 20;

    gdraw_panel_module(w, x, (H - 24) / 2, width, 24, PAL_PRIMARY);
    gdraw_text(w, gfont_get(FONT_PANEL), x + 10, H / 2 + 4,
               date, theme_color(PAL_TEXT_DIM));
    gdraw_text(w, gfont_get(FONT_CLOCK), x + 10 + dw, H / 2 + 5,
               clock_s, theme_color(PAL_PRIMARY));

    panel_region_add(x, width, 0);
    return x + width;
}

/*
 * applet_clock_click() — show the full-date popup (weekday, date, time).
 */
void applet_clock_click(void)
{
    osd_clock_popup();
}
