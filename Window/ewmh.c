/*
 * ewmh.c — EWMH/_NET and ICCCM protocol support (Window/): the
 * properties that make GalaxyShell a well-behaved citizen (pagers,
 * taskbars, apps that ask to be fullscreen or moved to another
 * desktop).
 *
 * Two halves: publishing state (which desktops exist, which is
 * current, which clients are managed, which is active, per-client
 * state and allowed actions) and consuming requests — _NET client
 * messages let external tools (and Tools/galaxy-test) switch desktops,
 * activate, close, move and fullscreen windows exactly like a user
 * would.
 */
#include "galaxy/galaxy.h"

/* --- ICCCM atoms (some read via macros like XA_WM_NAME, some here) -- */

Atom a_wm_protocols, a_wm_delete_window, a_wm_take_focus, a_wm_state;
Atom a_wm_normal_hints_client;                 /* XA_WM_NORMAL_HINTS  */
Atom a_wm_transient_for;                        /* XA_WM_TRANSIENT_FOR */

/* --- EWMH atoms: everything we publish or accept --------------------- */

Atom a_net_supported, a_net_number_of_desktops, a_net_desktop_names;
Atom a_net_current_desktop, a_net_active_window, a_net_client_list;
Atom a_net_client_list_stacking, a_net_close_window;
Atom a_net_wm_name, a_net_wm_state, a_net_wm_state_fullscreen;
Atom a_net_wm_state_maximized_vert, a_net_wm_state_maximized_horz;
Atom a_net_wm_state_demands_attention, a_net_wm_state_skip_taskbar;
Atom a_net_wm_desktop, a_net_wm_window_type;
Atom a_net_wm_state_sticky;      /* _NET_WM_STATE_STICKY (Sec 7)   */
Atom a_net_wm_state_above;       /* _NET_WM_STATE_ABOVE (keep on top) */
Atom a_net_showing_desktop;      /* _NET_SHOWING_DESKTOP root hint */
Atom a_net_wm_fullscreen_monitors; /* _NET_WM_FULLSCREEN_MONITORS  */
Atom a_net_wm_window_type_dock, a_net_wm_window_type_dialog;
Atom a_net_wm_window_type_utility, a_net_wm_window_type_splash;
Atom a_net_wm_window_type_toolbar, a_net_wm_window_type_menu;
Atom a_net_wm_window_type_tooltip;
Atom a_net_wm_moveresize;
Atom a_net_wm_allowed_actions, a_net_wm_action_move, a_net_wm_action_resize;
Atom a_net_wm_action_close, a_net_wm_action_fullscreen, a_net_wm_action_maximize;
Atom a_net_wm_icon;
Atom a_net_wm_window_opacity;   /* _NET_WM_WINDOW_OPACITY (per-window) */
Atom a_net_workarea;
Atom a_net_supporting_wm_check;
Atom a_net_frame_extents;     /* _NET_FRAME_EXTENTS (per-client) */
/* EWMH conformance additions (Docs/FREEDESKTOP-CONFORMANCE.md):
 * the desktop geometry/viewport hints a pager may read, the HIDDEN
 * state every external taskbar relies on, and strut reservation. */
Atom a_net_desktop_viewport, a_net_desktop_geometry;
Atom a_net_wm_state_hidden, a_net_wm_state_skip_taskbar;
Atom a_net_wm_strut, a_net_wm_strut_partial;
Atom a_net_restack_window;
Atom a_wm_change_state;        /* ICCCM 4.1.4 — client-side iconify */

/* Private (non-EWMH) shell-control atom: root ClientMessages that
 * ask the shell to open its overlays.  Used by Tools/galaxy-settings
 * and scripts — see the handler in ewmh_client_message(). */
static Atom a_galaxy_command;

/* _GTK_FRAME_EXTENTS (the GTK CSD contract): a GTK client that draws its
 * own decorations and shadow publishes this property on its toplevel
 * window with the shadow margins, but only after checking that the WM
 * listed the atom in _NET_SUPPORTED.  In that same situation GTK also
 * switches the client window to a 32-bit ARGB visual — the one thing
 * that lets a gtk.css border-radius keep its corners transparent
 * instead of pasting the backing store's undefined pixels there.
 * The shell advertises the atom for exactly that purpose (popup
 * menus!) and never reads the property as a decoration request:
 * window decoration is forced shell-side, non-overridable. */
Atom a_gtk_frame_extents;

/* supported — the atom list published as _NET_SUPPORTED (what a pager
 * may rely on us understanding).  Sized for every atom we register. */
static Atom supported[64];

/*
 * set_atoms() — intern every protocol atom once, in one batch, and
 * hand them out to the globals above.
 *
 * The names[] table and the assignments below must stay in exactly
 * the same order: atom i of the table goes to the i-th assignment.
 */
