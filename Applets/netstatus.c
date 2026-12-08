/*
 * netstatus.c — the network status applet (Applets/).
 *
 * Three compact chips — LAN, WIFI and BT — reflecting the live state
 * of the machine's network links, read straight from sysfs with no
 * subprocesses and no D-Bus:
 *
 *   LAN   /sys/class/net/<if>/operstate  for en* / eth* links
 *   WIFI  the same for wl* links; /proc/net/wireless supplies the
 *         link quality for the OSD detail bubble
 *   BT    the rfkill bluetooth switch: unblocked means on
 *
 * A link that is up renders as a filled aqua chip (dark text), a down
 * or absent one as a dim outline.  A click opens an OSD bubble with
 * every interface and its operstate — the quick "what am I connected
 * through" check.  [applets] netstatus = false hides the applet.
 */
#include "applets.h"
#include <dirent.h>

/* Per-link snapshot, refreshed at most once a second from draw(). */
typedef struct {
    bool lan_up, wifi_up, bt_on;
    char lan_if[16];                    /* the interface that was up   */
    char wifi_if[16];
    int wifi_qual;                      /* 0..70 from /proc/net/wireless */
    unsigned long taken_ms;
} Net;
static Net net;

/* Hit rectangle in panel-local x; refreshed by every draw. */
static int s_hit_x, s_hit_w;

/*
 * read_operstate() — /sys/class/net/<if>/operstate contents ("up",
 * "down", "unknown", ...); "" when the attribute is missing.
 */
static void read_operstate(const char *ifname, char *out, size_t cap)
{
    out[0] = '\0';
    char path[96];
    snprintf(path, sizeof path, "/sys/class/net/%.15s/operstate", ifname);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    if (fscanf(f, "%15s", out) != 1)
        out[0] = '\0';
    fclose(f);
}

/*
 * scan_links() — walk /sys/class/net, classify by name prefix and
 * read each candidate's operstate.  Keeps the first up link of each
 * kind (machines often have several wired ports).
 */
static void scan_links(void)
{
    net.lan_up = net.wifi_up = net.bt_on = false;
    net.lan_if[0] = net.wifi_if[0] = '\0';
    net.wifi_qual = 0;

    DIR *d = opendir("/sys/class/net");
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        bool is_lan  = strncmp(e->d_name, "en", 2) == 0 ||
                       strncmp(e->d_name, "eth", 3) == 0;
        bool is_wifi = strncmp(e->d_name, "wl", 2) == 0;
        if (!is_lan && !is_wifi)
            continue;
        char state[16];
        read_operstate(e->d_name, state, sizeof state);
        bool up = strcmp(state, "up") == 0;
        if (up && is_lan && !net.lan_up) {
            net.lan_up = true;
            snprintf(net.lan_if, sizeof net.lan_if, "%.15s", e->d_name);
        }
        if (up && is_wifi && !net.wifi_up) {
            net.wifi_up = true;
            snprintf(net.wifi_if, sizeof net.wifi_if, "%.15s", e->d_name);
        }
    }
    closedir(d);

    /* link quality of the live wifi link, for the detail bubble */
    if (net.wifi_up) {
        FILE *f = fopen("/proc/net/wireless", "r");
        if (f) {
            char line[256];
            fgets(line, sizeof line, f);      /* two header lines */
            fgets(line, sizeof line, f);
            int qual = 0;
            while (fgets(line, sizeof line, f)) {
                char ifname[16];
                if (sscanf(line, "%15[^:]:", ifname) == 1 &&
                        strncmp(ifname, net.wifi_if, sizeof net.wifi_if) == 0) {
                    /* columns: iface: status link level noise [units] */
                    unsigned u[4];
                    if (sscanf(line, "%*[^:]: %*s %u %*s %*s", &u[0]) == 1 ||
                            sscanf(line, "%*[^:]: %*s %u", &u[0]) == 1)
                        qual = (int)u[0];
                    break;
                }
            }
            net.wifi_qual = qual;
            fclose(f);
        }
    }

    /* rfkill walk: any unblocked bluetooth switch means BT is on */
    DIR *r = opendir("/sys/class/rfkill");
    if (r) {
        struct dirent *re;
        while ((re = readdir(r))) {
            if (re->d_name[0] == '.')
                continue;
            char path[96], type[16] = "", soft[8] = "", hard[8] = "";
            snprintf(path, sizeof path, "/sys/class/rfkill/%.31s/type", re->d_name);
            FILE *f = fopen(path, "r");
            if (f) { if (fscanf(f, "%15s", type) != 1) type[0]='\0'; fclose(f); }
            if (strcmp(type, "bluetooth") != 0)
                continue;
            snprintf(path, sizeof path, "/sys/class/rfkill/%.31s/soft", re->d_name);
            f = fopen(path, "r");
            if (f) { if (fscanf(f, "%7s", soft) != 1) soft[0]='\0'; fclose(f); }
            snprintf(path, sizeof path, "/sys/class/rfkill/%.31s/hard", re->d_name);
            f = fopen(path, "r");
            if (f) { if (fscanf(f, "%7s", hard) != 1) hard[0]='\0'; fclose(f); }
            if (atoi(soft) == 0 && atoi(hard) == 0)
                net.bt_on = true;
        }
        closedir(r);
    }
}

