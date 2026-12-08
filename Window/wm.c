/*
 * wm.c — the window manager core: client lifecycle, focus, workspaces,
 * key bindings and the master event dispatch for every shell module.
 *
 * GalaxyShell is a reparenting WM: every top-level application window is
 * reparented into a "frame" window that we own (decorated with a glass
 * title bar by frames.c).  Clients are kept in an MRU-ordered list that
 * also drives Super+Tab.  wm_dispatch() is the funnel through which
 * main.c feeds every X event; it routes pointer/keyboard input to the
 * frames and panel/launcher/OSD, and keeps the EWMH state (client list,
 * active window, current desktop) in sync for external pagers and the
 * test harness.
 */
#include "galaxy/galaxy.h"

/* Events selected on the root window: substructure lets us intercept
 * MapRequest/ConfigureRequest of new windows before they appear; the
 * pointer/key masks receive the Super-modified drags and shortcuts. */
#define ROOT_MASK (SubstructureRedirectMask | SubstructureNotifyMask | \
                   ButtonPressMask | KeyPressMask | KeyReleaseMask | \
                   PointerMotionMask)

static int  s_wm_taken = 0;             /* another-WM detector flag       */
static int  s_alttab_active = 0;        /* inside a Super+Tab cycle       */
static int  s_alttab_idx = 0;           /* which candidate is highlighted */
static Client *s_alttab_c = nullptr;   /* that candidate's client        */

/* ------------------------------------------------------------------ */
/* Silently-dead client recovery                                       */
/* ------------------------------------------------------------------ */

/*
 * Sometimes a client's window is destroyed without the WM ever
 * receiving an UnmapNotify or DestroyNotify for it (seen in the
 * wild with Tk applications).  The WM then keeps a Client for a
 * window that no longer exists: it stays in _NET_CLIENT_LIST, its
 * frame never goes away and every later touch of the window raises
 * BadWindow.  As defense in depth, the X error handler reports every
 * BadWindow to the WM (wm_report_dead_window); the ids queue up here
 * and the main loop drains the queue with wm_flush_dead_windows(),
 * unmanaging the clients outside of Xlib's error dispatch where it
 * is safe to make X calls of our own.
 */
#define DEAD_QUEUE_MAX 32
static Window s_dead_queue[DEAD_QUEUE_MAX];
static int    s_dead_queue_n = 0;

/*
 * wm_report_dead_window() — record that X operations failed on <w>
 * with BadWindow, i.e. <w> has been destroyed behind our back.  Only
 * ever called from the X error handler: it must stay cheap and free
 * of X round trips, so it just parks the id in the bounded queue.
 */
void wm_report_dead_window(Window w)
{
    if (!w || w == root)
        return;
    if (s_dead_queue_n >= DEAD_QUEUE_MAX)
        return;                      /* full: later errors will requeue it */
    for (int i = 0; i < s_dead_queue_n; i++)
        if (s_dead_queue[i] == w)
            return;                  /* already queued */
    s_dead_queue[s_dead_queue_n++] = w;
}

/*
 * wm_flush_dead_windows() — unmanage every queued dead window.
 * Called from the main loop once per iteration, after the X event
 * queue has been drained, so the unmanage path (which makes plenty
 * of X calls of its own) never runs inside the error handler.
 */
void wm_flush_dead_windows(void)
{
    while (s_dead_queue_n > 0) {
        Window w = s_dead_queue[--s_dead_queue_n];
        Client *c = wm_find_client(w);
        if (!c)
            continue;                /* already gone */
        fprintf(stderr, GALAXY_NAME ": client 0x%lx destroyed without "
                "notification; recovering\n", (unsigned long)w);
        wm_unmanage(c, true);
    }
}

/* ------------------------------------------------------------------ */
/* List helpers (g_clients is MRU-ordered)                             */
/* ------------------------------------------------------------------ */

/*
 * wm_find_client() — find the Client whose application window is <w>.
 * Returns nullptr for frames, the panel, launcher or any other window
 * we do not manage directly.
 */
Client *wm_find_client(Window w)
{
    for (Client *c = g_clients; c; c = c->next)  /* walk the MRU list */
        if (c->win == w)
            return c;
    return nullptr;
}

/*
 * wm_find_frame() — find the Client whose frame window is <f>.
 * The counterpart of wm_find_client() for events that arrive on the
 * decoration windows we created.
 */
Client *wm_find_frame(Window f)
{
    for (Client *c = g_clients; c; c = c->next)
        if (c->frame == f)
            return c;
    return nullptr;
}

/*
 * client_link() — push <c> to the head of g_clients (it becomes the
 * most recently used window).  List head = current focus.
 */
static void client_link(Client *c)
{
    c->prev = nullptr;
    c->next = g_clients;
    if (g_clients)
        g_clients->prev = c;                 /* old head now follows us */
    g_clients = c;
}

/*
 * client_unlink() — remove <c> from g_clients (O(1), doubly linked).
 */
static void client_unlink(Client *c)
{
    if (c->prev)
        c->prev->next = c->next;             /* not the head */
    else
        g_clients = c->next;                 /* was head: promote next */
    if (c->next)
        c->next->prev = c->prev;
    c->next = c->prev = nullptr;
}

/*
 * client_move_head() — relink <c> at the head of g_clients without
 * touching its contents; used by focus changes to refresh the MRU
 * order.
 */
static void client_move_head(Client *c)
{
    if (g_clients != c) {                    /* already head? nothing to do */
        client_unlink(c);
        client_link(c);
    }
}

/*
 * first_on_ws() — the MRU-first visible client on workspace <ws>, or
 * nullptr when that workspace is empty.  Used to pick the window that
 * receives focus after a switch or an unmanage.
 */
static Client *first_on_ws(int ws)
{
    for (Client *c = g_clients; c; c = c->next)
        if (c->ws == ws && !c->hidden && !c->minimized)
            return c;
    return nullptr;
}

/* ------------------------------------------------------------------ */
/* Init                                                                 */
/* ------------------------------------------------------------------ */

static int s_bad_access = 0;            /* set by grab_error_handler    */