static void set_atoms(void)
{
    static const char *names[] = {
        "WM_PROTOCOLS", "WM_DELETE_WINDOW", "WM_TAKE_FOCUS", "WM_STATE",
        "WM_TRANSIENT_FOR", "WM_CHANGE_STATE",
        "_NET_SUPPORTED", "_NET_NUMBER_OF_DESKTOPS", "_NET_DESKTOP_NAMES",
        "_NET_CURRENT_DESKTOP", "_NET_ACTIVE_WINDOW", "_NET_CLIENT_LIST",
        "_NET_CLIENT_LIST_STACKING", "_NET_CLOSE_WINDOW",
        "_NET_DESKTOP_VIEWPORT", "_NET_DESKTOP_GEOMETRY",
        "_NET_RESTACK_WINDOW", "_NET_SHOWING_DESKTOP",
        "_NET_WM_NAME", "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN",
        "_NET_WM_STATE_MAXIMIZED_VERT", "_NET_WM_STATE_MAXIMIZED_HORZ",
        "_NET_WM_STATE_DEMANDS_ATTENTION", "_NET_WM_STATE_SKIP_TASKBAR",
        "_NET_WM_STATE_HIDDEN", "_NET_WM_STATE_STICKY",
        "_NET_WM_STATE_ABOVE",
        "_NET_WM_STRUT", "_NET_WM_STRUT_PARTIAL",
        "_NET_WM_DESKTOP", "_NET_WM_WINDOW_TYPE",
        "_NET_WM_WINDOW_TYPE_DOCK", "_NET_WM_WINDOW_TYPE_DIALOG",
        "_NET_WM_WINDOW_TYPE_UTILITY", "_NET_WM_WINDOW_TYPE_SPLASH",
        "_NET_WM_WINDOW_TYPE_TOOLBAR", "_NET_WM_WINDOW_TYPE_MENU",
        "_NET_WM_WINDOW_TYPE_TOOLTIP",
        "_NET_WM_ALLOWED_ACTIONS", "_NET_WM_ACTION_MOVE",
        "_NET_WM_ACTION_RESIZE", "_NET_WM_ACTION_CLOSE",
        "_NET_WM_ACTION_FULLSCREEN", "_NET_WM_ACTION_MAXIMIZE",
        "_NET_WORKAREA", "_NET_WM_ICON", "_NET_WM_WINDOW_OPACITY",
        "_NET_SUPPORTING_WM_CHECK", "_NET_WM_MOVERESIZE",
        "_NET_WM_FULLSCREEN_MONITORS",
        "_NET_FRAME_EXTENTS",
        "_GTK_FRAME_EXTENTS",
        /* keep a_net_wm_name last-ish; XA_WM_NAME is a standard atom */
    };
    enum { N = sizeof names / sizeof names[0] };
    (void)N;
    Atom atoms[N];
    for (size_t i = 0; i < N; i++)             /* intern the whole batch */
        atoms[i] = XInternAtom(dpy, names[i], False);

    /* hand the atoms out — MUST follow the table order above */
    size_t i = 0;
    a_wm_protocols        = atoms[i++];
    a_wm_delete_window    = atoms[i++];
    a_wm_take_focus       = atoms[i++];
    a_wm_state            = atoms[i++];
    a_wm_transient_for   = atoms[i++];
    a_wm_change_state     = atoms[i++];
    a_net_supported        = atoms[i++];
    a_net_number_of_desktops = atoms[i++];
    a_net_desktop_names   = atoms[i++];
    a_net_current_desktop = atoms[i++];
    a_net_active_window   = atoms[i++];
    a_net_client_list     = atoms[i++];
    a_net_client_list_stacking = atoms[i++];
    a_net_close_window    = atoms[i++];
    a_net_desktop_viewport = atoms[i++];
    a_net_desktop_geometry = atoms[i++];
    a_net_restack_window  = atoms[i++];
    a_net_showing_desktop = atoms[i++];
    a_net_wm_name         = atoms[i++];
    a_net_wm_state        = atoms[i++];
    a_net_wm_state_fullscreen = atoms[i++];
    a_net_wm_state_maximized_vert = atoms[i++];
    a_net_wm_state_maximized_horz = atoms[i++];
    a_net_wm_state_demands_attention = atoms[i++];
    a_net_wm_state_skip_taskbar = atoms[i++];
    a_net_wm_state_hidden = atoms[i++];
    a_net_wm_state_sticky = atoms[i++];
    a_net_wm_state_above = atoms[i++];
    a_net_wm_strut        = atoms[i++];
    a_net_wm_strut_partial = atoms[i++];
    a_net_wm_desktop      = atoms[i++];
    a_net_wm_window_type  = atoms[i++];
    a_net_wm_window_type_dock = atoms[i++];
    a_net_wm_window_type_dialog = atoms[i++];
    a_net_wm_window_type_utility = atoms[i++];
    a_net_wm_window_type_splash = atoms[i++];
    a_net_wm_window_type_toolbar = atoms[i++];
    a_net_wm_window_type_menu = atoms[i++];
    a_net_wm_window_type_tooltip = atoms[i++];
    a_net_wm_allowed_actions = atoms[i++];
    a_net_wm_action_move  = atoms[i++];
    a_net_wm_action_resize = atoms[i++];
    a_net_wm_action_close = atoms[i++];
    a_net_wm_action_fullscreen = atoms[i++];
    a_net_wm_action_maximize = atoms[i++];
    a_net_workarea        = atoms[i++];
    a_net_wm_icon         = atoms[i++];
    a_net_wm_window_opacity = atoms[i++];
    a_net_supporting_wm_check = atoms[i++];
    a_net_wm_moveresize = atoms[i++];
    a_net_wm_fullscreen_monitors = atoms[i++];
    a_net_frame_extents = atoms[i++];
    a_gtk_frame_extents = atoms[i++];

    /* private control atom — deliberately NOT in _NET_SUPPORTED,
     * it is not part of the EWMH spec */
    a_galaxy_command = XInternAtom(dpy, "_GALAXY_COMMAND", False);
}