/*
 * measure() — refresh the link snapshot (time-gated) and compute the
 * three chips' widths plus the group total.  Shared by the width hook
 * and draw() so measurement and painting always agree.
 */
static int measure(int chip_w[3])
{
    unsigned long now = now_ms();
    if (!net.taken_ms || now - net.taken_ms >= 1000) {
        scan_links();
        net.taken_ms = now;
    }

    static const char *labels[3] = { "LAN", "WIFI", "BT" };
    XftFont *f = font_get(FONT_PANEL_BOLD);
    int total = 0;
    for (int i = 0; i < 3; i++) {
        chip_w[i] = 12 + text_width(f, labels[i]);
        total += chip_w[i];
    }
    return total + 2 * 6;                    /* two 6 px chip gaps */
}

int applet_netstatus_width(void)
{
    if (!cfg_bool("applets.netstatus", DEFAULT_CONFIG_APPLETS_NETSTATUS))
        return 0;                             /* hidden by config */
    int chip_w[3];
    return measure(chip_w);
}

/*
 * applet_netstatus_draw() — paint the three chips at the incoming
 * cursor.  Up links: filled aqua chip with BG-colored label; down
 * links: outlined chip with a dim label.
 */
int applet_netstatus_draw(Window w, int x)
{
    if (!cfg_bool("applets.netstatus", DEFAULT_CONFIG_APPLETS_NETSTATUS))
        return x;                            /* hidden by config */

    static const char *labels[3] = { "LAN", "WIFI", "BT" };
    bool on[3] = { net.lan_up, net.wifi_up, net.bt_on };

    int chip_w[3];
    int width = measure(chip_w);

    XftFont *f = font_get(FONT_PANEL_BOLD);
    int H = panel_height();
    int gap = 6;
    int sx = x;

    s_hit_x = sx - 6;
    s_hit_w = width + 12;

    for (int i = 0; i < 3; i++) {
        int ph = 22;
        int py = (H - ph) / 2;
        if (on[i]) {
            win_rounded(w, pal(PAL_AQUA), rc8(0, 0, 0, 0),
                        sx, py, chip_w[i], ph, ph / 2);
            draw_text(w, f, sx + 6, py + ph / 2 + 4, labels[i], pal(PAL_BG));
        } else {
            win_rounded(w, rc8(0, 0, 0, 0), pal_alpha(PAL_FRAME, 0x90),
                        sx, py, chip_w[i], ph, ph / 2);
            draw_text(w, f, sx + 6, py + ph / 2 + 4, labels[i], pal(PAL_TEXT_DIM));
        }
        sx += chip_w[i] + gap;
    }
    return x + width;
}

bool applet_netstatus_hit(int px)
{
    return px >= s_hit_x && px <= s_hit_x + s_hit_w;
}

/*
 * applet_netstatus_click() — the detail bubble: every network link
 * with its operstate, the wifi signal quality, and BT state.
 */
void applet_netstatus_click(void)
{
    char body[192];
    char lan[64], wifi[80], bt[32];

    if (net.lan_up)
        snprintf(lan, sizeof lan, "%.15s up", net.lan_if);
    else
        snprintf(lan, sizeof lan, "no wired link");

    if (net.wifi_up)
        snprintf(wifi, sizeof wifi, "%.15s up · signal %d/70",
                 net.wifi_if, net.wifi_qual);
    else
        snprintf(wifi, sizeof wifi, "wifi down");

    snprintf(bt, sizeof bt, "bluetooth %s", net.bt_on ? "on" : "off");
    snprintf(body, sizeof body, "%s · %s · %s", lan, wifi, bt);
    osd_message("Network", body);
}