/*
 * grab_error_handler() — temporary handler around the root
 * XSelectInput: claiming SubstructureRedirect fails with BadAccess
 * when another window manager already owns the display, which we
 * translate into s_bad_access for wm_init to check.
 */
static int grab_error_handler(Display *d, XErrorEvent *e)
{
    (void)d;
    if (e->error_code == BadAccess)
        s_bad_access = 1;
    return 0;
}

/*
 * s_keys — every keyboard shortcut the WM grabs on the root window,
 * as (keysym, modifier) pairs.  All are Super (Mod4) chords; Shift
 * qualifies some of them (Shift+Tab walks back, Shift+n sends the
 * window to workspace n, Shift+Escape quits).
 */
static const struct { KeySym sym; unsigned mods; } s_keys[] = {
    { XK_space,   Mod4Mask },                    /* launcher             */
    { XK_Return,  Mod4Mask },                    /* launcher (alternate) */
    { XK_Tab,     Mod4Mask },                    /* alt-tab forward      */
    { XK_Tab,     Mod4Mask | ShiftMask },        /* alt-tab backward     */
    { XK_q,       Mod4Mask },                    /* close window         */
    { XK_c,       Mod4Mask },                    /* close window (alt)   */
    { XK_f,       Mod4Mask },                    /* fullscreen           */
    { XK_m,       Mod4Mask },                    /* maximize             */
    { XK_i,       Mod4Mask },                    /* minimize to taskbar  */
    { XK_t,       Mod4Mask },                    /* toggle tiling        */
    { XK_j,       Mod4Mask },                    /* cycle focus forward  */
    { XK_k,       Mod4Mask },                    /* cycle focus back      */
    { XK_h,       Mod4Mask },                    /* master ratio −       */
    { XK_l,       Mod4Mask },                    /* master ratio +       */
    { XK_Left,    Mod4Mask }, { XK_Right, Mod4Mask },   /* nudge window */
    { XK_Up,      Mod4Mask }, { XK_Down,  Mod4Mask },
    { XK_1, Mod4Mask }, { XK_2, Mod4Mask }, { XK_3, Mod4Mask },
    { XK_4, Mod4Mask }, { XK_5, Mod4Mask }, { XK_6, Mod4Mask },
    { XK_s,     Mod4Mask },                    /* settings GUI         */
    { XK_1, Mod4Mask | ShiftMask }, { XK_2, Mod4Mask | ShiftMask },
    { XK_3, Mod4Mask | ShiftMask }, { XK_4, Mod4Mask | ShiftMask },
    { XK_5, Mod4Mask | ShiftMask }, { XK_6, Mod4Mask | ShiftMask },
    { XK_Escape,  Mod4Mask | ShiftMask },        /* quit the shell       */
};

/*
 * wm_init() — claim the WM role and set up global input grabs.
 *
 * The BadAccess dance: selecting SubstructureRedirect on the root
 * succeeds for exactly one client, so a failure proves another WM is
 * running and we exit.  Afterwards: grab every shortcut in s_keys,
 * grab Super+left/right-button drags on the root for move/resize
 * anywhere inside a window, and adopt any application windows that
 * were mapped before the shell started (so replacing a crashed WM in
 * place keeps your apps).  Finally focus the root so keyboard input
 * has a defined destination before any window is focused.
 */
void wm_init(void)
{
    /* claim the WM role: fails with BadAccess if one is already running */
    XSync(dpy, False);
    int (*old)(Display *, XErrorEvent *) = XSetErrorHandler(grab_error_handler);
    s_bad_access = 0;
    XSelectInput(dpy, root, ROOT_MASK);
    XSync(dpy, False);
    XSetErrorHandler(old);
    if (s_bad_access || s_wm_taken) {
        fprintf(stderr, GALAXY_NAME ": another window manager is running on this display\n");
        exit(1);
    }
    s_wm_taken = 1;

    /* keyboard shortcuts.  Every binding is grabbed once per lock-state
     * variant (Num/Caps/ScrollLock): a passive grab matches the modifier
     * mask exactly, so a plain Mod4 grab silently stops working the
     * moment NumLock is on — the classic WM shortcut bug. */
    static const unsigned lock_mods[] = {
        0,
        LockMask,                             /* CapsLock   */
        Mod2Mask,                             /* NumLock    */
        Mod5Mask,                             /* ScrollLock */
        LockMask | Mod2Mask, Mod2Mask | Mod5Mask,
        LockMask | Mod5Mask, LockMask | Mod2Mask | Mod5Mask,
    };
    for (size_t i = 0; i < sizeof s_keys / sizeof s_keys[0]; i++) {
        KeyCode kc = XKeysymToKeycode(dpy, s_keys[i].sym);
        if (!kc)                              /* keysym exists on this layout */
            continue;
        for (size_t j = 0; j < sizeof lock_mods / sizeof lock_mods[0]; j++)
            XGrabKey(dpy, kc, s_keys[i].mods | lock_mods[j], root, False,
                     GrabModeAsync, GrabModeAsync);
    }

    /* Super+drag anywhere in a window: move / resize */
    for (int button = 1; button <= 3; button++) {
        if (button != 1 && button != 3)      /* only buttons 1 and 3 */
            continue;
        XGrabButton(dpy, button, Mod4Mask, root, False,
                    ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                    GrabModeAsync, GrabModeAsync, None, None);
    }

    /* adopt clients that already exist on the root */
    Window rret, pret, *children;
    unsigned n;
    if (XQueryTree(dpy, root, &rret, &pret, &children, &n)) {
        for (unsigned i = 0; i < n; i++) {   /* inspect every toplevel */
            XWindowAttributes wa;
            if (!XGetWindowAttributes(dpy, children[i], &wa))
                continue;                    /* window vanished */
            if (children[i] == root || wa.class != InputOutput)
                continue;                    /* not an app window */
            if (wa.override_redirect)
                continue;                    /* never managed */
            if (wa.map_state == IsViewable)
                wm_manage(children[i]);      /* decorate + own it */
        }
        XFree(children);
    }
    XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
}

/* ------------------------------------------------------------------ */
/* Client lifecycle                                                     */
/* ------------------------------------------------------------------ */

