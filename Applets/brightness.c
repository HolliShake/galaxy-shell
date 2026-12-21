/*
 * brightness.c — the backlight applet (Applets/).
 *
 * Shows and controls the display brightness.  Sources, in order:
 *
 *   logind SetBrightness    org.freedesktop.login1's SetBrightness is
 *                           what GNOME uses; it needs no udev rules
 *                           and works on multi-seat.  The applet READS
 *                           the current value from sysfs and WRITES
 *                           through logind (falling back to writing
 *                           sysfs directly when logind declines).
 *   sysfs /sys/class/backlight/<name>/{brightness,max_brightness}
 *                           the classic path; the first entry with a
 *                           max > 1 is used (vendor backlight drivers
 *                           register several, some broken).
 *
 * No shell-outs to xbacklight (an X11 tool): this is native.  The
 * applet hides itself when no backlight exists (desktops).
 * [applets] brightness = false hides it; [brightness] step sets the
 * wheel step (1..20, default 5).
 */
#include "applets.h"
#include "../Icons/internal/icons.h"
#include <dirent.h>

typedef struct {
    int  value;                     /* 0..100, -1 unknown              */
    int  pending;                   /* last target we sent             */
    char device[64];                /* sysfs basename ("amdgpu_bl0")   */
    bool have;                      /* any usable backlight found      */
} Brightness;
static Brightness bri;

/* A 16-unit design-grid sun: circle replaced by 8 short rays around a
 * filled square core (the cheapest Cairo shape that reads as "sun" at
 * 13 px).  icon_strokes_draw scales it resolution-independently. */
static const IconStrokeSegment sun_segments[] = {
    /* core box */
    { 6, 6, 10, 6 },   { 10, 6, 10, 10 }, { 10, 10, 6, 10 },
    { 6, 10, 6, 6 },
    /* rays: NE, E, SE, S, SW, W, NW, N */
    { 11, 5, 14, 2 },  { 12, 8, 15, 8 },  { 11, 11, 14, 14 },
    { 8, 12, 8, 15 },  { 5, 11, 2, 14 },  { 4, 8, 1, 8 },
    { 5, 5, 2, 2 },    { 8, 4, 8, 1 },
};

/* --- sysfs discovery --------------------------------------------- */

static bool probe_sysfs(void)
{
    if (bri.have)
        return true;
    DIR *d = opendir("/sys/class/backlight");
    if (!d)
        return false;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char path[320];
        long max = 0, cur = 0;
        snprintf(path, sizeof path,
                 "/sys/class/backlight/%s/max_brightness", e->d_name);
        FILE *f = fopen(path, "r");
        if (f) {
            if (fscanf(f, "%ld", &max) != 1)
                max = 0;
            fclose(f);
        }
        if (max < 2)                     /* 0/1 = broken or fixed panel */
            continue;
        snprintf(path, sizeof path,
                 "/sys/class/backlight/%s/brightness", e->d_name);
        f = fopen(path, "r");
        if (f) {
            if (fscanf(f, "%ld", &cur) != 1)
                cur = 0;
            fclose(f);
        }
        snprintf(bri.device, sizeof bri.device, "%.55s", e->d_name);
        bri.value = (int)(cur * 100 / max);
        bri.have = true;
        break;                           /* first sane entry wins       */
    }
    closedir(d);
    return bri.have;
}

static bool read_sysfs(void)
{
    if (!probe_sysfs())
        return false;
    char path[160];
    long max = 0, cur = 0;
    snprintf(path, sizeof path,
             "/sys/class/backlight/%s/max_brightness", bri.device);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    if (fscanf(f, "%ld", &max) != 1)
        max = 0;
    fclose(f);
    if (max < 2)
        return false;
    snprintf(path, sizeof path,
             "/sys/class/backlight/%s/brightness", bri.device);
    f = fopen(path, "r");
    if (!f)
        return false;
    if (fscanf(f, "%ld", &cur) != 1)
        cur = 0;
    fclose(f);
    bri.value = (int)(cur * 100 / max);
    return true;
}

/* --- logind SetBrightness (write) --------------------------------- */

void logind_set_brightness(int percent, const char *device);

static void set_brightness(int percent)
{
    if (percent < 1)
        percent = 1;
    if (percent > 100)
        percent = 100;
    if (!probe_sysfs())
        return;
    bri.pending = percent;
    logind_set_brightness(percent, bri.device);
    bri.value = percent;             /* optimistic; sysfs re-reads later */
}

/* --- applet hooks -------------------------------------------------- */

static int measure(char *pct, size_t n)
{
    if (bri.value < 0)
        snprintf(pct, n, "n/a");
    else
        snprintf(pct, n, "%d%%", bri.value);
    int text_width = gfont_text_width(gfont_get(FONT_CLOCK), pct);
    if (applet_status_powerline())
        return 2 * applet_status_pad() + 22 + 4 + text_width;
    return applet_status_pad() + 22 + 4 + text_width + 4;
}

int applet_brightness_width(void)
{
    if (!cfg_bool("applets.brightness", true))
        return 0;
    if (!probe_sysfs())
        return 0;                    /* no backlight on this machine  */
    read_sysfs();
    char pct[24];
    return measure(pct, sizeof pct);
}

int applet_brightness_draw(Window w, int x)
{
    if (!cfg_bool("applets.brightness", true))
        return x;
    if (!bri.have)
        return x;

    char pct[24];
    int width = measure(pct, sizeof pct);
    int H = panel_height();
    int y = (H - 13) / 2;
    PalId accent = PAL_SECONDARY;      /* Gruvbox purple                */
    GFont *font = gfont_get(FONT_CLOCK);
    int text_width = gfont_text_width(font, pct);

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, accent, true, true);
        int content_x = x + (width - 22 - 4 - text_width) / 2;
        icon_strokes_draw(w, content_x, y, 13, applet_status_dark(), 1.6,
                          sun_segments,
                          (int)(sizeof sun_segments /
                                sizeof sun_segments[0]));
        gdraw_text(w, font, content_x + 22 + 4,
                   applet_status_baseline(font, 0, H), pct,
                   applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, accent);
        icon_strokes_draw(w, x + 10, y, 13, theme_color(PAL_TEXT), 1.6,
                          sun_segments,
                          (int)(sizeof sun_segments /
                                sizeof sun_segments[0]));
        gdraw_text(w, font, x + 30, H / 2 + 4, pct, theme_color(PAL_TEXT));
    }

    panel_region_add(x, width, 0);
    return x + width;
}

/* Click: step toward the next readable tier, like the OSD slider. */
void applet_brightness_click(void)
{
    if (!probe_sysfs() || bri.value < 0)
        return;
    static const int tiers[] = { 10, 25, 40, 55, 70, 85, 100 };
    int next = tiers[0];
    for (size_t i = 0; i < sizeof tiers / sizeof tiers[0]; i++) {
        if (tiers[i] > bri.value) {
            next = tiers[i];
            break;
        }
    }
    if (bri.value >= tiers[sizeof tiers / sizeof tiers[0] - 1])
        next = tiers[0];             /* wrap back down               */
    set_brightness(next);
    panel_update();
}

/* Wheel: ±[brightness] step.  Logind first, sysfs direct as fallback. */
void applet_brightness_wheel(int up)
{
    if (!probe_sysfs() || bri.value < 0)
        return;
    int step = cfg_int("brightness.step", 5, 1, 20);
    int target = bri.value + (up ? step : -step);
    if (target < 1)
        target = 1;
    if (target > 100)
        target = 100;
    set_brightness(target);
    panel_update();
}
