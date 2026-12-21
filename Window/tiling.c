/*
 * tiling.c — the master/stack layout (Window/).
 *
 * The focused window becomes the master on the left; the rest stack
 * evenly on the right.  Super+H / Super+L adjust the master ratio,
 * Super+T toggles the mode (per workspace, see Common/state.c), and
 * dragging a tiled window pops it out into floating mode automatically
 * (see frames.c).
 */
#include "galaxy/galaxy.h"

/*
 * tileable() — may client <c> participate in the layout?
 * Only visible, non-floating windows of the current workspace tile:
 * transients (dialogs), docks, minimized (iconified to the taskbar)
 * and pinned (fullscreen/maximized) windows keep their own geometry.
 */
static bool tileable(Client *c)
{
    return c->ws == ws_current && !c->hidden && !c->minimized && !c->floating &&
           !c->transient && !c->dock && !c->fullscreen && !c->maximized;
}

/*
 * wm_arrange() — recompute the master/stack layout of the current
 * workspace (a no-op if it is floating).
 *
 * STABILITY: the work area is resolved through wm_output_box() — the
 * output of the FOCUSED WINDOW, not of the pointer (Window/wm.c), so
 * the layout cannot re-flow just because the mouse crossed monitors.
 * The arrangement is also IDEMPOTENT: every client gets a fully
 * derived target (master or stack slot, never both, never neither) and
 * the master/stack split is computed once from the clamped ratio, so
 * consecutive wm_arrange() calls with unchanged inputs produce
 * byte-identical geometry — the guard against a churning, "jumping"
 * tile.  All frame geometry changes funnel through frame_set_geometry(),
 * which applies size hints and clamps.  Configurable outer gaps inset
 * the work area, while inner gaps separate the master and stack and
 * each stack row.
 */
void wm_arrange(void)
{
    if (!ws_tiling[ws_current])
        return;                          /* this workspace floats */

    Client *list[128];
    int n = 0;
    for (Client *c = g_clients; c && n < 128; c = c->next)
        if (tileable(c))                 /* MRU order: master is the */
            list[n++] = c;               /* focused window         */
    if (!n)
        return;                          /* nothing to lay out */

    int outer_gap = cfg_int("tiling.outer_gap",
                            DEFAULT_CONFIG_TILING_OUTER_GAP, 0, 40);
    int inner_gap = cfg_int("tiling.inner_gap",
                            DEFAULT_CONFIG_TILING_INNER_GAP, 0, 40);

    /* The usable work area (per output — keyed on the focused window,
     * see the stability note above), below the panel, clear of
     * reserved dock and external strut bands (ewmh_workarea). */
    int wx, wy, ww, wh;
    wm_workarea(&wx, &wy, &ww, &wh);
    const int ax = wx + outer_gap;
    const int ay = wy + outer_gap;
    const int aw = ww - 2 * outer_gap;
    const int ah = wh - 2 * outer_gap;
    if (aw < 60 || ah < 60)              /* too small to bother */
        return;
    if (inner_gap >= aw)
        inner_gap = aw - 1;
    if (n > 2 && inner_gap * (n - 2) >= ah)
        inner_gap = (ah - 1) / (n - 1);

    for (int i = 0; i < n; i++)
        compositor_layout_transition_begin(list[i]->frame);

    /* the focused window is the master */
    Client *master = nullptr;
    if (g_focused && tileable(g_focused)) {
        master = g_focused;
    } else {
        for (int i = 0; i < n; i++) {    /* focus elsewhere: first tileable */
            if (list[i] == g_focused) { master = list[i]; break; }
        }
        if (!master)
            master = list[0];
    }

    /* clamp the master column ratio into [0.25, 0.75] */
    double ratio = ws_master_ratio[ws_current];
    if (ratio < 0.25) ratio = 0.25;
    if (ratio > 0.75) ratio = 0.75;

    if (n == 1) {                        /* a single window takes it all */
        frame_set_geometry(master, ax, ay, aw, ah);
        compositor_layout_transition_end(master->frame, master->x,
                                         master->y, master->w, master->h);
        return;
    }

    /* Master column on the left; the stack fills the remaining width. */
    int columns_width = aw - inner_gap;
    int mw = (int)(columns_width * ratio);
    int sx = ax + mw + inner_gap;
    int swd = columns_width - mw;
    int each = (ah - (n - 2) * inner_gap) / (n - 1);

    frame_set_geometry(master, ax, ay, mw, ah);

    /* stack the rest top to bottom, gap between rows */
    int y = ay;
    for (int i = 0; i < n; i++) {
        if (list[i] == master)
            continue;                    /* the master is already placed */
        frame_set_geometry(list[i], sx, y, swd, each);
        y += each + inner_gap;
    }

    for (int i = 0; i < n; i++)
        compositor_layout_transition_end(list[i]->frame, list[i]->x,
                                         list[i]->y, list[i]->w, list[i]->h);
}