/*
 * client_name() — refresh c->name from the client's title property.
 * Prefers the EWMH UTF-8 _NET_WM_NAME, falls back to ICCCM WM_NAME,
 * and uses "Stardust" when the app set no title at all.
 */
static void client_name(Client *c)
{
    char *nm = win_text_prop(c->win, a_net_wm_name);
    if (!nm)
        nm = win_text_prop(c->win, XA_WM_NAME);
    snprintf(c->name, sizeof c->name, "%s", (nm && *nm) ? nm : "Stardust");
    free(nm);
}

/*
 * wm_manage() — take ownership of a new top-level window.
 *
 * Reads everything the WM needs from the client before touching its
 * geometry: title, transient-for hint (dialogs float), ICCCM size
 * hints (min/max/base/incremental), WM_PROTOCOLS (which of
 * WM_DELETE_WINDOW / WM_TAKE_FOCUS the app honors) and the EWMH
 * window type (docks are adopted frameless).  Then: create the frame,
 * link the client at the MRU head, publish the new client list, map
 * both windows, focus the newcomer (so a tiled layout makes it the
 * master) and re-tile the workspace if needed.
 *
 * Windows that are override-redirect, InputOnly, or already managed
 * are ignored.
 */
void wm_manage(Window w)
{
    if (w == root || wm_find_client(w))
        return;

    XWindowAttributes wa;
    if (!XGetWindowAttributes(dpy, w, &wa))
        return;
    if (wa.override_redirect || wa.class != InputOutput)
        return;

    Client *c = xmalloc(sizeof *c);
    memset(c, 0, sizeof *c);                 /* zero = every flag false */
    c->win  = w;
    c->ws   = ws_current;                     /* born on the visible desktop */
    c->dock = ewmh_is_dock(w);

    client_name(c);

    Window trans = None;
    if (XGetTransientForHint(dpy, w, &trans) && trans != None && trans != w)
        c->transient = true;                  /* a dialog: always floats */
    c->floating = c->transient || c->dock || !ws_tiling[ws_current];

    /* ICCCM size hints */
    XSizeHints sh;
    long supplied = 0;
    c->min_w = c->min_h = 1;                  /* sane floor defaults */
    c->inc_w = c->inc_h = 1;
    if (XGetWMNormalHints(dpy, w, &sh, &supplied)) {
        c->hint_flags = sh.flags;
        if (sh.flags & PMinSize) { c->min_w = sh.min_width;  c->min_h = sh.min_height; }
        if (sh.flags & PBaseSize) { c->base_w = sh.base_width; c->base_h = sh.base_height; }
        if (sh.flags & PResizeInc) { c->inc_w = sh.width_inc ? sh.width_inc : 1;
                                     c->inc_h = sh.height_inc ? sh.height_inc : 1; }
        if (sh.flags & PMaxSize) { c->max_w = sh.max_width; c->max_h = sh.max_height; }
    }

    /* protocols */
    Atom *protos = nullptr;
    int np = 0;
    if (XGetWMProtocols(dpy, w, &protos, &np)) {
        for (int i = 0; i < np; i++) {        /* scan the protocol list */
            if (protos[i] == a_wm_delete_window) c->delete_window = true;
            if (protos[i] == a_wm_take_focus)    c->take_focus = true;
        }
        if (protos)
            XFree(protos);
    }

    /* Listen for the client's own lifecycle (StructureNotify: unmap/
     * destroy), title/icon/hint changes (PropertyChange) and pointer
     * entry (EnterWindow: focus follows the mouse).  ButtonPressMask
     * is deliberately NOT selected: on some toplevels (observed with
     * Tk) requesting it fails the whole ChangeWindowAttributes with
     * BadAccess, leaving the WM with no mask at all — it would then
     * never see the window's UnmapNotify/DestroyNotify and the dead
     * client would leak in _NET_CLIENT_LIST forever.  All WM pointer
     * interaction lives on the frame anyway; clicks inside the client
     * belong to the application. */
    XSelectInput(dpy, w, StructureNotifyMask | PropertyChangeMask |
                          EnterWindowMask | PointerMotionMask);
    XAddToSaveSet(dpy, w);                    /* survive us if we crash */

    frame_create(c, &wa);                     /* build + reparent frame  */
    client_link(c);                           /* MRU head (it's focused) */
    ewmh_update_net_client_list();
    ewmh_set_client_states(c);

    frame_show(c);                            /* map frame + NormalState */

    wm_focus(c);                             /* focus first, so a tiled  */
    if (ws_tiling[c->ws] && !c->floating)    /* layout makes it master   */
        wm_arrange();
    taskbar_update();                        /* a new button joins the bar */
}

/*
 * wm_unmanage() — drop a client from the shell.
 *
 * <destroyed> says whether the application window still exists: when
 * it does (unmanage on quit / reparent away), the client is handed
 * back to the root at its on-screen position, unmapped from our frame
 * and removed from the save set — it must be fully usable by the next
 * WM.  The frame window is destroyed either way, its caches dropped,
 * and the compositor told.  Afterwards focus moves to the next window
 * on this workspace (or the root), and the layout + panel refresh.
 */
void wm_unmanage(Client *c, bool destroyed)
{
    frame_cancel_drag(c);
    if (g_focused == c)
        g_focused = nullptr;
    client_unlink(c);

    compositor_warp_cancel(c->frame);          /* a dying genie lands now */
    taskbar_icon_free(c);                     /* its cached icon too */

    if (!destroyed) {
        /* hand the still-alive client back to the root */
        xtrap_push();                         /* the window may die mid-way */
        XUnmapWindow(dpy, c->frame);
        XReparentWindow(dpy, c->win, root, c->x, c->y);
        XMoveResizeWindow(dpy, c->win, c->x, c->y,
                          (unsigned)(c->w - c->decw), (unsigned)(c->h - c->dech));
        XRemoveFromSaveSet(dpy, c->win);
        xtrap_pop();
    }

    xtrap_push();
    XDestroyWindow(dpy, c->frame);            /* the frame dies with us */
    xtrap_pop();
    pic_forget(c->frame);                     /* drop cached drawing     */
    xft_forget(c->frame);                     /* resources for it       */
    compositor_track_destroy(c->frame);

    free(c);
    ewmh_update_net_client_list();

    /* refocus the survivor on this workspace (or the root) */
    Client *next = first_on_ws(ws_current);
    if (next)
        wm_focus(next);
    else {
        g_focused = nullptr;
        XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
        ewmh_update_active();
    }
    panel_update();                           /* the title applet changed */
    taskbar_update();                         /* a button left the bar */
    wm_arrange();                             /* fill the gap in the tile */
}

