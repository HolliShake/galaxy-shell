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
Atom a_net_wm_window_type_dock, a_net_wm_window_type_dialog;
Atom a_net_wm_window_type_utility, a_net_wm_window_type_splash;
Atom a_net_wm_window_type_toolbar, a_net_wm_window_type_menu;
Atom a_net_wm_window_type_tooltip;
Atom a_net_wm_moveresize;
Atom a_net_wm_strut, a_net_wm_strut_partial;
Atom a_net_wm_fullscreen_monitors;
Atom a_net_wm_allowed_actions, a_net_wm_action_move, a_net_wm_action_resize;
Atom a_net_wm_action_close, a_net_wm_action_fullscreen, a_net_wm_action_maximize;
Atom a_net_wm_icon;
Atom a_net_wm_window_opacity;   /* _NET_WM_WINDOW_OPACITY (per-window) */
Atom a_net_workarea;
Atom a_net_supporting_wm_check;
Atom a_net_frame_extents;     /* _NET_FRAME_EXTENTS (per-client) */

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
        "WM_TRANSIENT_FOR",
        "_NET_SUPPORTED", "_NET_NUMBER_OF_DESKTOPS", "_NET_DESKTOP_NAMES",
        "_NET_CURRENT_DESKTOP", "_NET_ACTIVE_WINDOW", "_NET_CLIENT_LIST",
        "_NET_CLIENT_LIST_STACKING", "_NET_CLOSE_WINDOW",
        "_NET_WM_NAME", "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN",
        "_NET_WM_STATE_MAXIMIZED_VERT", "_NET_WM_STATE_MAXIMIZED_HORZ",
        "_NET_WM_STATE_DEMANDS_ATTENTION", "_NET_WM_STATE_SKIP_TASKBAR",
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
        "_NET_WM_STRUT", "_NET_WM_STRUT_PARTIAL",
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
    a_wm_transient_for    = atoms[i++];
    a_net_supported        = atoms[i++];
    a_net_number_of_desktops = atoms[i++];
    a_net_desktop_names   = atoms[i++];
    a_net_current_desktop = atoms[i++];
    a_net_active_window   = atoms[i++];
    a_net_client_list     = atoms[i++];
    a_net_client_list_stacking = atoms[i++];
    a_net_close_window    = atoms[i++];
    a_net_wm_name         = atoms[i++];
    a_net_wm_state        = atoms[i++];
    a_net_wm_state_fullscreen = atoms[i++];
    a_net_wm_state_maximized_vert = atoms[i++];
    a_net_wm_state_maximized_horz = atoms[i++];
    a_net_wm_state_demands_attention = atoms[i++];
    a_net_wm_state_skip_taskbar = atoms[i++];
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
    a_net_wm_strut = atoms[i++];
    a_net_wm_strut_partial = atoms[i++];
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
    supported[n++] = a_net_wm_desktop;
    supported[n++] = a_net_wm_window_type;
    supported[n++] = a_net_wm_allowed_actions;
    supported[n++] = a_net_workarea;
    supported[n++] = a_net_wm_icon;          /* we read taskbar icons */
    supported[n++] = a_net_wm_moveresize;
    supported[n++] = a_net_wm_strut;
    supported[n++] = a_net_wm_strut_partial;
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
    long desk = c->ws;
    XChangeProperty(dpy, c->win, a_net_wm_desktop, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&desk, 1);

    Atom actions[] = {
        a_net_wm_action_move, a_net_wm_action_resize, a_net_wm_action_close,
        a_net_wm_action_fullscreen, a_net_wm_action_maximize,
    };
    XChangeProperty(dpy, c->win, a_net_wm_allowed_actions, XA_ATOM, 32,
                    PropModeReplace, (unsigned char *)actions, 5);

    Atom states[8];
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
        }
        return;
    }

    Client *c = wm_find_client(e->window);
    if (!c)
        return;

    if (e->message_type == a_net_active_window) {
        wm_focus(c);
    } else if (e->message_type == a_net_close_window) {
        wm_close(c);
    } else if (e->message_type == a_net_wm_desktop) {
        int target = (int)e->data.l[0];
        if (target >= 0 && target < ws_count)
            wm_send_to_ws(c, target);
    } else if (e->message_type == a_net_wm_moveresize) {
        frame_begin_external_drag(c, (int)e->data.l[2],
                                  (int)e->data.l[0], (int)e->data.l[1]);
    } else if (e->message_type == a_net_wm_fullscreen_monitors) {
        ewmh_set_fullscreen_monitors(c, e->data.l);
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
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Client struts (_NET_WM_STRUT_PARTIAL / _NET_WM_STRUT)               */
/* ------------------------------------------------------------------ */

/*
 * The reserved edges: the maximum strut per edge across every client
 * that declares one.  Panels and docks reserve screen space this way;
 * the tiling work area, maximize and _NET_WORKAREA all honor them.
 */
typedef struct { int left, right, top, bottom; } Struts;
static Struts s_struts;

/*
 * ewmh_read_struts() — read one client's strut properties and refresh
 * the global view.  Returns true when something changed.
 */
bool ewmh_read_struts(Client *c)
{
    if (!c)
        return false;
    Struts was = s_struts;

    unsigned char *data = nullptr;
    unsigned long left = 0, right = 0, top = 0, bottom = 0;
    for (int pass = 0; pass < 2; pass++) {
        /* STRUT_PARTIAL carries 12 cardinals (the first 4 are the
         * struts); the legacy STRUT carries exactly 4 */
        Atom which = pass == 0 ? a_net_wm_strut_partial : a_net_wm_strut;
        Atom type;
        int fmt;
        unsigned long nitems, bytes;
        data = nullptr;
        if (XGetWindowProperty(dpy, c->win, which, 0, 12, False,
                               XA_CARDINAL, &type, &fmt, &nitems, &bytes,
                               &data) == Success && data && type == XA_CARDINAL &&
                fmt == 32 && nitems >= 4) {
            unsigned long *v = (unsigned long *)data;
            left = v[0]; right = v[1]; top = v[2]; bottom = v[3];
            XFree(data);
            break;                      /* partial wins over legacy */
        }
        if (data)
            XFree(data);
    }
    c->strut_left = (int)left;   c->strut_right = (int)right;
    c->strut_top = (int)top;     c->strut_bottom = (int)bottom;

    /* recompute the maxima over every client */
    s_struts.left = s_struts.right = s_struts.top = s_struts.bottom = 0;
    for (Client *k = g_clients; k; k = k->next) {
        if (k->strut_left > s_struts.left)     s_struts.left = k->strut_left;
        if (k->strut_right > s_struts.right)   s_struts.right = k->strut_right;
        if (k->strut_top > s_struts.top)       s_struts.top = k->strut_top;
        if (k->strut_bottom > s_struts.bottom)
            s_struts.bottom = k->strut_bottom;
    }
    return was.left != s_struts.left || was.right != s_struts.right ||
           was.top != s_struts.top || was.bottom != s_struts.bottom;
}

/*
 * ewmh_workarea() — the usable screen: the panel and any reserved dock
 * area (the shell's own reserves) combined with client struts, each
 * edge taking whichever reservation is larger.
 */
void ewmh_workarea(int *x, int *y, int *w, int *h)
{
    int top = panel_height() > s_struts.top ? panel_height() : s_struts.top;
    int bottom = taskbar_workarea_height() > s_struts.bottom
        ? taskbar_workarea_height() : s_struts.bottom;
    if (x) *x = s_struts.left;
    if (y) *y = top;
    if (w) *w = sw - s_struts.left - s_struts.right;
    if (h) *h = sh - top - bottom;
}

/*
 * ewmh_fullscreen_geometry() — the union of the outputs named by a
 * _NET_WM_FULLSCREEN_MONITORS message (monitor indices into the RandR
 * list).  Out-of-range indices fall back to the whole screen, per the
 * spec's "the WM may ignore the message" escape hatch.
 */
void ewmh_fullscreen_geometry(const int *monitors, int *x, int *y,
                              int *w, int *h)
{
    if (x) *x = 0;
    if (y) *y = 0;
    if (w) *w = sw;
    if (h) *h = sh;
    int n = displays_count();
    if (n < 1)
        return;                          /* one screen-wide fallback */
    int x0 = 0, y0 = 0, x1 = sw, y1 = sh;
    for (int i = 0; i < 4; i++) {
        int m = monitors[i];
        if (m < 0 || m >= n)
            return;                      /* ignore: whole screen */
    }
    x0 = sw; y0 = sh; x1 = 0; y1 = 0;
    for (int i = 0; i < 4; i++) {
        const GalaxyOutput *o = displays_output(monitors[i]);
        if (!o)
            return;
        if (o->x < x0) x0 = o->x;
        if (o->y < y0) y0 = o->y;
        if (o->x + o->width > x1) x1 = o->x + o->width;
        if (o->y + o->height > y1) y1 = o->y + o->height;
    }
    if (x1 <= x0 || y1 <= y0)
        return;
    if (x) *x = x0;
    if (y) *y = y0;
    if (w) *w = x1 - x0;
    if (h) *h = y1 - y0;
}

/*
 * ewmh_set_fullscreen_monitors() — store a _NET_WM_FULLSCREEN_MONITORS
 * message's monitor list; a fullscreen client spans their union.  A
 * change re-fits a fullscreen window immediately.
 */
void ewmh_set_fullscreen_monitors(Client *c, const long *data)
{
    if (!c || !data)
        return;
    for (int i = 0; i < 4; i++)
        c->fullscreen_monitors[i] = (int)data[i];
    if (c->fullscreen) {
        int x, y, w, h;
        ewmh_fullscreen_geometry(c->fullscreen_monitors, &x, &y, &w, &h);
        frame_set_geometry(c, x, y, w, h);
        frame_draw(c);
    }
}

/*
 * ewmh_update_workarea() — publish _NET_WORKAREA: the usable screen
 * with the panel, reserved dock area and client struts excluded.  A
 * strut change (manage, unmanage, PropertyNotify) calls this and then
 * re-arranges.
 */
void ewmh_update_workarea(void)
{
    int x, y, w, h;
    ewmh_workarea(&x, &y, &w, &h);
    long workarea[4] = { x, y, w, h };
    XChangeProperty(dpy, root, a_net_workarea, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)workarea, 4);
}