/*
 * ewmh_init() — publish the root-level EWMH state once at startup:
 * _NET_SUPPORTED (the capabilities list), the desktop count and their
 * names (NUL-separated UTF-8, per spec), and the usable work area
 * (everything below the panel and above any reserved dock area).
 * The current desktop is published by
 * ewmh_update_current_desktop() since it changes at runtime.
 */
void ewmh_init(void)
{
    set_atoms();

    size_t n = 0;                              /* build the supported list */
    supported[n++] = a_net_supported;
    supported[n++] = a_net_number_of_desktops;
    supported[n++] = a_net_desktop_names;
    supported[n++] = a_net_desktop_viewport;
    supported[n++] = a_net_desktop_geometry;
    supported[n++] = a_net_current_desktop;
    supported[n++] = a_net_active_window;
    supported[n++] = a_net_client_list;
    supported[n++] = a_net_client_list_stacking;
    supported[n++] = a_net_close_window;
    supported[n++] = a_net_wm_name;
    supported[n++] = a_net_wm_state;
    supported[n++] = a_net_wm_state_fullscreen;
    supported[n++] = a_net_wm_state_maximized_vert;
    supported[n++] = a_net_wm_state_maximized_horz;
    supported[n++] = a_net_wm_state_demands_attention;
    supported[n++] = a_net_wm_state_hidden;
    supported[n++] = a_net_wm_desktop;
    supported[n++] = a_net_wm_window_type;
    supported[n++] = a_net_wm_allowed_actions;
    supported[n++] = a_net_workarea;
    supported[n++] = a_net_wm_icon;          /* we read taskbar icons */
    supported[n++] = a_net_wm_moveresize;
    supported[n++] = a_net_restack_window;
    supported[n++] = a_net_wm_state_sticky;
    supported[n++] = a_net_wm_state_above;
    supported[n++] = a_net_showing_desktop;
    supported[n++] = a_net_wm_fullscreen_monitors;
    supported[n++] = a_net_supporting_wm_check;
    supported[n++] = a_net_frame_extents;
    /* GTK looks this up before it allows RGBA client-side decorations:
     * without it GTK menus and CSD windows render border-radius corners
     * over an opaque 24-bit visual — the "black square corners" bug. */
    supported[n++] = a_gtk_frame_extents;
    XChangeProperty(dpy, root, a_net_supported, XA_ATOM, 32, PropModeReplace,
                     (unsigned char *)supported, (int)n);

    long nd = ws_count;                     /* the live desktop count */
    XChangeProperty(dpy, root, a_net_number_of_desktops, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&nd, 1);

    /* desktop names, NUL separated */
    char buf[256];
    int len = 0;
    for (int i = 0; i < ws_count; i++) {
        int l = (int)strlen(ws_names[i]);
        if (len + l + 1 > (int)sizeof buf)     /* stay in the buffer */
            break;
        memcpy(buf + len, ws_names[i], (size_t)l + 1);   /* copy the NUL too */
        len += l + 1;
    }
    XChangeProperty(dpy, root, a_net_desktop_names,
                    XInternAtom(dpy, "UTF8_STRING", False), 8, PropModeReplace,
                    (unsigned char *)buf, len);

    /*
     * _NET_DESKTOP_VIEWPORT: one x/y pair per desktop.  GalaxyShell has
     * no viewports (each desktop is the whole screen), so every pair is
     * (0,0) — exactly what the EWMH says a pager may assume for a WM
     * without large-desktop support, and what it needs to find the
     * property anyway.
     */
    long zeros[GALAXY_WS_MAX * 2];
    for (int i = 0; i < ws_count * 2; i++)
        zeros[i] = 0;
    XChangeProperty(dpy, root, a_net_desktop_viewport, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)zeros, ws_count * 2);

    /* _NET_DESKTOP_GEOMETRY: the current desktop is the whole screen. */
    ewmh_update_desktop_geometry();

    /*
     * The panel and any reserved dock area are excluded from the work
     * area, as are the struts of dock-type clients (_NET_WM_STRUT /
     * _NET_WM_STRUT_PARTIAL).  Published as 4 values per desktop, per
     * the EWMH format for _NET_WORKAREA.
     */
    ewmh_update_workarea();

    /*
     * _NET_SUPPORTING_WM_CHECK (EWMH 1.3): a shell-owned window that
     * pagers use to detect the WM.  It carries the WM's name in
     * _NET_WM_NAME; the root also points at it.  This is the property
     * pagers check first, so it belongs in the very first init.
     */
    Window check = XCreateSimpleWindow(dpy, root, -4096, -4096, 1, 1, 0,
                                       0, 0);
    XChangeProperty(dpy, check, a_net_supporting_wm_check, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)&check, 1);
    XChangeProperty(dpy, check, a_net_wm_name,
                    XInternAtom(dpy, "UTF8_STRING", False), 8,
                    PropModeReplace, (unsigned char *)GALAXY_NAME,
                    (int)strlen(GALAXY_NAME));
    XChangeProperty(dpy, root, a_net_supporting_wm_check, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)&check, 1);
    /* republish the capability list with the new atom included */
    XChangeProperty(dpy, root, a_net_supported, XA_ATOM, 32, PropModeReplace,
                     (unsigned char *)supported, (int)n);

    ewmh_update_current_desktop();
}

