/*
 * battery.c — the battery applet (Applets/).
 *
 * Prefers the UPower DisplayDevice feed through D-Bus (Common/
 * upower.c, section 4) and reads the BAT* supply's uevent directly
 * as the fallback (no upower, no D-Bus, no subprocess): capacity,
 * charging state, and — when the kernel exports it — the time to
 * empty/full. The battery icon is a
 * reusable outline capsule with fill proportional to capacity and a nub on
 * the right; the fill color encodes state — charging TERTIARY (amber),
 * low (<20%) DANGER, otherwise TEXT.
 *
 * A click opens the detail bubble.  [applets] battery = false hides
 * the applet; machines without a battery simply show nothing (the
 * first refresh finds no supply and the applet stays blank).
 */
#include "applets.h"
#include "../Icons/internal/icons.h"
#include <dirent.h>

typedef struct {
    int  capacity;                      /* 0..100, -1 absent            */
    bool charging, full;
    long seconds_left;                  /* POWER_SUPPLY_TIME_TO_EMPTY   */
    char name[24];                      /* e.g. "BAT0"                  */
    unsigned long taken_ms;
} Battery;
static Battery bat;

/*
 * scan_battery() — find the first BAT* supply and parse its uevent.
 * Fields of interest: CAPACITY, STATUS, TIME_TO_EMPTY/_FULL (seconds;
 * "unknown" when the kernel cannot estimate).
 */
static void scan_battery(void)
{
    bat.capacity = -1;
    bat.charging = bat.full = false;
    bat.seconds_left = -1;
    bat.name[0] = '\0';

    const char *base = "/sys/class/power_supply";
    DIR *d = opendir(base);
    if (!d)
        return;
    struct dirent *e;
    char found[24] = "";
    while ((e = readdir(d)))
        if (strncmp(e->d_name, "BAT", 3) == 0) {
            snprintf(found, sizeof found, "%.23s", e->d_name);
            break;                       /* first battery wins */
        }
    closedir(d);
    if (!found[0])
        return;
    snprintf(bat.name, sizeof bat.name, "%s", found);

    char path[96];
    snprintf(path, sizeof path, "%s/%s/uevent", base, found);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[256];
    char status[24] = "";
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "POWER_SUPPLY_CAPACITY=", 22) == 0)
            bat.capacity = atoi(line + 22);
        else if (strncmp(line, "POWER_SUPPLY_STATUS=", 20) == 0)
            sscanf(line + 20, "%23s", status);
        else if (strncmp(line, "POWER_SUPPLY_TIME_TO_EMPTY=", 27) == 0)
            bat.seconds_left = atol(line + 27);
        else if (strncmp(line, "POWER_SUPPLY_TIME_TO_FULL=", 26) == 0)
            bat.seconds_left = atol(line + 26);
    }
    fclose(f);

    bat.charging = strcmp(status, "Charging") == 0;
    bat.full = strcmp(status, "Full") == 0;
    if (bat.full)
        bat.capacity = 100;
    if (bat.capacity < 0)
        return;                          /* no readable state */
    if (bat.seconds_left <= 0)
        bat.seconds_left = -1;           /* "unknown" from the kernel */
}

/*
 * measure() - refresh the battery snapshot and compute the capsule
 * group width.  The UPower DisplayDevice feed (Common/upower.c, sec 4)
 * wins when it answered — PropertiesChanged pushes land in upower.c
 * and call panel_applet_touch("battery") — and the sysfs scan below
 * stays the fallback for machines without a system bus.  Returns 0
 * when there is no battery.  Shared by the width hook and draw().
 */
static int measure(char *pct, size_t n)
{
    unsigned long now = now_ms();
    bool fed = upower_battery(&bat.capacity, &bat.charging, &bat.full,
                               &bat.seconds_left);
    if (!fed && (!bat.taken_ms || now - bat.taken_ms >= 1000)) {
        scan_battery();
        bat.taken_ms = now;
    }
    if (bat.capacity < 0)
        return 0;                             /* no battery at all */

    snprintf(pct, n, "%d%%", bat.capacity);
    int text_width = gfont_text_width(gfont_get(FONT_CLOCK), pct);
    if (applet_status_powerline())
        return 2 * applet_status_pad() + 26 + 4 + text_width;
    return applet_status_pad() + 34 + 8 + text_width + 4;
}

int applet_battery_width(void)
{
    if (!cfg_bool("applets.battery", DEFAULT_CONFIG_APPLETS_BATTERY))
        return 0;                             /* hidden by config */
    char pct[24];
    return measure(pct, sizeof pct);
}

/*
 * applet_battery_draw() - glyph + percent at the incoming cursor:
 * a 24x12 outline capsule + a 2 px nub; inner fill = 20*pct/100.
 */
int applet_battery_draw(Window w, int x)
{
    if (!cfg_bool("applets.battery", DEFAULT_CONFIG_APPLETS_BATTERY))
        return x;                            /* hidden by config */

    char pct[24];
    int width = measure(pct, sizeof pct);
    if (width == 0)
        return x;                            /* no battery: draw nothing */

    int H = panel_height();
    int gh = 13;
    int pad = applet_status_pad();
    int x0 = x + pad + 4;
    int gy = (H - gh) / 2;
    PalId color = bat.charging ? PAL_TERTIARY
                 : bat.capacity < 20 ? PAL_DANGER
                 : PAL_AQUA;
    GFont *font = gfont_get(FONT_CLOCK);
    int text_width = gfont_text_width(font, pct);

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, color, true, true);
        int content_x = x + (width - 26 - 4 - text_width) / 2;
        icon_battery_draw(w, content_x, gy, 26, gh, bat.capacity,
                          applet_status_dark(), applet_status_dark());
        gdraw_text(w, font, content_x + 26 + 4,
                   applet_status_baseline(font, 0, H), pct,
                   applet_status_dark());
    } else {
        x0 = x + 10;
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, color);
        icon_battery_draw(w, x0, gy, 26, gh, bat.capacity,
                          theme_color(PAL_FRAME), theme_color(color));
        gdraw_text(w, font, x + 42, H / 2 + 4, pct, theme_color(PAL_TEXT));
    }

    panel_region_add(x, width, 0);
    return x + width;
}

/*
 * applet_battery_click() — detail bubble: state, capacity and, when
 * the kernel knows it, the estimated time in h:mm.
 */
void applet_battery_click(void)
{
    if (bat.capacity < 0) {
        osd_message("Battery", "no battery detected");
        return;
    }
    char body[160];
    if (bat.seconds_left > 0) {
        long h = bat.seconds_left / 3600;
        long m = (bat.seconds_left % 3600) / 60;
        snprintf(body, sizeof body, "%s · %d%% · %ldh %02ld min left",
                 bat.charging ? "charging" : (bat.full ? "full" : "discharging"),
                 bat.capacity, h, m);
    } else {
        snprintf(body, sizeof body, "%s · %d%%",
                 bat.charging ? "charging" : (bat.full ? "full" : "discharging"),
                 bat.capacity);
    }
    osd_message("Battery", body);
}
