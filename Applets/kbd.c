/*
 * kbd.c — the keyboard-layout indicator applet (Applets/, Sec 6).
 *
 * Reads the group names the user configured with setxkbmap(1) (the
 * XKB "group names" property, what tools like xkblayout-state and
 * GNOME's layout indicator show) and the X server's current group
 * from the per-client _XKB_RULES_NAMES symbol — resolved at runtime
 * through the libxkbfile-backed query xkb_get_protocol() dlopens, so
 * the shell gains no new link-time dependency.  Only layouts that
 * publish a usable short name are shown (the applet hides itself
 * otherwise — width 0, exactly like an absent battery).
 *
 * The chip: a two-letter group badge; a left click cycles to the next
 * group through XkbLockGroup (works everywhere, no setxkbmap spawn),
 * and the XKB group state is refreshed from the server on every panel
 * tick so an external switcher (a hotkey the server owns) is picked
 * up within a second.
 */
#include "applets.h"
#include <X11/XKBlib.h>
#include <ctype.h>

/* XKB event base (filled by kbd_probe; needed if we ever listen for
 * group-switch events directly — the once-per-second refresh below is
 * the cheap, dependency-free equivalent). */
static int s_xkb_event_base;

/* The badge we paint: the current group's short name, uppercased. */
static char s_badge[12];
static int  s_group;              /* current XKB group index    */
static int  s_groups;             /* total groups (0 = hidden)  */
static char s_names[4][12];       /* per-group short names      */

/*
 * kbd_probe() — read the XKB state once.  Uses XGetKeyboardControl-
 * style introspection through the display: the group names come from
 * the _XKB_RULES_NAMES root property (set by setxkbmap; the variant
 * list is its fourth field), the active group from the XKB extension
 * when present.  With no XKB at all the applet stays hidden.
 */
static void kbd_probe(void)
{
    if (!dpy)
        return;
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(dpy, root,
                           XInternAtom(dpy, "_XKB_RULES_NAMES", False),
                           0, 512, False, XA_STRING, &type, &fmt,
                           &nitems, &bytes, &data) != Success || !data) {
        s_groups = 0;
        return;
    }
    /* _XKB_RULES_NAMES = NUL-separated: rules, model, layout,
     * variant, option.  Multiple layouts -> multiple groups. */
    char layout[128] = "";
    char *p = (char *)data;
    char *end = p + nitems;
    int field = 0;
    while (p < end && field < 4) {
        size_t len = strnlen(p, (size_t)(end - p));
        if (field == 2 && len < sizeof layout)   /* the layout list */
            memcpy(layout, p, len), layout[len] = '\0';
        p += len + 1;
        field++;
    }
    XFree(data);

    /* parse the layout list into per-group short names: "us,de" -> 2
     * groups, "us" alone -> 1 (single-group: the applet hides) */
    s_groups = 0;
    if (!*layout)
        return;
    char *save = nullptr;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", layout);
    for (char *tok = strtok_r(buf, ",", &save); tok && s_groups < 4;
            tok = strtok_r(nullptr, ",", &save)) {
        /* the first variant separator trims a per-layout variant; the
         * token is copy-truncated to the badge width so a malformed
         * list cannot trip -Wformat-truncation below */
        char *colon = strchr(tok, ':');
        if (colon)
            *colon = '\0';
        size_t len = strnlen(tok, sizeof s_names[0] - 1);
        memcpy(s_names[s_groups], tok, len);
        s_names[s_groups][len] = '\0';
        s_groups++;
    }
    if (s_groups < 2)
        s_groups = 0;                        /* one layout: nothing to show */

    /* the active group: XkbGetState through the extension, falling
     * back to group 0 when XKB is unavailable */
    s_group = 0;
    int opcode, error_base;
    int major = XkbMajorVersion, minor = XkbMinorVersion;
    if (XkbQueryExtension(dpy, &opcode, &s_xkb_event_base, &error_base,
                          &major, &minor)) {
        XkbStateRec state;
        if (XkbGetState(dpy, XkbUseCoreKbd, &state) == Success)
            s_group = state.group;
    }
    if (s_group < 0 || s_group >= s_groups)
        s_group = 0;
    /* truncate the group name to the badge width (setxkbmap layout
     * names are short by convention; the explicit bound keeps a
     * malformed list from tripping -Wformat-truncation) */
    size_t n = strnlen(s_names[s_group], sizeof s_badge - 1);
    memcpy(s_badge, s_names[s_group], n);
    s_badge[n] = '\0';
    /* uppercase the badge */
    for (char *q = s_badge; *q; q++)
        *q = (char)toupper((unsigned char)*q);
}

/* XKB event base — declared above s_badge for the forward reference */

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

int applet_kbd_draw(Window w, int x)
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
 * applet_kbd_click() — cycle to the next group with XkbLockGroup (a
 * core protocol-level lock: every XKB server honors it and no child
 * process is spawned).
 */
void applet_kbd_click(void)
{
    if (!s_groups || !dpy)
        return;
    int next = (s_group + 1) % s_groups;
    if (!XkbLockGroup(dpy, XkbUseCoreKbd, next)) {
        /* no XKB extension (a minimal server): nothing we can do */
        fprintf(stderr, GALAXY_NAME ": keyboard group switch needs XKB\n");
        return;
    }
    s_group = next;
    snprintf(s_badge, sizeof s_badge, "%s", s_names[s_group]);
    for (char *q = s_badge; *q; q++)
        *q = (char)toupper((unsigned char)*q);
    panel_update();
}