/* ------------------------------------------------------------------ */
/* Focus / actions                                                      */
/* ------------------------------------------------------------------ */

/*
 * wm_restack_panel() — intentionally empty.
 *
 * Raising the override-redirect panel while the compositor repaints
 * interferes with the server-side stack; the panel never overlaps
 * window frames, so it stays visible where it is (created first =
 * bottom of the stack).  Kept as a hook so callers have one place to
 * fix if that ever changes.
 */
void wm_restack_panel(void)
{
}

/*
 * wm_focus() — give all focus to client <c> (nullptr = root focus).
 *
 * Focus is more than XSetInputFocus: the client moves to the MRU
 * head, the previously focused client loses its urgent flag and gets
 * redrawn with inactive chrome, WM_TAKE_FOCUS is sent when the app
 * asked for it, the frame is repainted in active colors and the
 * EWMH/panel state is refreshed.  A hidden client or one on another
 * workspace is never focused (the request is dropped, except nullptr
 * which resets to root focus). The focused frame is raised so clicks
 * and focus-follow-pointer keep the active window on top.
 */
void wm_focus(Client *c)
{
    if (!c || c->ws != ws_current || c->hidden || c->minimized) {
        if (!c) {                             /* explicit root focus */
            g_focused = nullptr;
            XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
            ewmh_update_active();
            panel_update();
        }
        return;
    }

    Client *old = g_focused;
    if (old == c) {
        if (c->urgent) {
            c->urgent = false;
            frame_draw(c);
            ewmh_set_client_states(c);
        }
        XRaiseWindow(dpy, c->frame);
        return;
    }
    if (old && old != c) {                    /* deactivate the old one */
        old->urgent = false;
        frame_draw(old);
    }
    client_move_head(c);                      /* MRU: focus = head */
    g_focused = c;

    xtrap_push();                             /* the client may be dying */
    XRaiseWindow(dpy, c->frame);
    XSetInputFocus(dpy, c->win, RevertToPointerRoot, CurrentTime);
    if (c->take_focus) {                      /* ICCCM passive focus model */
        XClientMessageEvent ev = { 0 };
        ev.type = ClientMessage;
        ev.window = c->win;
        ev.message_type = XInternAtom(dpy, "WM_PROTOCOLS", False);
        ev.format = 32;
        ev.data.l[0] = (long)a_wm_take_focus;
        ev.data.l[1] = CurrentTime;
        XSendEvent(dpy, c->win, False, NoEventMask, (XEvent *)&ev);
    }
    xtrap_pop();
    wm_restack_panel();

    frame_draw(c);                            /* repaint in active colors */
    ewmh_update_active();
    ewmh_set_client_states(c);
    panel_update();                           /* title applet shows the name */
    taskbar_update();                         /* the active button moved */
}

/*
 * wm_minimize_finish() — perform the actual hide once a minimize has
 * played out (or skips the animation entirely, when there is no
 * compositor): flip the client iconic, hide the frame, hand focus to
 * the next survivor and let the layout fill the gap.
 */
static void wm_minimize_finish(Client *c)
{
    c->minimized = true;
    frame_hide(c);                            /* unmap + ICCCM IconicState */
    ewmh_set_client_states(c);

    Client *next = first_on_ws(ws_current);   /* focus falls to a survivor */
    if (next)
        wm_focus(next);
    else {
        g_focused = nullptr;
        XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
        ewmh_update_active();
    }
    wm_arrange();                             /* the tile has a hole now */
    panel_update();
    taskbar_update();
}

/*
 * wm_minimize() — iconify a client into its taskbar button.
 *
 * With the compositor running this starts the Compiz-style genie
 * warp: the window funnels down into its button over ~0.4 s and
 * wm_on_warp_done() performs the real hide the moment it lands.
 * Without a compositor (software fallback) there is nothing to
 * animate, so the hide is immediate.
 */
void wm_minimize(Client *c)
{
    if (!c || c->hidden || c->minimized || c->dock || c->fullscreen)
        return;
    if (compositor_warp_active(c->frame))
        return;                               /* already mid-genie */

    if (!g_composite) {
        wm_minimize_finish(c);
        return;
    }

    /* the funnel lands on the client's taskbar button when it has one */
    int tx = sw / 2, ty = sh - taskbar_height() / 2;
    int bx, by, bw, bh;
    if (taskbar_button_rect(c->frame, &bx, &by, &bw, &bh)) {
        tx = bx + bw / 2;
        ty = by + bh / 2;
    }
    compositor_warp_start(c->frame, WARP_MINIMIZE,
                          c->x, c->y, c->w, c->h, tx, ty);
    taskbar_update();                         /* the button preps its dim state */
}

/*
 * wm_on_warp_done() — the compositor finished a MINIMIZE genie: hide
 * the window for real now (called from warp_advance).
 */
void wm_on_warp_done(Window frame)
{
    Client *c = wm_find_frame(frame);
    if (c)
        wm_minimize_finish(c);
}

/*
 * wm_restore() — bring a minimized client back.
 *
 * The frame maps and a reverse genie pulls the window back out of its
 * taskbar button; the real state (minimized, WM_STATE, focus, layout)
 * is fixed up immediately so interaction is live even mid-animation.
 */
