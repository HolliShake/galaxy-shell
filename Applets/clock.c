/*
 * clock.c — the date + clock applet (Applets/).
 *
 * Right-aligned at the panel's right edge: the date (weekday and
 * day-of-month by default) in the dim body font, then the time in the
 * mono display font.  Both strings are strftime formats from
 * galaxy.conf ([clock] date_format / time_format — the Settings GUI's
 * 12/24 h switch lives here too).  Refreshed once per second by the
 * main loop's panel_update() call.  A left click opens the full-date
 * OSD popup.
 */
#include "applets.h"

/* Hit rectangle in panel-local x coordinates; refreshed by every draw. */
static int s_hit_x, s_hit_w;

/*
 * applet_clock_draw() — render "<weekday> <day>" and "HH:MM".
 *
 * Right-aligned: positions are computed backwards from the right panel
 * margin (14 px).  The incoming cursor is ignored (the tray owns the
 * left side of this region) and returned unchanged.  The hit rectangle
 * covers both the date and the clock, and is remembered for clicks.
 */
int applet_clock_draw(Window w, int x)
{
    int H = panel_height();                  /* panel height, for centering */

    /* current local time — read fresh so the panel can tick every second */
    time_t t = time(nullptr);
    struct tm tmv;
    localtime_r(&t, &tmv);
    char date[64], clock[64];
    strftime(date, sizeof date,
             cfg_str("clock.date_format", DEFAULT_CONFIG_CLOCK_DATE_FORMAT),
             &tmv);                              /* e.g. "Mon 07"      */
    strftime(clock, sizeof clock,
             cfg_str("clock.time_format", DEFAULT_CONFIG_CLOCK_TIME_FORMAT),
             &tmv);                              /* e.g. "20:15"       */

    /* measure both parts so the group can be right-aligned exactly */
    XftFont *fc = font_get(FONT_CLOCK);          /* mono clock font   */
    XftFont *fd = font_get(FONT_PANEL);           /* body date font    */
    int cw = text_width(fc, clock);              /* clock width       */
    int dw = text_width(fd, date) + 10;           /* date width + gap  */

    /* hit rectangle spans date + gap + clock, ending 14 px from the edge */
    s_hit_x = sw - 14 - cw - 10 - dw;
    s_hit_w = cw + 10 + dw;

    /* date first (dim), then the clock (bright) to its right */
    draw_text(w, fd, s_hit_x, H / 2 + 4, date, pal(PAL_TEXT_DIM));
    draw_text(w, fc, s_hit_x + dw, H / 2 + 5, clock, pal(PAL_TEXT));
    return x;                                /* consumes no left-side space */
}

/*
 * applet_clock_hit() — did the click land on the date/clock group?
 * px is the panel-local x coordinate of the press.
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