/*
 * ewmh_update_current_desktop() — republish _NET_CURRENT_DESKTOP
 * after every workspace switch.
 */
void ewmh_update_current_desktop(void)
{
    long d = ws_current;
    XChangeProperty(dpy, root, a_net_current_desktop, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&d, 1);
}

/*
 * External strut reservations (_NET_WM_STRUT / _NET_WM_STRUT_PARTIAL):
 * the per-edge space dock-type clients ask the shell to keep free —
 * a third-party panel, a standalone dock.  The maxima over all managed
 * dock clients are combined with the shell's own panel height and dock
 * band into the published work area and the tiling region.
 */
static struct { int l, r, t, b; } s_struts = { 0, 0, 0, 0 };

/*
 * ewmh_workarea() — the usable work area {x,y,w,h}: the screen minus
 * the shell's panel, the intellihide dock band and any external strut
 * reservations.  Every layout decision (tiling, snapping, maximizing)
 * draws its region through here, so struts move everything at once.
 */
void ewmh_workarea(int *x, int *y, int *w, int *h)
{
    if (x) *x = s_struts.l;
    if (y) *y = panel_height() + s_struts.t;
    if (w) *w = sw - s_struts.l - s_struts.r;
    if (h) *h = sh - panel_height() - taskbar_workarea_height() -
                s_struts.t - s_struts.b;
}

/*
 * ewmh_update_workarea() — republish _NET_WORKAREA.  The EWMH format is
 * 4 x/y/width/height values PER DESKTOP (all of ours share one screen,
 * so one quadruple repeated ws_count times).
 */
void ewmh_update_workarea(void)
{
    long wa[GALAXY_WS_MAX * 4];
    int x, y, w, h;
    ewmh_workarea(&x, &y, &w, &h);
    if (w < 1)
        w = 1;
    if (h < 1)
        h = 1;
    for (int i = 0; i < ws_count; i++) {
        wa[i * 4 + 0] = x;
        wa[i * 4 + 1] = y;
        wa[i * 4 + 2] = w;
        wa[i * 4 + 3] = h;
    }
    XChangeProperty(dpy, root, a_net_workarea, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)wa, ws_count * 4);
}

/*
 * ewmh_update_desktop_geometry() — republish _NET_DESKTOP_GEOMETRY (the
 * size of the current desktop; ours is always the whole screen).
 */
void ewmh_update_desktop_geometry(void)
{
    long geo[2] = { sw, sh };
    XChangeProperty(dpy, root, a_net_desktop_geometry, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)geo, 2);
}

/*
 * ewmh_read_struts() — read one client's strut reservation into its
 * Client slot.  _NET_WM_STRUT_PARTIAL (12 cardinals) wins over the
 * legacy 4-cardinal _NET_WM_STRUT; the partial ranges along the edges
 * are not intersected — real-world panels and docks reserve whole
 * edges, and the edge widths are what the work area needs.  Only
 * dock-typed clients count: a strut on a random application window
 * must not be able to eat the screen.
 */
void ewmh_read_struts(Client *c)
{
    c->strut_valid = false;
    c->strut_l = c->strut_r = c->strut_t = c->strut_b = 0;
    if (!c->dock)
        return;                         /* struts come from panels/docks */

    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    long v[4] = { 0, 0, 0, 0 };
    bool ok = false;
    if (XGetWindowProperty(dpy, c->win, a_net_wm_strut_partial, 0, 12,
                           False, XA_CARDINAL, &type, &fmt, &nitems,
                           &bytes, &data) == Success && data) {
        if (nitems >= 4 && fmt == 32) {
            long *e = (long *)data;
            for (int i = 0; i < 4; i++)
                v[i] = e[i];
            ok = true;
        }
        XFree(data);
    }
    if (!ok) {                      /* the legacy 4-cardinal form */
        data = nullptr;
        if (XGetWindowProperty(dpy, c->win, a_net_wm_strut, 0, 4, False,
                                XA_CARDINAL, &type, &fmt, &nitems,
                                &bytes, &data) == Success && data) {
            if (nitems >= 4 && fmt == 32) {
                long *e = (long *)data;
                for (int i = 0; i < 4; i++)
                    v[i] = e[i];
                ok = true;
            }
            XFree(data);
        }
    }
    if (!ok)
        return;
    /* a reservation wider/taller than the screen itself is garbage */
    if (v[0] < 0 || v[0] > sw || v[1] < 0 || v[1] > sw ||
            v[2] < 0 || v[2] > sh || v[3] < 0 || v[3] > sh)
        return;
    c->strut_l = (int)v[0];
    c->strut_r = (int)v[1];
    c->strut_t = (int)v[2];
    c->strut_b = (int)v[3];
    c->strut_valid = v[0] || v[1] || v[2] || v[3];
}

