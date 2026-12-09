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
 * Gathers the tileable clients (bounded at 128), picks the master (the
 * focused window, or the MRU-first client if the focus is elsewhere)
 * and lays the rest in an even stack next to it.  All frame geometry
 * changes funnel through frame_set_geometry(), which applies size
 * hints and clamps.  The free area leaves a GALAXY_GAP margin, starts
 * below the panel and keeps a gap between the master column and the
 * stack; the stack windows share the remaining height evenly.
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

    /* Free area: below the panel, with the floating dock overlaying it. */
    const int ax = GALAXY_GAP;
    const int ay = panel_height() + GALAXY_GAP;
    const int aw = sw - 2 * GALAXY_GAP;
    const int ah = sh - panel_height() - taskbar_workarea_height() -
                   2 * GALAXY_GAP;
    if (aw < 60 || ah < 60)              /* too small to bother */
        return;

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

    /* master column on the left; the stack fills the rest */
    int mw = (int)(aw * ratio);          /* master column width          */
    int sx = ax + mw + GALAXY_GAP;       /* stack x origin               */
    int swd = aw - mw - GALAXY_GAP;      /* stack width                  */
    int each = (ah - (n - 2) * GALAXY_GAP) / (n - 1);   /* stack row height */

    frame_set_geometry(master, ax, ay, mw - GALAXY_GAP, ah);

    /* stack the rest top to bottom, gap between rows */
    int y = ay;
    for (int i = 0; i < n; i++) {
        if (list[i] == master)
            continue;                    /* the master is already placed */
        frame_set_geometry(list[i], sx, y, swd, each);
        y += each + GALAXY_GAP;
    }

    for (int i = 0; i < n; i++)
        compositor_layout_transition_end(list[i]->frame, list[i]->x,
                                         list[i]->y, list[i]->w, list[i]->h);
}