void wm_restore(Client *c)
{
    if (!c || !c->minimized)
        return;
    if (compositor_warp_active(c->frame))
        return;                               /* already mid-genie */

    c->minimized = false;
    frame_show(c);                            /* map + ICCCM NormalState */
    ewmh_set_client_states(c);

    if (g_composite) {
        /* the genie pulls back out of the button */
        int tx = sw / 2, ty = sh - taskbar_height() / 2;
        int bx, by, bw, bh;
        if (taskbar_button_rect(c->frame, &bx, &by, &bw, &bh)) {
            tx = bx + bw / 2;
            ty = by + bh / 2;
        }
        compositor_warp_start(c->frame, WARP_RESTORE,
                              c->x, c->y, c->w, c->h, tx, ty);
    }

    wm_focus(c);
    wm_arrange();
    panel_update();
    taskbar_update();
}

/*
 * wm_close() — ask client <c> to close itself.
 * Polite path: WM_DELETE_WINDOW via WM_PROTOCOLS (the app can prompt,
 * "save changes?" etc.).  Apps that did not register the protocol get
 * XKillClient — abrupt but the only option left.
 */
void wm_close(Client *c)
{
    if (!c)
        return;
    if (c->delete_window) {
        XClientMessageEvent ev = { 0 };
        ev.type = ClientMessage;
        ev.window = c->win;
        ev.message_type = XInternAtom(dpy, "WM_PROTOCOLS", False);
        ev.format = 32;
        ev.data.l[0] = (long)a_wm_delete_window;
        ev.data.l[1] = CurrentTime;
        XSendEvent(dpy, c->win, False, NoEventMask, (XEvent *)&ev);
    } else {
        XKillClient(dpy, c->win);
    }
}

/*
 * wm_switch_ws() — change the visible workspace to <target>.
 *
 * Hide every client of the old desktop (ICCCM iconic), show every
 * client of the new one, focus its MRU-first window (or reset to root
 * when empty), then refresh the EWMH desktop property, the panel
 * pills and — when requested — the workspace OSD pill, and re-tile.
 * Out-of-range targets and no-ops are ignored.
 */
void wm_switch_ws(int target, bool show_osd)
{
    if (target < 0 || target >= GALAXY_WS_COUNT)
        return;
    if (target != ws_current) {
        for (Client *c = g_clients; c; c = c->next)
            if (c->ws == ws_current && !c->hidden) {
                compositor_warp_cancel(c->frame);   /* genies land now */
                frame_hide(c);                /* old desktop leaves sight */
            }
        ws_current = target;
        for (Client *c = g_clients; c; c = c->next)
            if (c->ws == ws_current && c->hidden && !c->minimized)
                frame_show(c);                /* new desktop comes back   */
    }
    Client *first = first_on_ws(ws_current);   /* pick the new focus */
    if (first)
        wm_focus(first);
    else {
        g_focused = nullptr;
        XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
        ewmh_update_active();
    }
    ewmh_update_current_desktop();
    panel_update();                           /* pills: the active one moved */
    taskbar_update();                         /* buttons: new desktop's set */
    if (show_osd)
        osd_desktop(target);
    wm_arrange();
}

/*
 * wm_send_to_ws() — move client <c> to workspace <target>.
 *
 * A window on the target desktop: hide it from the old one (iconic),
 * retag it, then show it and take focus if the target is the visible
 * desktop.  When it left the visible desktop, focus falls to the next
 * survivor here.  The panel refreshes (its title applet may lose the
 * focused window's name).
 */
void wm_send_to_ws(Client *c, int target)
{
    if (!c || target < 0 || target >= GALAXY_WS_COUNT || target == c->ws)
        return;
    bool was_here = (c->ws == ws_current);
    if (was_here && !c->hidden)
        frame_hide(c);                        /* leave the old desktop */
    c->ws = target;
    ewmh_set_client_states(c);                /* _NET_WM_DESKTOP moved */
    if (target == ws_current) {
        frame_show(c);                        /* arrived here: visible  */
        wm_focus(c);
        wm_arrange();
    } else if (was_here) {
        Client *next = first_on_ws(ws_current);   /* it left us: refocus */
        if (next)
            wm_focus(next);
        else {
            g_focused = nullptr;
            XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
            ewmh_update_active();
        }
        wm_arrange();
    }
    panel_update();
    taskbar_update();                 /* its button left / joined this bar */
}

/*
 * wm_set_fullscreen() — toggle the client's fullscreen state.
 * Entering: save the frame geometry, then cover the whole screen
 * (panel included) and raise.  Leaving: restore the saved geometry.
 * Frame, EWMH state, layout and panel all refresh; a fullscreen
 * client draws no decoration (see frame_draw).
 */
void wm_set_fullscreen(Client *c, bool on)
{
    if (!c || on == c->fullscreen)
        return;
    if (on) {
        c->save_x = c->x; c->save_y = c->y;   /* remember where we were */
        c->save_w = c->w; c->save_h = c->h;
        c->fullscreen = true;
        frame_set_geometry(c, 0, 0, sw, sh);  /* cover the whole screen */
        XRaiseWindow(dpy, c->frame);          /* above everything */
    } else {
        c->fullscreen = false;
        frame_set_geometry(c, c->save_x, c->save_y, c->save_w, c->save_h);
        wm_restack_panel();
    }
    frame_draw(c);
    ewmh_set_client_states(c);
    wm_arrange();
    panel_update();
}

/*
 * wm_set_maximized() — toggle the client's maximized state.
 * Like fullscreen but the panel stays visible: the frame fills the
 * area below the panel.  Geometry is saved on enter and restored on
 * leave.  EWMH exposes maximize as VERT+HORZ together, so one toggle
 * drives both flags (see ewmh.c set_client_props).
 */
void wm_set_maximized(Client *c, bool on)
{
    if (!c || on == c->maximized)
        return;
    if (on) {
        c->save_x = c->x; c->save_y = c->y;
        c->save_w = c->w; c->save_h = c->h;
        c->maximized = true;
        frame_set_geometry(c, 0, panel_height(), sw,
                           sh - panel_height() - taskbar_workarea_height());
        if (c->ws == ws_current && !c->hidden)
            XRaiseWindow(dpy, c->frame);      /* cover the tiled windows */
    } else {
        c->maximized = false;
        frame_set_geometry(c, c->save_x, c->save_y, c->save_w, c->save_h);
    }
    frame_draw(c);
    ewmh_set_client_states(c);
    wm_arrange();
    panel_update();
}

