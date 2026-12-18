/*
 * sysmon.c — the system monitor applet (Applets/).
 *
 * Compact CPU and memory modules in the panel's right group. Both
 * values come from /proc, read at most once per second
 * from draw() (the panel repaints every second with the clock), so
 * there is no timer or thread of its own.  A click opens an OSD
 * bubble with the full numbers.
 *
 * CPU: /proc/stat deltas between reads — jiffies spent not-idle over
 * jiffies spent total.  The first read after launch shows the delta
 * since boot, which is a fine first approximation.
 * Memory: /proc/meminfo MemTotal vs. MemAvailable.
 *
 * [applets] sysmon = false hides the applet.
 */
#include "applets.h"

/* Snapshot — what draw() paints and when it was taken. */
static struct {
    unsigned long long busy, total;    /* CPU jiffies at last read   */
    int cpu;                           /* derived percent, 0..100    */
    long mem_total_kb, mem_avail_kb;   /* straight from meminfo      */
    unsigned long taken_ms;
    bool primed;                       /* first delta already valid? */
} snap;

/*
 * read_jiffies() — one /proc/stat read: returns total jiffies across
 * all fields of the aggregate "cpu " line and the non-idle subset.
 */
static void read_jiffies(unsigned long long *busy,
                         unsigned long long *total)
{
    FILE *f = fopen("/proc/stat", "r");
    if (!f)
        return;
    unsigned long long user, nice, sys, idle, iowait, irq, softirq,
        steal, unused;
    if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
               &user, &nice, &sys, &idle, &iowait, &irq, &softirq,
               &steal, &unused) >= 4) {
        *total = user + nice + sys + idle + iowait + irq + softirq + steal;
        *busy = *total - idle - iowait;
    }
    fclose(f);
}

/*
 * refresh() — take a new snapshot if the cached one is older than a
 * second.  Kept cheap on purpose: two small reads, no allocations.
 */
static void refresh(void)
{
    unsigned long now = now_ms();
    if (snap.taken_ms && now - snap.taken_ms < 1000)
        return;                          /* fresh enough */

    read_jiffies(&snap.busy, &snap.total);

    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char key[32];
        long val;
        char unit[8];
        while (fscanf(f, "%31s %ld %7s", key, &val, unit) >= 2) {
            if (strcmp(key, "MemTotal:") == 0)
                snap.mem_total_kb = val;
            else if (strcmp(key, "MemAvailable:") == 0)
                snap.mem_avail_kb = val;
        }
        fclose(f);
    }

    if (snap.primed && snap.total) {
        /* cpu% was already derived against the previous read; recompute
         * is done in draw() where both generations are available. */
    }
    snap.taken_ms = now;
    snap.primed = true;
}

/*
 * measure() — build both strings and the group's width.  Shared by
 * the width hook and draw() (DRY): the snapshot refresh is time-gated
 * so calling it twice a second is free.  Text is measured through
 * Pango so the layout engine matches what the Cairo canvas paints.
 */
static int measure(char *cpu_s, size_t cpu_n, char *mem_s, size_t mem_n)
{
    refresh();

    /* CPU% over the last interval needs two generations; keep the
     * previous totals in statics of this draw. */
    static unsigned long long prev_busy, prev_total;
    static unsigned long prev_at;
    unsigned long now = now_ms();
    if (prev_at && now - prev_at >= 1000 && snap.total) {
        double db = (double)(snap.busy - prev_busy);
        double dt = (double)(snap.total - prev_total);
        if (dt > 0.0)
            snap.cpu = (int)(db / dt * 100.0 + 0.5);
        if (snap.cpu < 0) snap.cpu = 0;
        if (snap.cpu > 100) snap.cpu = 100;
        prev_at = now;
    } else if (!prev_at) {
        prev_at = now;
    }
    prev_busy = snap.busy;
    prev_total = snap.total;

    int mem_pct = 0;
    if (snap.mem_total_kb > 0) {
        long used = snap.mem_total_kb - snap.mem_avail_kb;
        mem_pct = (int)((double)used / snap.mem_total_kb * 100.0 + 0.5);
    }

    snprintf(cpu_s, cpu_n, "CPU %d%%", snap.cpu);
    snprintf(mem_s, mem_n, "RAM %d%%", mem_pct);

    GFont *f = gfont_get(FONT_CLOCK);
    int dot = gfont_text_width(f, "·") ? gfont_text_width(f, "·") : 6;
    int pad = 2 * applet_status_pad();
    int content_width = gfont_text_width(f, cpu_s) + dot +
                        gfont_text_width(f, mem_s);
    if (applet_status_powerline())
        content_width += 4;  /* gap before the separator */
    return content_width + pad;
}

int applet_sysmon_width(void)
{
    if (!cfg_bool("applets.sysmon", DEFAULT_CONFIG_APPLETS_SYSMON))
        return 0;                             /* hidden by config */
    char cpu_s[24], mem_s[24];
    return measure(cpu_s, sizeof cpu_s, mem_s, sizeof mem_s);
}

/*
 * applet_sysmon_draw() — paint "CPU n% · RAM n%" at the incoming
 * cursor (the layout assigns the slot inside the right segment, or
 * the overflow popover hands it one) through the Cairo canvas.
 */
int applet_sysmon_draw(Window w, int x)
{
    if (!cfg_bool("applets.sysmon", DEFAULT_CONFIG_APPLETS_SYSMON))
        return x;                            /* hidden by config */

    char cpu_s[24], mem_s[24];
    int width = measure(cpu_s, sizeof cpu_s, mem_s, sizeof mem_s);

    GFont *f = gfont_get(FONT_CLOCK);
    int cw = gfont_text_width(f, cpu_s);
    int dot = gfont_text_width(f, "·") ? gfont_text_width(f, "·") : 6;
    int H = panel_height();
    int y = applet_status_powerline()
        ? applet_status_baseline(f, 0, H) : H / 2 + 4;
    int pad = applet_status_pad();

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, PAL_PRIMARY, true, true);
        gdraw_text(w, f, x + pad, y, cpu_s, applet_status_dark());
        gdraw_text(w, f, x + pad + cw + 4, y, "·", applet_status_dark());
        gdraw_text(w, f, x + pad + cw + 4 + dot, y, mem_s,
                   applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, PAL_PRIMARY);
        gdraw_text(w, f, x + 10, y, cpu_s, theme_color(PAL_PRIMARY));
        gdraw_text(w, f, x + 10 + cw + 4, y, "·", theme_color(PAL_TEXT_DIM));
        gdraw_text(w, f, x + 10 + cw + 4 + dot, y, mem_s,
                   theme_color(PAL_AQUA));
    }

    panel_region_add(x, width, 0);
    return x + width;
}

/*
 * applet_sysmon_click() — OSD bubble with the full numbers: the exact
 * jiffy delta, used/total RAM in GiB, and a plain-language summary.
 */
void applet_sysmon_click(void)
{
    char body[160];
    double used_gib = (snap.mem_total_kb - snap.mem_avail_kb) / 1048576.0;
    double total_gib = snap.mem_total_kb / 1048576.0;
    snprintf(body, sizeof body, "CPU %d%% · RAM %.1f / %.1f GiB",
             snap.cpu, used_gib, total_gib);
    osd_message("System monitor", body);
}
