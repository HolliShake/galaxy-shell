/*
 * calendar.c — the month-calendar popup on the clock applet (Applets/,
 * Sec 6).  A left click on the date/clock chip opens a rounded card
 * with the current month: weekday headers, the days of the month with
 * today highlighted on the primary accent, and dim days from the
 * previous/next month filling the grid.  A second click on the chip
 * (or any click outside the card) closes it.  The clock applet's
 * full-date OSD popup is kept for the clock-only information — the
 * calendar replaces it as the click action when
 * [clock] calendar = true (the default).
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"

#define CAL_POPUP_W 252
#define CAL_CELL    30
#define CAL_GRID_Y  58
#define CAL_GRID_X  ((CAL_POPUP_W - 7 * CAL_CELL) / 2)

static Window s_window;
static bool   s_mapped;

static void calendar_paint(void);

/* The grid anchor (top-left cell) of the painted month — recomputed
 * at open time so the popup shows the month it was opened in. */
static int s_year, s_month;              /* 0=Jan .. 11=Dec */

static const char *month_name(int m)
{
    static const char *names[] = { "January", "February", "March",
        "April", "May", "June", "July", "August", "September",
        "October", "November", "December" };
    return names[m];
}

/*
 * days_in() — the number of days of month <m> (0-based) in year <y>.
 */
static int days_in(int y, int m)
{
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 1 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))
        return 29;
    return d[m];
}

static void calendar_close(void)
{
    if (!s_mapped)
        return;
    backend->ungrab_pointer();
    compositor_clear_glass(s_window);     /* drop the frosted backdrop */
    backend_surface_unmap(s_window);
    s_mapped = false;
}

/*
 * calendar_open() — map the card below the clock chip.  <anchor_x> is
 * the chip's left edge; the card is right-aligned to it, clamped on
 * screen (the same anchoring the session menu uses).
 */
static void calendar_open(int anchor_x, int anchor_w)
{
    if (!s_window) {
        int rows = 6;                        /* worst-case month grid  */
        GalaxySurfaceDesc desc = surface_desc(
            0, 0, CAL_POPUP_W, CAL_GRID_Y + rows * CAL_CELL + 14,
            GEM_EXPOSE | GEM_PRESS, true, true);
        s_window = backend_surface_create(&desc);
    }
    time_t t = time(nullptr);
    struct tm tmv;
    localtime_r(&t, &tmv);
    s_year = tmv.tm_year + 1900;
    s_month = tmv.tm_mon;

    int x = anchor_x + anchor_w - CAL_POPUP_W;
    if (x + CAL_POPUP_W > sw - 8)
        x = sw - CAL_POPUP_W - 8;
    if (x < 8)
        x = 8;
    int y = panel_height() + 4;
    if (y + CAL_GRID_Y + 6 * CAL_CELL + 14 > sh - 8)
        y = sh - (CAL_GRID_Y + 6 * CAL_CELL + 14) - 8;
    if (y < 8)
        y = 8;
    backend_surface_move(s_window, x, y);
    backend_surface_raise(s_window);
    backend_surface_map(s_window);
    s_mapped = true;
    /* the frosted backdrop (macOS/Hyprland glass) behind the card,
     * clipped to the card's own 16 px corner radius */
    if (g_composite && g_have_argb)
        compositor_set_glass_radius(s_window, x, y, CAL_POPUP_W,
                                   CAL_GRID_Y + 6 * CAL_CELL + 14, 16);
    /* open animation: materialize like a macOS popover */
    if (g_composite)
        compositor_fade_in(s_window, 0.0, 1.0);
    if (!backend->grab_pointer(s_window,
                               GEM_PRESS | GEM_RELEASE | GEM_MOTION)) {
        backend_surface_unmap(s_window);
        s_mapped = false;
        fprintf(stderr, GALAXY_NAME ": calendar pointer grab failed\n");
        return;
    }
    calendar_paint();
}

/*
 * calendar_toggle() — the clock applet's click action.  Routed from
 * applet_clock_click() when [clock] calendar is on (the default).
 */
void calendar_toggle(int anchor_x, int anchor_w)
{
    if (s_mapped)
        calendar_close();
    else
        calendar_open(anchor_x, anchor_w);
}