/*
 * wm_toggle_tiling() — flip tiling on the current workspace.
 * Enabling re-arranges immediately; disabling leaves windows where
 * they are (all become floaters).  A message bubble confirms the new
 * mode and the panel refreshes (its pills hint at tiling state).
 */
void wm_toggle_tiling(void)
{
    ws_tiling[ws_current] = !ws_tiling[ws_current];
    if (ws_tiling[ws_current])
        wm_arrange();
    char body[128];
    snprintf(body, sizeof body, "%s on workspace “%s”",
             ws_tiling[ws_current] ? "Tiling enabled" : "Tiling disabled — free float",
             ws_names[ws_current]);
    osd_message(GALAXY_NAME, body);
    panel_update();
}

/*
 * wm_update_title() — a client renamed itself (PropertyNotify).
 * Re-read the name, repaint the frame's title bar and update the panel.
 */
void wm_update_title(Client *c)
{
    if (!c)
        return;
    client_name(c);
    frame_draw(c);
    panel_update();
    taskbar_update();                    /* the button label follows */
}

/*
 * wm_cycle_focus() — Super+J / Super+K: focus the next/previous
 * visible client on this workspace in MRU order.  Gathers the list
 * (bounded at 128 windows), finds the current index and steps with a
 * proper modulo so the ends wrap around.
 */
void wm_cycle_focus(int dir)
{
    Client *list[128];
    int n = 0;
    for (Client *c = g_clients; c && n < 128; c = c->next)
        if (c->ws == ws_current && !c->hidden && !c->minimized)
            list[n++] = c;                    /* visible ones only */
    if (!n)
        return;
    int idx = 0;                               /* default: the first entry */
    for (int i = 0; i < n; i++)               /* where is the focus now? */
        if (list[i] == g_focused)
            idx = i;
    wm_focus(list[((idx + dir) % n + n) % n]); /* double-mod wraps safely */
}

/*
 * wm_quit_graceful() — Super+Shift+Escape: end the main loop; the
 * orderly shutdown in main.c restores all clients.
 */
void wm_quit_graceful(void)
{
    g_running = false;
}

/* ------------------------------------------------------------------ */
/* Alt-Tab                                                              */
/* ------------------------------------------------------------------ */

/*
 * wm_alt_tab_active() — true while a Super+Tab cycle is in progress.
 */
bool wm_alt_tab_active(void)
{
    return s_alttab_active;
}

/*
 * collect_ws_clients() — fill <list> with the visible clients of the
 * current workspace (MRU order, at most <max>), returning the count.
 * Shared by the cycle and the alt-tab highlight.
 */
static int collect_ws_clients(Client **list, int max)
{
    int n = 0;
    for (Client *c = g_clients; c && n < max; c = c->next)
        if (c->ws == ws_current && !c->hidden && !c->minimized)
            list[n++] = c;                    /* interactable windows only */
    return n;
}

/*
 * wm_alt_tab_step() — one Super+Tab press (dir ±1 for forward/back).
 * Entering the cycle grabs the keyboard (so the WM sees every key
 * until Super is released) and starts at the next window; every
 * further press advances the highlight, which is shown in the OSD
 * pill.  Releasing Super commits (wm_alt_tab_commit).
 */
void wm_alt_tab_step(int dir)
{
    Client *list[128];
    int n = collect_ws_clients(list, 128);
    if (!n)
        return;
    if (!s_alttab_active) {
        s_alttab_active = 1;
        /* first press: highlight the next window, wrapping backwards */
        s_alttab_idx = (n > 1) ? (dir > 0 ? 1 : n - 1) : 0;
        if (XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync, CurrentTime)
                != GrabSuccess)
            fprintf(stderr, GALAXY_NAME ": alt-tab keyboard grab failed\n");
    } else {
        s_alttab_idx = ((s_alttab_idx + dir) % n + n) % n;   /* step + wrap */
    }
    s_alttab_c = list[s_alttab_idx];
    osd_alt_tab(s_alttab_c->name, s_alttab_idx + 1, n);
}

/*
 * wm_alt_tab_commit() — Super released: adopt the highlighted window.
 * Releases the keyboard grab and focuses the candidate (unless it
 * vanished or moved away mid-cycle) after clearing the OSD pill.
 */
void wm_alt_tab_commit(void)
{
    if (!s_alttab_active)
        return;
    s_alttab_active = 0;
    XUngrabKeyboard(dpy, CurrentTime);
    osd_alt_tab_clear();
    if (s_alttab_c && s_alttab_c->ws == ws_current && !s_alttab_c->hidden)
        wm_focus(s_alttab_c);
    s_alttab_c = nullptr;
}

/*
 * wm_alt_tab_abort() — cancel the cycle without changing focus
 * (e.g. Escape pressed first).  Mirrors commit without the focus call.
 */
void wm_alt_tab_abort(void)
{
    if (!s_alttab_active)
        return;
    s_alttab_active = 0;
    XUngrabKeyboard(dpy, CurrentTime);
    osd_alt_tab_clear();
    s_alttab_c = nullptr;
}

/* ------------------------------------------------------------------ */
/* Keyboard                                                             */
/* ------------------------------------------------------------------ */

/*
 * wm_key() — one KeyPress reached the WM (root grab).
 *
 * The open launcher eats keys first (launcher_key); it also receives
 * plain typing, so everything below only applies to Super chords.
 * While alt-tab is armed, any non-Tab key commits the cycle.  The
 * switch implements the actions documented on the s_keys table.
 */
