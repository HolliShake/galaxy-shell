/*
 * state.c — GalaxyShell global state definitions (Common/).
 *
 * Every module of the shell shares one Xlib connection and one event
 * loop; these globals are the "single source of truth" they communicate
 * through.  They are declared extern in include/galaxy/galaxy.h and
 * defined exactly once, here.
 */
#include "galaxy/galaxy.h"

/* --- X connection ---------------------------------------------------- */

Display *dpy          = nullptr;  /* the one shared Xlib connection       */
int      nscreen      = 0;        /* screen index ("screen" is a libc
                                     symbol; renamed to avoid the clash)  */
Window   root         = None;     /* root window of nscreen              */
int      sw           = 0;        /* screen width in pixels (sw/sh are
                                     cached so hot paths never call
                                     DisplayWidth/Height)                 */
int      sh           = 0;        /* screen height in pixels              */

/* --- lifecycle ------------------------------------------------------- */

bool     g_running    = true;     /* main loop runs while true; the signal
                                     handlers and Super+Shift+Escape
                                     clear it for a graceful shutdown     */

/* --- rendering mode -------------------------------------------------- */

bool     g_composite  = false;    /* compositor active (Manual redirect):
                                     true = we repaint the whole scene at
                                     the animation rate, false = classic
                                     server-side rendering                */
bool     g_have_argb  = false;    /* a 32-bit TrueColor visual exists;
                                     glass surfaces can be translucent    */
Visual  *g_argb_visual = nullptr; /* that 32-bit visual (ARGB windows)    */
Colormap g_argb_cmap  = None;     /* colormap created for g_argb_visual   */

/* --- workspaces ------------------------------------------------------ */

/* Names shown in the panel pills and the workspace OSD; index i is
 * workspace i (0 = first, Super+1).  Beyond the six built-ins the
 * entries are filled by state_apply_workspaces() as "Workspace 7", …
 * or from the config's name list. */
const char *ws_names[GALAXY_WS_MAX] = {
    "Aurora", "Nebula", "Pulsar", "Quasar", "Stellar", "Event Horizon"
};

/* The live desktop count ([workspaces] count, 1..GALAXY_WS_MAX). */
int    ws_count   = 6;

int    ws_current = 0;            /* workspace index currently displayed */

/* Whether each workspace starts tiled (master/stack) or floating.
 * Super+T toggles the current workspace's entry at runtime. */
bool   ws_tiling[GALAXY_WS_MAX]      = { true, false, true, false, false, false };

/* Master column width as a fraction of the free area, per workspace;
 * Super+H / Super+L nudge it by 0.05 within [0.25, 0.75]. */
double ws_master_ratio[GALAXY_WS_MAX] = { 0.55, 0.55, 0.55, 0.55, 0.55, 0.55 };

/*
 * state_apply_workspaces() — apply the configured workspace count,
 * names and per-workspace tiling defaults onto the built-in tables.
 * Called once from main() after config_load().
 *
 * [workspaces] count  = 6                      (1..12; Super+1..9 needs 9)
 * [workspaces] names  = "Aurora,Nebula,Pulsar,Quasar,Stellar,Event Horizon"
 * [workspaces] tiling = "1,0,1,0,0,0"
 *
 * Shorter lists keep the built-ins for the remaining slots; slots past
 * the built-in six get numbered names ("Workspace 7", …).  Every name
 * is copied into a private buffer so the config store stays its own.
 */
void state_apply_workspaces(void)
{
    ws_count = cfg_int("workspaces.count", 6, 1, GALAXY_WS_MAX);
    static char owned[GALAXY_WS_MAX][40];
    for (int i = 6; i < GALAXY_WS_MAX; i++)    /* number the extras */
        snprintf(owned[i], sizeof owned[i], "Workspace %d", i + 1);

    const char *names = cfg_str("workspaces.names", "");
    if (names && *names) {
        char buf[512];
        snprintf(buf, sizeof buf, "%s", names);
        char *save = nullptr;
        int i = 0;
        for (char *tok = strtok_r(buf, ",", &save);
             tok && i < ws_count;
                 tok = strtok_r(nullptr, ",", &save), i++) {
            snprintf(owned[i], sizeof owned[i], "%.38s", tok);
            ws_names[i] = owned[i];
        }
    }
    for (int i = 0; i < GALAXY_WS_MAX; i++)   /* unconfigured slots */
        if (!ws_names[i])
            ws_names[i] = owned[i];

    const char *tiling = cfg_str("workspaces.tiling", "");
    if (tiling && *tiling) {
        char buf[128];
        snprintf(buf, sizeof buf, "%s", tiling);
        char *save = nullptr;
        int i = 0;
        for (char *tok = strtok_r(buf, ",", &save);
             tok && i < ws_count;
                 tok = strtok_r(nullptr, ",", &save), i++)
            ws_tiling[i] = atoi(tok) != 0;
    }
}

/* --- client list ----------------------------------------------------- */

Client *g_clients = nullptr;      /* all managed clients, MRU order:
                                     the focused client is always first,
                                     which is what Super+Tab walks       */
Client *g_focused = nullptr;     /* the focused client (or nullptr)      */

/* --- shell windows --------------------------------------------------- */

Window  g_panel_win = None;      /* the top panel window (Panel/)        */
