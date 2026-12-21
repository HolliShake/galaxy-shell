/*
 * kbd.c — the keyboard-layout indicator applet (Applets/, Sec 6).
 *
 * The Wayland port: the compositor owns the xkb keymap, so the group
 * names come straight from xkbcommon (what setxkbmap(1) configured,
 * exactly what the X11 version read from _XKB_RULES_NAMES), and the
 * active group is the compositor's own keyboard state — refreshed on
 * every panel tick so an external switcher is picked up within a
 * second.  Only layouts that publish a usable short name are shown
 * (the applet hides itself otherwise — width 0, exactly like an
 * absent battery).
 *
 * The chip: a two-letter group badge; a left click cycles to the next
 * group through the backend's group lock (the XkbLockGroup port).
 */
#include "applets.h"
#include "galaxy/wayland_internal.h"
#include <ctype.h>

/* The badge we paint: the current group's short name, uppercased. */
static char s_badge[12];
static int  s_group;              /* current layout index      */
static int  s_groups;             /* total groups (0 = hidden)  */
static char s_names[4][12];       /* per-group short names      */

/*
 * kbd_probe() — read the compositor-side keyboard state once.  The
 * group names come from the xkb keymap (the layout list the user
 * configured); the active group is the keyboard group's state.
 */
static void kbd_probe(void)
{
    int count = galaxy_kbd_group_count();
    s_groups = 0;
    s_group = 0;

    if (count > 4)
        count = 4;
    for (int i = 0; i < count; i++) {
        const char *name = galaxy_kbd_group_name(i);
        if (!name || !*name)
            continue;
        /* trim a per-layout variant ("de(node)" -> "de") and take the
         * first comma-listed token of a compound group name */
        char token[24];
        snprintf(token, sizeof token, "%s", name);
        char *sep = strpbrk(token, ",:( ");
        if (sep)
            *sep = '\0';
        if (!*token)
            continue;
        size_t len = strnlen(token, sizeof s_names[0] - 1);
        memcpy(s_names[s_groups], token, len);
        s_names[s_groups][len] = '\0';
        s_groups++;
    }
    if (s_groups < 2)
        s_groups = 0;                        /* one layout: nothing to show */

    s_group = galaxy_kbd_group_current();
    if (s_group < 0 || s_group >= s_groups)
        s_group = 0;
    size_t n = strnlen(s_names[s_group], sizeof s_badge - 1);
    memcpy(s_badge, s_names[s_group], n);
    s_badge[n] = '\0';
    for (char *q = s_badge; *q; q++)
        *q = (char)toupper((unsigned char)*q);
}

int applet_kbd_width(void)
{
    static unsigned gen = 0;
    if (gen != config_generation()) {
        gen = config_generation();
        kbd_probe();
    }
    if (!cfg_bool("keyboard.show_applet",
                  DEFAULT_CONFIG_KEYBOARD_SHOW_APPLET))
        return 0;
    if (!s_groups)
        return 0;                            /* nothing to indicate */
    int text_width = gfont_text_width(gfont_get(FONT_PANEL_BOLD), s_badge);
    return text_width + 2 * applet_status_pad() +
           (applet_status_powerline() ? 0 : 8);
}

int applet_kbd_draw(GWindow w, int x)
{
    int H = panel_height();
    kbd_probe();                 /* cheap; keeps external switches live */
    if (!s_groups)
        return x;
    int wd = gfont_text_width(gfont_get(FONT_PANEL_BOLD), s_badge)
             + 2 * applet_status_pad() +
             (applet_status_powerline() ? 0 : 8);
    if (applet_status_powerline()) {
        applet_status_chevron(w, x, wd, PAL_SECONDARY, true, true);
        GFont *font = gfont_get(FONT_PANEL_BOLD);
        gdraw_text(w, font, x + applet_status_pad(),
                   applet_status_baseline(font, 0, H), s_badge,
                   applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, wd, 24, PAL_SECONDARY);
        gdraw_text(w, gfont_get(FONT_PANEL_BOLD), x + 18, H / 2 + 5,
                   s_badge, theme_color(PAL_TEXT));
    }
    panel_region_add(x, wd, 0);
    return x + wd;
}

/*
 * applet_kbd_click() — cycle to the next layout group (the
 * XkbLockGroup port: the backend locks the group on the compositor's
 * keyboard group, no child process spawned).
 */
void applet_kbd_click(void)
{
    if (!s_groups)
        return;
    int next = (s_group + 1) % s_groups;
    galaxy_kbd_lock_group(next);
    s_group = next;
    snprintf(s_badge, sizeof s_badge, "%s", s_names[s_group]);
    for (char *q = s_badge; *q; q++)
        *q = (char)toupper((unsigned char)*q);
    panel_update();
}