/*
 * ewmh_struts_recheck() — recompute the global edge maxima from the
 * managed clients and, when they moved, republish _NET_WORKAREA and
 * re-tile.  Called whenever a client is managed or unmanaged or a strut
 * property changes, so the work area tracks external docks live.
 */
void ewmh_struts_recheck(void)
{
    int l = 0, r = 0, t = 0, b = 0;
    for (Client *c = g_clients; c; c = c->next) {
        if (!c->strut_valid)
            continue;
        if (c->strut_l > l) l = c->strut_l;
        if (c->strut_r > r) r = c->strut_r;
        if (c->strut_t > t) t = c->strut_t;
        if (c->strut_b > b) b = c->strut_b;
    }
    if (l == s_struts.l && r == s_struts.r &&
            t == s_struts.t && b == s_struts.b)
        return;                        /* nothing actually moved */
    s_struts.l = l; s_struts.r = r; s_struts.t = t; s_struts.b = b;
    ewmh_update_workarea();
    wm_arrange();                      /* tiled windows leave the band */
}

/*
 * ewmh_update_hidden_states() — refresh every client's _NET_WM_STATE
 * HIDDEN atom.  The EWMH expects the WM to keep it updated for windows
 * the user cannot see (minimized, or on a non-visible desktop) — that
 * is what external taskbars use to grey out or drop buttons.  Our own
 * dock tracks its own flags; this is for everyone else.
 */
void ewmh_update_hidden_states(void)
{
    for (Client *c = g_clients; c; c = c->next)
        ewmh_set_client_states(c);
}

/*
 * ewmh_update_net_client_list() — republish _NET_CLIENT_LIST (and its
 * _STACKING twin) from the MRU client list.  Called whenever a client
 * is managed or unmanaged; both properties use the same window array
 * here because the WM keeps a single order.
 */
void ewmh_update_net_client_list(void)
{
    Window wins[256];
    int n = 0;
    for (Client *c = g_clients; c && n < 256; c = c->next)   /* MRU walk */
        wins[n++] = c->win;
    if (n) {
        XChangeProperty(dpy, root, a_net_client_list, XA_WINDOW, 32,
                        PropModeReplace, (unsigned char *)wins, n);
    } else {
        /* an empty desktop must have no stale list left behind */
        XDeleteProperty(dpy, root, a_net_client_list);
        XDeleteProperty(dpy, root, a_net_client_list_stacking);
        return;
    }
    XChangeProperty(dpy, root, a_net_client_list_stacking, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)wins, n);
}

/*
 * ewmh_update_active() — republish _NET_ACTIVE_WINDOW (the focused
 * client, or None).  The long data[5] matches the spec's shape; only
 * the first word (the window) is set.
 */
void ewmh_update_active(void)
{
    long data[5] = { (long)(g_focused ? g_focused->win : None), 1, None, 0, 0 };
    XChangeProperty(dpy, root, a_net_active_window, XA_WINDOW, 32,
                    PropModeReplace, (unsigned char *)data, 1);
}

/*
 * set_client_props() — write one client's own EWMH properties: which
 * desktop it lives on (_NET_WM_DESKTOP), what a taskbar may ask it to
 * do (_NET_WM_ALLOWED_ACTIONS) and its current state atoms
 * (fullscreen / maximized pair / demands-attention).
 */
static void set_client_props(Client *c)
{
    /* STICKY windows report desktop 0xFFFFFFFF (the EWMH's "all
     * desktops" sentinel); every other window its own workspace. */
    long desk = c->sticky ? 0xFFFFFFFFl : c->ws;
    XChangeProperty(dpy, c->win, a_net_wm_desktop, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&desk, 1);

    Atom actions[] = {
        a_net_wm_action_move, a_net_wm_action_resize, a_net_wm_action_close,
        a_net_wm_action_fullscreen, a_net_wm_action_maximize,
    };
    XChangeProperty(dpy, c->win, a_net_wm_allowed_actions, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)actions, 5);

    Atom states[10];
    int n = 0;
    if (c->fullscreen) {
        states[n++] = a_net_wm_state_fullscreen;
    } else {
        /* EWMH maximize is one VERT + one HORZ atom together */
        if (c->maximized) {
            states[n++] = a_net_wm_state_maximized_vert;
            states[n++] = a_net_wm_state_maximized_horz;
        }
    }
    if (c->urgent)
        states[n++] = a_net_wm_state_demands_attention;
    /* HIDDEN: minimized, or out of sight on a non-visible desktop —
     * the state every external taskbar keys its buttons on. */
    if (c->minimized || c->hidden)
        states[n++] = a_net_wm_state_hidden;
    /* echo a skip-taskbar request the client mapped with (the shell's
     * own dock honors it through Client.skip_taskbar) */
    if (c->skip_taskbar)
        states[n++] = a_net_wm_state_skip_taskbar;
    if (c->sticky) {
        states[n++] = a_net_wm_state_sticky;
        states[n++] = a_net_wm_state_above;   /* pinned: keep on top */
    }
    if (n)
        XChangeProperty(dpy, c->win, a_net_wm_state, XA_ATOM, 32,
                        PropModeReplace, (unsigned char *)states, n);
    else
        XDeleteProperty(dpy, c->win, a_net_wm_state);
}

