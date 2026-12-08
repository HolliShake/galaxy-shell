/*
 * clock.c — the date + clock applet (Applets/).
 *
 * The rightmost element of the panel: the date (weekday and
 * day-of-month by default) in the dim body font, then the time in the
 * mono display font.  Both strings are strftime formats from
 * galaxy.conf ([clock] date_format / time_format — the Settings GUI's
 * 12/24 h switch lives here too).  Refreshed once per second by the
 * main loop's panel_update() call.  A left click opens the full-date
 * OSD popup.
 */
#include "applets.h"

/* Hit rectangle in window-local x coordinates; refreshed by every draw. */
static int s_hit_x, s_hit_w;

/*
 * measure() — build both strings and compute the group width
 * (date + 10 px gap + clock).  Shared by the width hook and draw().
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

    int dw = text_width(font_get(FONT_PANEL), date) + 10;
    int cw = text_width(font_get(FONT_CLOCK), clock_s);
    return dw + cw;
}

int applet_clock_width(void)
{
    char date[64], clock_s[64];
    return measure(date, sizeof date, clock_s, sizeof clock_s);
}

/*
 * applet_clock_draw() — render "<weekday> <day>" and "HH:MM" at the
 * incoming cursor: date first (dim), then the clock (bright).  The
 * hit rectangle covers both and is remembered for clicks.
 */
int applet_clock_draw(Window w, int x)
{
    int H = panel_height();                  /* panel height, for centering */

    char date[64], clock_s[64];
    (void)measure(date, sizeof date, clock_s, sizeof clock_s);

    int dw = text_width(font_get(FONT_PANEL), date) + 10;

    s_hit_x = x - 4;
    s_hit_w = dw + text_width(font_get(FONT_CLOCK), clock_s) + 8;

    draw_text(w, font_get(FONT_PANEL), x, H / 2 + 4, date, pal(PAL_TEXT_DIM));
    draw_text(w, font_get(FONT_CLOCK), x + dw, H / 2 + 5, clock_s,
              pal(PAL_TEXT));
    return s_hit_x + s_hit_w - 4;
}

/*
 * applet_clock_hit() — did the click land on the date/clock group?
 * px is the window-local x coordinate of the press.
 */
bool applet_clock_hit(int px)
{
    return px >= s_hit_x && px <= s_hit_x + s_hit_w;
}

/*
 * applet_clock_click() — show the full-date popup (weekday, date, time).
 */
void applet_clock_click(void)
{
    osd_clock_popup();
}