static void wm_key(XKeyEvent *e)
{
    if (launcher_is_open() && launcher_key(e))
        return;                               /* the launcher consumed it */
    if (settings_is_open() && settings_key(e))
        return;                               /* the settings GUI ate it */

    KeySym sym = XLookupKeysym(e, (e->state & ShiftMask) ? 1 : 0);
    if (!(e->state & Mod4Mask))
        return;                              /* all bindings are Super-* */

    if (s_alttab_active && sym != XK_Tab)
        wm_alt_tab_commit();                  /* any other key finishes it */

    switch (sym) {
    case XK_space:
    case XK_Return:
        launcher_toggle();
        break;
    case XK_Tab:
        wm_alt_tab_step((e->state & ShiftMask) ? -1 : 1);
        break;
    case XK_q:
    case XK_c:
        if (g_focused) wm_close(g_focused);
        break;
    case XK_f:
        if (g_focused) wm_set_fullscreen(g_focused, !g_focused->fullscreen);
        break;
    case XK_m:
        if (g_focused) wm_set_maximized(g_focused, !g_focused->maximized);
        break;
    case XK_i:                                 /* minimize / restore */
        if (g_focused) {
            if (g_focused->minimized)
                wm_restore(g_focused);
            else
                wm_minimize(g_focused);
        }
        break;
    case XK_s:                                 /* settings GUI */
        settings_toggle();
        break;
    case XK_t:
        wm_toggle_tiling();
        break;
    case XK_j:
        wm_cycle_focus(1);
        break;
    case XK_k:
        wm_cycle_focus(-1);
        break;
    case XK_h:
        ws_master_ratio[ws_current] =
            fmax(0.25, ws_master_ratio[ws_current] - 0.05);
        wm_arrange();
        break;
    case XK_l:
        ws_master_ratio[ws_current] =
            fmin(0.75, ws_master_ratio[ws_current] + 0.05);
        wm_arrange();
        break;
    case XK_Left:                             /* nudge floating windows */
        if (g_focused && g_focused->floating && !g_focused->hidden)
            frame_set_geometry(g_focused, g_focused->x - 24, g_focused->y,
                               g_focused->w, g_focused->h);
        break;
    case XK_Right:
        if (g_focused && g_focused->floating && !g_focused->hidden)
            frame_set_geometry(g_focused, g_focused->x + 24, g_focused->y,
                               g_focused->w, g_focused->h);
        break;
    case XK_Up:
        if (g_focused && g_focused->floating && !g_focused->hidden)
            frame_set_geometry(g_focused, g_focused->x, g_focused->y - 24,
                               g_focused->w, g_focused->h);
        break;
    case XK_Down:
        if (g_focused && g_focused->floating && !g_focused->hidden)
            frame_set_geometry(g_focused, g_focused->x, g_focused->y + 24,
                               g_focused->w, g_focused->h);
        break;
    case XK_1: case XK_2: case XK_3: case XK_4: case XK_5: case XK_6: {
        int ws = (int)(sym - XK_1);            /* digit → workspace index */
        if (e->state & ShiftMask) {
            if (g_focused) wm_send_to_ws(g_focused, ws);   /* move window */
        } else {
            wm_switch_ws(ws, true);            /* just switch desktop */
        }
        break;
    }
    case XK_Escape:
        if (e->state & ShiftMask)
            wm_quit_graceful();
        break;
    default:
        break;
    }
}

/*
 * wm_key_release() — KeyRelease half of the bindings.  Only the
 * alt-tab cycle cares: releasing either Super key commits the pending
 * focus target (the classic "hold Super, tap Tab, release" gesture).
 */
static void wm_key_release(XKeyEvent *e)
{
    if (!s_alttab_active)
        return;
    KeySym sym = XLookupKeysym(e, 0);
    if (sym == XK_Super_L || sym == XK_Super_R)
        wm_alt_tab_commit();
}

/* ------------------------------------------------------------------ */
/* Master event dispatch                                                */
/* ------------------------------------------------------------------ */

/*
 * wm_dispatch() — route one X event to whichever module owns it.
 *
 * This is the heart of the shell: every window-management protocol
 * (ICCCM MapRequest/ConfigureRequest/UnmapNotify, EWMH client
 * messages), all pointer interaction on frames / panel / launcher,
 * the keyboard shortcuts, and the exposes that repaint decorations.
 * Events nobody claims fall through silently.
 */