/*
 * ewmh_set_client_states() — refresh a client's EWMH properties
 * (published wrapper around set_client_props for the rest of the WM).
 */
void ewmh_set_client_states(Client *c)
{
    set_client_props(c);
}

/*
 * ewmh_set_frame_extents() — publish _NET_FRAME_EXTENTS, the EWMH way
 * of telling the client how much decoration the WM adds around its
 * window: { left, right, top, bottom } measured from the client's own
 * content area.  Clients that compensate for WM frames (and pagers
 * computing menu positions) read it.  Fullscreen windows carry zeros.
 */
void ewmh_set_frame_extents(Client *c)
{
    long ext[4];
    if (c->fullscreen || c->dock) {
        ext[0] = ext[1] = ext[2] = ext[3] = 0;
    } else {
        ext[0] = c->offx;
        ext[1] = c->decw - c->offx;
        ext[2] = c->offy;
        ext[3] = c->dech - c->offy;
    }
    XChangeProperty(dpy, c->win, a_net_frame_extents, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)ext, 4);
}

/*
 * client_read_content_extents() — read a client's _GTK_FRAME_EXTENTS
 * (the GTK CSD contract: the shadow margins around its content) into
 * the Client's content_* insets.
 *
 * The property is what lets a forced-decoration shell still honor the
 * *geometry* half of CSD: the client window is content + shadow, so
 * the shell frames the content (the window is placed so its content
 * fills the frame interior, shadow margins hanging outside the
 * interior, clipped away).  Validation is strict — a bogus or absurd
 * value must never move a window: anything negative, larger than a
 * plausible shadow margin (256 px), or wider/taller than the window
 * itself publishes zeros and disables the insets.
 */
void client_read_content_extents(Client *c)
{
    c->extents_valid = false;
    c->content_left = c->content_right = 0;
    c->content_top  = c->content_bottom = 0;

    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(dpy, c->win, a_gtk_frame_extents, 0, 4, False,
                           XA_CARDINAL, &type, &fmt, &nitems, &bytes,
                           &data) != Success || !data) {
        if (data)
            XFree(data);
        return;                             /* not a CSD client */
    }
    bool ok = nitems == 4 && fmt == 32;
    long v[4] = { 0, 0, 0, 0 };
    if (ok) {
        long *e = (long *)data;
        for (int i = 0; i < 4; i++) {
            v[i] = e[i];
            if (v[i] < 0 || v[i] > 256)     /* a shadow is never absurd */
                ok = false;
        }
    }
    XFree(data);
    if (!ok)
        return;                             /* keep zeros, not garbage */

    /* the insets must fit inside the client's own window */
    XWindowAttributes wa;
    if (!XGetWindowAttributes(dpy, c->win, &wa) ||
            v[0] + v[1] >= wa.width || v[2] + v[3] >= wa.height)
        return;

    c->content_left   = (int)v[0];
    c->content_right  = (int)v[1];
    c->content_top    = (int)v[2];
    c->content_bottom = (int)v[3];
    c->extents_valid = true;
}

/*
 * icccm_set_state() — write the ICCCM WM_STATE property on a client
 * (NormalState when viewable, IconicState when hidden by a workspace
 * switch).  Classic toolkits use it to decide whether they may draw.
 */
void icccm_set_state(Client *c, int state)
{
    long data[2] = { state, None };            /* { state, icon window } */
    XChangeProperty(dpy, c->win, a_wm_state, a_wm_state, 32,
                    PropModeReplace, (unsigned char *)data, 2);
}

/*
 * window_type_is() — does <w>'s _NET_WM_WINDOW_TYPE list contain
 * <which>?  (Apps may set several types; the first match wins here.)
 */
static bool window_type_is(Window w, Atom which)
{
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    bool match = false;
    if (XGetWindowProperty(dpy, w, a_net_wm_window_type, 0, 32, False,
                            XA_ATOM, &type, &fmt, &nitems, &bytes,
                            &data) == Success && data) {
        Atom *types = (Atom *)data;
        for (unsigned long i = 0; i < nitems; i++)   /* scan the list */
            if (types[i] == which)
                match = true;
        XFree(data);
    }
    return match;
}

/*
 * ewmh_is_dock() — is <w> a dock/panel (adopted frameless)?
 */
bool ewmh_is_dock(Window w)
{
    return window_type_is(w, a_net_wm_window_type_dock);
}

/*
 * ewmh_mapped_fullscreen() — did <w> map with _NET_WM_STATE_FULLSCREEN
 * already in its _NET_WM_STATE property?  The EWMH expects a window
 * manager to honor the state a window carries when it maps: a video
 * player that goes fullscreen before showing its window, or an
 * application that re-maps a fullscreen window, arrives this way.
 * Until this was read, such a window was tiled like any other, with a
 * title bar and rounded corners.  It has to be read before the shell
 * writes its own state list: ewmh_set_client_states() replaces the
 * property with what the shell tracks.
 */
