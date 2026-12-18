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
    return dw + cw + 2 * applet_status_pad();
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
/* The clock chip's last painted span — the calendar popup anchor. */
static int s_clock_x, s_clock_w;

int applet_clock_draw(Window w, int x)
{
    int H = panel_height();                  /* panel height, for centering */

    char date[64], clock_s[64];
    (void)measure(date, sizeof date, clock_s, sizeof clock_s);

    int dw = gfont_text_width(gfont_get(FONT_PANEL), date) + 10;
    int width = dw + gfont_text_width(gfont_get(FONT_CLOCK), clock_s)
                + 2 * applet_status_pad();
    int pad = applet_status_pad();

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, PAL_TERTIARY, true, true);
        GFont *date_font = gfont_get(FONT_PANEL);
        GFont *clock_font = gfont_get(FONT_CLOCK);
        gdraw_text(w, date_font, x + pad,
                   applet_status_baseline(date_font, 0, H),
                   date, applet_status_dark());
        gdraw_text(w, clock_font, x + pad + dw,
                   applet_status_baseline(clock_font, 0, H),
                   clock_s, applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, PAL_PRIMARY);
        gdraw_text(w, gfont_get(FONT_PANEL), x + 10, H / 2 + 4,
                   date, theme_color(PAL_TEXT_DIM));
        gdraw_text(w, gfont_get(FONT_CLOCK), x + 10 + dw, H / 2 + 5,
                   clock_s, theme_color(PAL_PRIMARY));
    }

    panel_region_add(x, width, 0);
    /* the calendar popup anchors to this chip's span */
    s_clock_x = x;
    s_clock_w = width;
    return x + width;
}

/*
 * applet_clock_click() — open the calendar popup ([clock] calendar,
 * default on) anchored at the chip, or the full-date OSD popup
 * (weekday, date, time) when the calendar is disabled.
 */
void applet_clock_click(void)
{
    if (cfg_bool("clock.calendar", DEFAULT_CONFIG_CLOCK_CALENDAR))
        calendar_toggle(s_clock_x, s_clock_w);
    else
        osd_clock_popup();
}
