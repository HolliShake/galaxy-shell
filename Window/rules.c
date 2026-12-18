/*
 * rules.c — per-window rules from galaxy.conf (Window/, section 7).
 *
 * The [rules] section assigns properties to windows when they are
 * managed, matched by WM_CLASS (res_class or res_name, case-insensitive
 * — the same identity the dock pins apps by):
 *
 *   [rules]
 *   firefox     = workspace 2, floating
 *   galaxy-test = size 800x600
 *
 * A rule value is a comma-separated list of properties:
 *   workspace N   place the window on workspace N (1-based)
 *   floating      never tile it: keep its own geometry
 *   sticky        pin it to every workspace (_NET_WM_STATE_STICKY)
 *   size WxH      resize it to W x H
 * Unknown properties are ignored (with a log line), so a typo cannot
 * break window management. Rules apply at manage time only — they set
 * the window's initial state, they are not enforced afterwards.
 */
#include "galaxy/galaxy.h"

/*
 * class_matches() — does rule <name> match client <c>?  Case-insensitive
 * against the WM_CLASS resource class and name.  The class hint's
 * strings are owned by Xlib (XGetClassHint allocates); copy first,
 * free after.
 */
static bool class_matches(const char *name, Client *c)
{
    if (!name || !*name)
        return false;
    char cls[96] = "", res[96] = "";
    XClassHint hint = { 0 };
    bool matched = false;
    if (XGetClassHint(dpy, c->win, &hint)) {
        if (hint.res_class)
            snprintf(cls, sizeof cls, "%s", hint.res_class);
        if (hint.res_name)
            snprintf(res, sizeof res, "%s", hint.res_name);
        matched = strcasecmp(name, cls) == 0 ||
                  strcasecmp(name, res) == 0;
    }
    if (hint.res_class)
        XFree(hint.res_class);
    if (hint.res_name)
        XFree(hint.res_name);
    return matched;
}

/*
 * parse_size() — "800x600" (lowercase x) -> *w, *h.
 */
static bool parse_size(const char *text, int *w, int *h)
{
    int a = 0, b = 0;
    char sep = 0;
    if (sscanf(text, "%d%c%d", &a, &sep, &b) == 3 && sep == 'x' &&
            a > 0 && b > 0) {
        *w = a;
        *h = b;
        return true;
    }
    return false;
}

/*
 * apply_property() — one comma-separated property of the rule.
 */
static void apply_property(Client *c, const char *prop)
{
    while (*prop == ' ' || *prop == '\t')
        prop++;
    if (strncmp(prop, "workspace ", 10) == 0) {
        int ws = atoi(prop + 10) - 1;         /* the rule is 1-based */
        if (ws >= 0 && ws < ws_count && ws != c->ws)
            c->ws = ws;   /* wm_manage() hides the frame when it maps
                            * on a workspace that is not in view */
    } else if (strcasecmp(prop, "floating") == 0) {
        c->floating = true;
    } else if (strcasecmp(prop, "sticky") == 0) {
        c->sticky = true;        /* pinned to every workspace at birth */
    } else if (strncasecmp(prop, "size ", 5) == 0) {
        int w = 0, h = 0;
        if (parse_size(prop + 5, &w, &h)) {
            /* keep the client's content size; the frame grows around */
            int dec_w = c->w - c->decw, dec_h = c->h - c->dech;
            frame_set_geometry(c, c->x, c->y, w + dec_w, h + dec_h);
        }
    } else if (*prop) {
        fprintf(stderr, GALAXY_NAME ": window rule property '%s' is "
                "unknown (workspace N, floating, size WxH)\n", prop);
    }
}

/* One [rules] entry, filtered by its "rules." prefix. */
typedef struct {
    Client *c;
    bool applied;
} RuleScan;

static void rule_visit(const char *key, const char *val, void *user)
{
    RuleScan *scan = user;
    if (strncmp(key, "rules.", 6) != 0)
        return;
    if (!class_matches(key + 6, scan->c))
        return;
    char value[192];
    snprintf(value, sizeof value, "%s", val);
    char *save = nullptr;
    for (char *prop = strtok_r(value, ",", &save); prop;
         prop = strtok_r(nullptr, ",", &save))
        apply_property(scan->c, prop);
    scan->applied = true;
}

/*
 * wm_apply_rules() — set <c>'s initial workspace, floating state and
 * geometry from galaxy.conf [rules].  Called from wm_manage() before
 * the first layout, so a ruled window never flashes in the wrong
 * place.  The rule value is copied because the config store owns it.
 */
void wm_apply_rules(Client *c)
{
    RuleScan scan = { c, false };
    config_foreach(rule_visit, &scan);
}