bool ewmh_mapped_fullscreen(Window w)
{
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    bool full = false;
    if (XGetWindowProperty(dpy, w, a_net_wm_state, 0, 32, False, XA_ATOM,
                          &type, &fmt, &nitems, &bytes, &data) == Success &&
            data) {
        Atom *states = (Atom *)data;
        for (unsigned long i = 0; i < nitems; i++)   /* scan the list */
            if (states[i] == a_net_wm_state_fullscreen)
                full = true;
        XFree(data);
    }
    return full;
}

/*
 * ewmh_mapped_skip_taskbar() — did <w> map asking to be left out of
 * taskbars (_NET_WM_STATE_SKIP_TASKBAR already in its state list)?
 * Read at manage time, before ewmh_set_client_states() rewrites the
 * property, exactly like the mapped-fullscreen check.
 */
bool ewmh_mapped_skip_taskbar(Window w)
{
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    bool skip = false;
    if (XGetWindowProperty(dpy, w, a_net_wm_state, 0, 32, False, XA_ATOM,
                          &type, &fmt, &nitems, &bytes, &data) == Success &&
            data) {
        Atom *states = (Atom *)data;
        for (unsigned long i = 0; i < nitems; i++)
            if (states[i] == a_net_wm_state_skip_taskbar)
                skip = true;
        XFree(data);
    }
    return skip;
}

/*
 * ewmh_mapped_sticky() — did <w> map with _NET_WM_STATE_STICKY set?
 * Read at manage time exactly like the fullscreen and skip-taskbar
 * checks: before ewmh_set_client_states() rewrites the property.
 */
bool ewmh_mapped_sticky(Window w)
{
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    bool sticky = false;
    if (XGetWindowProperty(dpy, w, a_net_wm_state, 0, 32, False, XA_ATOM,
                          &type, &fmt, &nitems, &bytes, &data) == Success &&
            data) {
        Atom *states = (Atom *)data;
        for (unsigned long i = 0; i < nitems; i++)
            if (states[i] == a_net_wm_state_sticky)
                sticky = true;
        XFree(data);
    }
    return sticky;
}

/*
 * ewmh_update_showing_desktop() — publish the _NET_SHOWING_DESKTOP
 * root hint (1 = every window minimized, the desktop is bare) that
 * pagers and external taskbars read back after toggling the mode.
 */
void ewmh_update_showing_desktop(void)
{
    long v = wm_showing_desktop() ? 1 : 0;
    XChangeProperty(dpy, root, a_net_showing_desktop, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&v, 1);
}

/*
 * ewmh_fullscreen_geometry() — the rectangle a fullscreen surface of
 * client <c> should cover.  With _NET_WM_FULLSCREEN_MONITORS set (four
 * RandR monitor indices, the message the client sent), the union of
 * those outputs' geometries is used — resolved through the display
 * module's RandR snapshot (Common/display.c), so a hotplugged monitor
 * set is picked up on the next fullscreen.  Without the message the
 * fullscreen surface is the whole screen, exactly as before.
 * Invalid monitor indices fall back to the whole screen too.
 */
void ewmh_fullscreen_geometry(Client *c, int *x, int *y, int *w, int *h)
{
    *x = 0;
    *y = 0;
    *w = sw;
    *h = sh;
    if (!c || !c->fs_monitors_set)
        return;
    int n = displays_count();
    int x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
    bool any = false;
    for (int i = 0; i < 4; i++) {
        int idx = c->fs_monitors[i];
        if (idx < 0 || idx >= n)
            continue;                    /* invalid: skip this edge    */
        const GalaxyOutput *o = displays_output(idx);
        if (!o)
            continue;
        x0 = x0 < o->x ? x0 : o->x;
        y0 = y0 < o->y ? y0 : o->y;
        x1 = x1 > o->x + o->width ? x1 : o->x + o->width;
        y1 = y1 > o->y + o->height ? y1 : o->y + o->height;
        any = true;
    }
    if (any && x1 > x0 && y1 > y0) {
        *x = x0;
        *y = y0;
        *w = x1 - x0;
        *h = y1 - y0;
    }
}

/*
 * (_GTK_FRAME_EXTENTS is interned and advertised in _NET_SUPPORTED so
 * GTK popup menus map on 32-bit ARGB surfaces.  It is deliberately
 * NOT read as a decoration request: the shell forces its own internal
 * window decoration on every non-dock toplevel — non-overridable,
 * no CSD — so a client publishing the property simply renders its
 * content inside the shell's Material frame.)
 */

/*
 * ewmh_client_message() — act on an external _NET request.
 *
 * Root messages: switch the visible desktop, or a private
 * _GALAXY_COMMAND (0 = Settings GUI, 1 = launcher) — the channel
 * Tools/galaxy-settings uses, because a root ClientMessage is
 * delivered straight to the WM where a synthetic keypress can get
 * lost in input routing.  Client messages: activate (focus), close,
 * move to desktop, and _NET_WM_STATE changes (fullscreen /
 * maximized, with remove / add / toggle semantics per the spec).
 * Only requests for windows we actually manage are honored;
 * everything else is ignored.
 */