bool calendar_is_window(GWindow window)
{
    return s_window != None && window == s_window;
}

static void calendar_paint(void)
{
    if (!s_mapped)
        return;
    int grid_rows = 6;
    int height = CAL_GRID_Y + grid_rows * CAL_CELL + 14;
    /* frost-glass card (matching the session menu / notification
     * center styling) with a softer 16 px corner — the old opaque
     * FRAME_BG card read as a grey box beside the translucent menus;
     * now the UNIFIED veil (the sheet's panel colour at the one 0xb4
     * level) so every glass surface reads at one frost strength */
    gdraw_round_rect(s_window, theme_glass_veil(),
                     theme_color_alpha(PAL_FRAME, 0x80), 0, 0, CAL_POPUP_W,
                     height, 16);
    GFont *title_font = gfont_get(FONT_PANEL_BOLD);
    GFont *body_font = gfont_get(FONT_OSD_BODY);

    /* month header */
    char header[48];
    snprintf(header, sizeof header, "%s %d", month_name(s_month), s_year);
    gdraw_text(s_window, title_font, 16, 30, header,
               theme_color(PAL_TEXT));

    /* weekday headers, starting Monday (the strftime %u convention) */
    static const char *wd[] = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };
    for (int i = 0; i < 7; i++) {
        int cx = CAL_GRID_X + i * CAL_CELL;
        gdraw_text(s_window, body_font,
                   cx + (CAL_CELL - gfont_text_width(body_font, wd[i])) / 2,
                   52, wd[i], theme_color(PAL_TEXT_DIM));
    }

    /* the grid: day 1 sits at ( weekday(first) , 0 ).  tm_wday is
     * 0=Sunday; shift to Monday-first. */
    struct tm first = { 0 };
    first.tm_year = s_year - 1900;
    first.tm_mon = s_month;
    first.tm_mday = 1;
    mktime(&first);
    int lead = (first.tm_wday + 6) % 7;      /* cells before day 1 */

    time_t now = time(nullptr);
    struct tm today;
    localtime_r(&now, &today);
    int today_mday = (today.tm_year + 1900 == s_year &&
                      today.tm_mon == s_month) ? today.tm_mday : 0;

    int prev_days = days_in(s_year, (s_month + 11) % 12);
    int dim = days_in(s_year, s_month);
    int day_baseline_offset =
        (CAL_CELL - gfont_height(body_font)) / 2 + gfont_ascent(body_font);
    for (int cell = 0; cell < 42; cell++) {
        int col = cell % 7, row = cell / 7;
        int cx = CAL_GRID_X + col * CAL_CELL, cy = CAL_GRID_Y + row * CAL_CELL;
        int day = cell - lead + 1;
        char label[16];
        GalaxyColor c;
        if (day < 1) {
            snprintf(label, sizeof label, "%d", prev_days + day);
            c = theme_color_alpha(PAL_TEXT_DIM, 0x50);
        } else if (day > dim) {
            snprintf(label, sizeof label, "%d", day - dim);
            c = theme_color_alpha(PAL_TEXT_DIM, 0x50);
        } else {
            snprintf(label, sizeof label, "%d", day);
            c = theme_color(PAL_TEXT);
            if (day == today_mday) {
                gdraw_round_rect(s_window,
                                 theme_color(PAL_PRIMARY),
                                 (GalaxyColor){0},
                                 cx + 3, cy + 3, CAL_CELL - 6,
                                 CAL_CELL - 6, 8);
                c = theme_color(PAL_ON_PRIMARY);
            }
        }
        gdraw_text(s_window, body_font,
                   cx + (CAL_CELL - gfont_text_width(body_font, label)) / 2,
                   cy + day_baseline_offset, label, c);
    }
    gdraw_flush(s_window);
}

void calendar_button(const GalaxyPointerEvent *event)
{
    /* any click closes the calendar (day cells are informational) */
    (void)event;
    calendar_close();
}

void calendar_expose(GWindow window)
{
    if (window == s_window)
        calendar_paint();
}

void calendar_shutdown(void)
{
    if (!s_window)
        return;
    if (s_mapped)
        backend->ungrab_pointer();
    backend_surface_unmap(s_window);
    gdraw_forget(s_window);
    backend_surface_destroy(s_window);
    s_window = None;
    s_mapped = false;
}