void wm_dispatch(XEvent *e)
{
    switch (e->type) {
    case MapRequest: {
        Client *c = wm_find_client(e->xmaprequest.window);
        if (c) {                              /* already ours: re-map */
            XMapWindow(dpy, c->win);
            if (c->minimized) {
                wm_restore(c);              /* the app asked us back */
            } else if (c->hidden) {
                frame_show(c);
                wm_focus(c);
            }
        } else {
            wm_manage(e->xmaprequest.window);  /* a brand-new window */
        }
        break;
    }

    case ConfigureRequest: {
        XConfigureRequestEvent *ev = &e->xconfigurerequest;
        Client *c = wm_find_client(ev->window);
        if (!c) {
            /* unmanaged window (OR children, dock strays): let it be */
            XWindowChanges wc = { 0 };
            wc.x = ev->x; wc.y = ev->y;
            wc.width = ev->width; wc.height = ev->height;
            wc.border_width = ev->border_width;
            wc.sibling = ev->above;
            wc.stack_mode = ev->detail;
            xtrap_push();
            XConfigureWindow(dpy, ev->window, (unsigned)ev->value_mask, &wc);
            xtrap_pop();
            break;
        }
        /* ours: grant size changes unless a layout owns the geometry */
        int nw = c->w, nh = c->h;
        if (ev->value_mask & CWWidth)  nw = ev->width  + c->decw;
        if (ev->value_mask & CWHeight) nh = ev->height + c->dech;
        bool fixed = c->fullscreen || c->maximized || c->dock ||
                     (ws_tiling[c->ws] && !c->floating && !c->transient);
        if (!fixed) {
            int nx = c->x, ny = c->y;
            if ((ev->value_mask & (CWX | CWY)) == (CWX | CWY)) {
                nx = ev->x; ny = ev->y;       /* honor position requests */
            }
            frame_set_geometry(c, nx, ny, nw, nh);
        }
        break;
    }

    case UnmapNotify: {
        /* WM-induced unmaps during hide/minimize keep the client managed.
         * A visible client's own unmap is a withdrawal. */
        if (e->xunmap.send_event)
            break;
        Client *c = wm_find_client(e->xunmap.window);
        if (c && !c->hidden && !c->minimized)
            wm_unmanage(c, false);
        break;
    }

    case DestroyNotify: {
        Client *c = wm_find_client(e->xdestroywindow.window);
        if (c)
            wm_unmanage(c, true);             /* the window is gone */
        break;
    }

    case ReparentNotify: {
        XReparentEvent *ev = &e->xreparent;
        if (ev->window == root)
            break;                       /* X server startup noise */
        Client *c = wm_find_client(ev->window);
        if (c && ev->parent != c->frame)
            wm_unmanage(c, false);      /* someone took the client away */
        break;
    }

    case EnterNotify: {
        XCrossingEvent *ev = &e->xcrossing;
        if (ev->mode != NotifyGrab && ev->mode != NotifyUngrab) {
            Client *frame = wm_find_frame(ev->window);
            if (frame)
                frame_pointer_hover(frame, ev->x, ev->y);
            Client *c = wm_find_client(ev->window);
            if (c && !frame_dragging())       /* focus follows the pointer, */
                wm_focus(c);                  /* but never mid-drag */
        }
        break;
    }

    case ButtonPress: {
        XButtonEvent *ev = &e->xbutton;
        if (ev->window == g_panel_win) {       /* a panel applet was hit */
            panel_click(ev);
            break;
        }
        if (session_menu_is_window(ev->window)) {
            session_menu_button(ev);
            break;
        }
        if (popover_is_window(ev->window)) {  /* the overflow popover   */
            popover_button(ev);
            break;
        }
        if (ev->window == taskbar_window()) {  /* a taskbar button was hit */
            taskbar_click(ev);
            break;
        }
        if (settings_is_open() && settings_is_window(ev->window)) {
            settings_button(ev);               /* a settings row/button */
            break;
        }
        if (launcher_is_open()) {              /* launcher rows / scrim */
            launcher_button(ev);
            break;
        }
        if (ev->window == root) {
            /* Super+drag anywhere inside a window */
            if (ev->state & Mod4Mask) {
                Client *c = wm_find_client(ev->subwindow);
                if (!c)                       /* the press was on a frame */
                    c = wm_find_frame(ev->subwindow);
                if (c)
                    frame_begin_super_drag(c, ev->button, ev->x_root, ev->y_root);
            }
            break;
        }
        Client *fc = wm_find_frame(ev->window);
        if (fc) {                              /* title bar / border action */
            frame_pointer_press(fc, ev);
            break;
        }
        Client *c = wm_find_client(ev->window);
        if (c) {
            wm_focus(c);
        }
        if (c && (ev->button == Button1 || ev->button == Button3)) {
            int fx = ev->x + c->offx;
            int fy = ev->y + c->offy;
            bool near_edge = fx < GALAXY_RESIZE_EDGE ||
                fx >= c->w - GALAXY_RESIZE_EDGE ||
                fy >= c->h - GALAXY_RESIZE_EDGE;
            if (near_edge) {
                XButtonEvent frame_event = *ev;
                frame_event.window = c->frame;
                frame_event.x = fx;
                frame_event.y = fy;
                frame_pointer_press(c, &frame_event);
            }
        }
        break;
    }

    case LeaveNotify:
        if (e->xcrossing.window == taskbar_window())
            taskbar_leave();
        else {
            Client *frame = wm_find_frame(e->xcrossing.window);
            if (frame)
                frame_pointer_hover(frame, -1, -1);
        }
        break;

    case MotionNotify:
        if (e->xmotion.window == taskbar_window())
            taskbar_motion(&e->xmotion);
        else {
            Client *frame = wm_find_frame(e->xmotion.window);
            if (frame)
                frame_pointer_hover(frame, e->xmotion.x, e->xmotion.y);
            frame_pointer_motion(&e->xmotion); /* an active drag updates */
        }
        break;

    case ButtonRelease:
        frame_pointer_release();               /* finish the drag */
        break;

    case KeyPress:
        wm_key(&e->xkey);
        break;

    case KeyRelease:
        wm_key_release(&e->xkey);
        break;

    case PropertyNotify: {
        XPropertyEvent *ev = &e->xproperty;
        Client *c = wm_find_client(ev->window);
        if (!c)
            break;                             /* not a managed client */
        if (ev->atom == XA_WM_NAME || ev->atom == a_net_wm_name)
            wm_update_title(c);               /* renamed itself */
        else if (ev->atom == a_net_wm_icon) {  /* a new icon arrived */
            taskbar_icon_free(c);            /* drop the cached one */
            frame_draw(c);
            taskbar_update();
        }
        else if (ev->atom == XA_WM_HINTS) {    /* urgency flag changed */
            XWMHints *h = XGetWMHints(dpy, c->win);
            c->urgent = h && (h->flags & XUrgencyHint);
            if (h)
                XFree(h);
            frame_draw(c);                     /* urgent title bar highlight */
            panel_update();
        }
        break;
    }

    case Expose: {
        if (e->xexpose.count > 0)
            break;                       /* wait for the last in the series */
        Window w = e->xexpose.window;
        if (w == g_panel_win) {
            panel_update();                    /* repaint the panel */
            break;
        }
        if (session_menu_is_window(w)) {
            session_menu_expose(w);
            break;
        }
        if (popover_is_window(w)) {
            popover_paint();                   /* redraw the strip */
            break;
        }
        if (w == taskbar_window()) {
            taskbar_update();                  /* repaint the taskbar */
            break;
        }
        if (settings_is_window(w)) {
            settings_paint();                  /* redraw the dialog */
            break;
        }
        if (launcher_is_open() && launcher_is_window(w)) {
            launcher_paint();                  /* redraw the overlay */
            break;
        }
        osd_expose(w);                         /* a bubble needs redrawing */
        Client *fc = wm_find_frame(w);
        if (fc)
            frame_draw(fc);                    /* decoration damaged */
        break;
    }

    case ConfigureNotify: {
        Client *fc = wm_find_frame(e->xconfigure.window);
        if (fc) {
            if (fc->frame_draw_w != e->xconfigure.width ||
                    fc->frame_draw_h != e->xconfigure.height)
                frame_draw(fc);               /* resize changed the chrome */
            compositor_track_geometry(fc->frame, e->xconfigure.width,
                                      e->xconfigure.height);
        }
        break;
    }

    case ClientMessage:
        ewmh_client_message(&e->xclient);      /* pagers / test harness */
        break;

    default:
        break;
    }
}