void ewmh_client_message(XClientMessageEvent *e)
{
    if (e->window == root) {
        if (e->message_type == a_galaxy_command) {
            if (e->data.l[0] == 0)
                settings_toggle();       /* the galaxy-settings app  */
            else if (e->data.l[0] == 1)
                launcher_toggle();       /* scripts / external tools */
            return;
        }
        if (e->message_type == a_net_current_desktop) {
            int target = (int)e->data.l[0];
            if (target >= 0 && target < ws_count)
                wm_switch_ws(target, true);
            return;
        }
        if (e->message_type == a_net_showing_desktop) {
            /* a pager asks the WM to toggle "show desktop" mode */
            wm_show_desktop(e->data.l[0] != 0);
        }
        /* _NET_DESKTOP_VIEWPORT / _NET_DESKTOP_GEOMETRY requests are
         * absorbed: the shell has no viewports (every pair stays 0,0)
         * and does not resize desktops.  A pager probing a no-op is
         * answered by the properties staying spec-correct. */
        return;
    }

    Client *c = wm_find_client(e->window);
    if (!c)
        return;

    if (e->message_type == a_net_active_window) {
        wm_focus(c);
    } else if (e->message_type == a_net_close_window) {
        wm_close(c);
    } else if (e->message_type == a_wm_change_state) {
        /* ICCCM 4.1.4 — the client asks to be iconified (or restored) */
        if (e->data.l[0] == IconicState && !c->minimized)
            wm_minimize(c);
        else if (e->data.l[0] == NormalState && c->minimized)
            wm_restore(c);
    } else if (e->message_type == a_net_wm_desktop) {
        int target = (int)e->data.l[0];
        if (target >= 0 && target < ws_count)
            wm_send_to_ws(c, target);
    } else if (e->message_type == a_net_wm_moveresize) {
        frame_begin_external_drag(c, (int)e->data.l[2],
                                  (int)e->data.l[0], (int)e->data.l[1]);
    } else if (e->message_type == a_net_wm_fullscreen_monitors) {
        /* the client names the RandR monitors its fullscreen surface
         * should span (four monitor indices, top/bottom/left/right).
         * Remembered on the client; wm_set_fullscreen() resolves the
         * union of those outputs when the state is entered. */
        for (int i = 0; i < 4; i++)
            c->fs_monitors[i] = (int)e->data.l[i];
        c->fs_monitors_set = true;
        if (c->fullscreen)
            wm_set_fullscreen(c, false), wm_set_fullscreen(c, true);
    } else if (e->message_type == a_net_restack_window) {
        /* data.l[1] = sibling window, data.l[2] = stack detail
         * (Above/Below); e->window is the window to restack.  The
         * frames are shell-owned, so the stacking request goes to the
         * frame and the ConfigureNotify on it repaints the chrome. */
        int detail = (int)e->data.l[2];
        if (detail == Above || detail == Below) {
            Client *sib = e->data.l[1] ? wm_find_client((Window)e->data.l[1])
                                       : nullptr;
            XWindowChanges wc = { 0 };
            unsigned mask = CWStackMode;
            wc.stack_mode = detail;
            if (sib && sib != c) {
                wc.sibling = sib->frame;
                mask |= CWSibling;
            }
            XConfigureWindow(dpy, c->frame, mask, &wc);
            ewmh_update_net_client_list();   /* _STACKING moved too */
        }
    } else if (e->message_type == a_net_wm_state) {
        /* data.l[0]: _NET_WM_STATE_REMOVE 0 / ADD 1 / TOGGLE 2 */
        long action = e->data.l[0];
        bool on;
        for (int i = 1; i <= 2; i++) {   /* spec: up to two state atoms */
            if (e->data.l[i] == (long)a_net_wm_state_fullscreen) {
                on = action == 2 ? !c->fullscreen : action == 1;
                wm_set_fullscreen(c, on);
            } else if (e->data.l[i] == (long)a_net_wm_state_maximized_vert ||
                       e->data.l[i] == (long)a_net_wm_state_maximized_horz) {
                on = action == 2 ? !c->maximized : action == 1;
                wm_set_maximized(c, on);
            } else if (e->data.l[i] == (long)a_net_wm_state_hidden) {
                /* an external taskbar minimizes / restores a window */
                on = action == 2 ? !c->minimized : action == 1;
                if (on && !c->minimized)
                    wm_minimize(c);
                else if (!on && c->minimized)
                    wm_restore(c);
            } else if (e->data.l[i] ==
                       (long)a_net_wm_state_demands_attention) {
                /* a pager flags / clears urgency on a window */
                on = action == 2 ? !c->urgent : action == 1;
                if (on != c->urgent) {
                    c->urgent = on;
                    ewmh_set_client_states(c);
                    frame_draw(c);          /* urgent title highlight */
                    panel_update();
                }
            } else if (e->data.l[i] == (long)a_net_wm_state_sticky) {
                /* pin to every workspace (Sec 7) */
                on = action == 2 ? !c->sticky : action == 1;
                wm_set_sticky(c, on);
            } else if (e->data.l[i] == (long)a_net_wm_state_above) {
                /* keep-on-top: honored as part of sticky (a pinned
                 * window rides above the desktop), and standalone
                 * requests simply raise the frame — the shell has no
                 * persistent above-below layer today */
                if (action == 1 || (action == 2 && !c->sticky))
                    XRaiseWindow(dpy, c->frame);
            }
        }
    }
}
