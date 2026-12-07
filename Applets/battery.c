/*
 * battery.c — the battery applet (Applets/).
 *
 * Reads the BAT* supply's uevent directly (no upower, no
 * D-Bus, no subprocess): capacity, charging state, and — when the
 * kernel exports it — the time to empty/full.  The glyph is a drawn
 * battery: outline capsule, fill proportional to capacity, a nub on
 * the right; the fill color encodes state — charging TERTIARY (amber),
 * low (<20%) DANGER, otherwise TEXT.
 *
 * A click opens the detail bubble.  [applets] battery = false hides
 * the applet; machines without a battery simply show nothing (the
 * first refresh finds no supply and the applet stays blank).
 */
#include "applets.h"
#include <dirent.h>

typedef struct {
    int  capacity;                      /* 0..100, -1 absent            */
    bool charging, full;
    long seconds_left;                  /* POWER_SUPPLY_TIME_TO_EMPTY   */
    char name[24];                      /* e.g. "BAT0"                  */
    unsigned long taken_ms;
} Battery;
static Battery bat;

/* Hit rectangle in panel-local x; refreshed by every draw. */
static int s_hit_x, s_hit_w;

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
 * applet_battery_draw() — glyph + percent, right-aligned at the fixed
 * anchor sw - 170 (left of the tray zone).
 */
int applet_battery_draw(Window w, int x)
{
    if (!cfg_bool("applets.battery", DEFAULT_CONFIG_APPLETS_BATTERY))
        return x;                        /* hidden by config */

    unsigned long now = now_ms();
    if (!bat.taken_ms || now - bat.taken_ms >= 1000) {
        scan_battery();
        bat.taken_ms = now;
    }
    if (bat.capacity < 0)
        return x;                        /* no battery: draw nothing */

    XftFont *f = font_get(FONT_PANEL);
    int H = panel_height();

    /* capsule: 24x12 outline + a 2 px nub; inner fill = 20*pct/100 */
    int gw = 26, gh = 13;
    int gy = (H - gh) / 2;
    int fill_w = 20 * bat.capacity / 100;
    PalId color = bat.charging ? PAL_TERTIARY
                 : bat.capacity < 20 ? PAL_DANGER
                 : PAL_TEXT;

    char pct[24];
    snprintf(pct, sizeof pct, "%d%%", bat.capacity);
    int tw = text_width(f, pct);
    int width = gw + 6 + tw;
    int right = sw - 170;               /* group anchor, see header */
    int sx = right - width;

    win_rounded(w, rc8(0, 0, 0, 0), pal(PAL_FRAME),
                sx, gy, 24, gh, 4);                    /* the outline  */
    win_fill(w, pal(PAL_FRAME), sx + 24, gy + 4, 2, 5);/* the nub      */
    if (fill_w > 0)
        win_rounded(w, pal(color), rc8(0, 0, 0, 0),
                    sx + 2, gy + 2, fill_w, gh - 4, 2);
    draw_text(w, f, sx + gw + 6, H / 2 + 4, pct, pal(PAL_TEXT));

    s_hit_x = sx - 6;
    s_hit_w = width + 12;
    return x;                            /* places itself */
}

bool applet_battery_hit(int px)
{
    return px >= s_hit_x && px <= s_hit_x + s_hit_w;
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
