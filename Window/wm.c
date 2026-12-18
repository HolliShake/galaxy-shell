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
#include <ctype.h>
#include <X11/extensions/shape.h>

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
static bool s_replaying_click = false; /* preserve its passive grab */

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
        if ((c->ws == ws || c->sticky) && !c->hidden && !c->minimized)
            return c;
    return nullptr;
}

/*
 * Show desktop (EWMH _NET_SHOWING_DESKTOP): when active, every
 * visible client on the current workspace is minimized; toggling off
 * restores exactly the set that was hidden by the mode, leaving
 * windows the user minimized by hand alone.
 */
static bool s_show_desktop = false;

/*
 * wm_show_desktop() — toggle the mode.  On enter, every non-sticky
 * visible client of the current workspace is minimized and remembered
 * in the "shades" flag (a user-minimized window stays where it is —
 * restoring it is not our business).  On leave, every shaded window
 * is restored; sticky windows are never shaded (they are visible on
 * every workspace, so showing the desktop would have to unmap them
 * everywhere at once — the EWMH leaves that exact case to the WM).
 */
void wm_show_desktop(bool on)
{
    if (on == s_show_desktop)
        return;
    s_show_desktop = on;
    if (on) {
        for (Client *c = g_clients; c; c = c->next) {
            if (c->ws != ws_current || c->hidden || c->minimized ||
                    c->sticky || c->dock)
                continue;
            c->shades = true;
            wm_minimize(c);
        }
    } else {
        for (Client *c = g_clients; c; c = c->next) {
            if (!c->shades)
                continue;
            c->shades = false;
            wm_restore(c);
        }
    }
    ewmh_update_showing_desktop();
    taskbar_update();
    panel_update();
}

bool wm_showing_desktop(void)
{
    return s_show_desktop;
}

/*
 * wm_set_sticky() — pin a window to every workspace (EWMH
 * _NET_WM_STATE_STICKY, _NET_WM_DESKTOP 0xFFFFFFFF).  A sticky window
 * is simply never hidden by a desktop switch and reports desktop
 * 0xFFFFFFFF; un-sticking returns it to the workspace it came from.
 */
void wm_set_sticky(Client *c, bool on)
{
    if (!c || on == c->sticky)
        return;
    c->sticky = on;
    if (!on && c->ws != ws_current && !c->hidden && !c->minimized) {
        /* un-pinned onto a workspace that is not in view: hide it like
         * a window that just arrived there (the switch semantics are
         * already in place; this is the same state transition) */
        frame_hide(c);
        c->hidden = true;
        ewmh_update_hidden_states();
    }
    ewmh_set_client_states(c);
    frame_draw(c);
    wm_arrange();
    panel_update();
    taskbar_update();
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
 * Configurable keybindings (section 7 of Settings/TODO.md).
 *
 * Every shortcut lives in the [keys] section of galaxy.conf as
 * "<action> = <combo>", where a combo is modifier tokens joined with
 * '+' plus one key name: "super+space", "super+shift+tab",
 * "super+ctrl+left", …  Modifier tokens: super, ctrl, alt, shift.
 * Key names are X keysym names ("space", "return", "escape", "tab",
 * "left", letters, digits, "f1"…).  Unlisted keys keep the built-in
 * default; a key set to "" disables it.
 */
typedef enum {
    KA_NONE = 0,
    KA_LAUNCHER,                             /* toggle the run dialog   */
    KA_ALTTAB, KA_ALTTAB_BACK,               /* cycle windows           */
    KA_CLOSE, KA_FULLSCREEN, KA_MAXIMIZE, KA_MINIMIZE,
    KA_SETTINGS, KA_TILING,
    KA_FOCUS_NEXT, KA_FOCUS_PREV,
    KA_RATIO_DOWN, KA_RATIO_UP,              /* tiling master column    */
    KA_SNAP_LEFT, KA_SNAP_RIGHT, KA_SNAP_TOP, KA_SNAP_BOTTOM,
    KA_SNAP_TL, KA_SNAP_TR, KA_SNAP_BL, KA_SNAP_BR,
    KA_NUDGE_LEFT, KA_NUDGE_RIGHT, KA_NUDGE_UP, KA_NUDGE_DOWN,
    KA_WS, KA_SEND_WS,                       /* arg = workspace index   */
    KA_STICKY,                               /* pin to all workspaces   */
    KA_SHOW_DESKTOP,                         /* minimize everything     */
    KA_LOCK,                                  /* screen lock (Sec 4)      */
    KA_QUIT,
} KeyAction;

typedef struct {
    unsigned   mods;                         /* X11 modifier mask       */
    KeySym     sym;
    KeyAction  action;
    int        arg;
} KeyBind;

#define MAX_BINDS 64
static KeyBind s_binds[MAX_BINDS];
static int     s_nbinds;

/* The default table: config key, action, argument, default combo. */
static const struct {
    const char *name;
    KeyAction action;
    int arg;
    const char *combo;
} s_key_defaults[] = {
    { "launcher",       KA_LAUNCHER,    0, "super+space" },
    { "launcher_alt",   KA_LAUNCHER,    0, "super+return" },
    { "alt_tab",        KA_ALTTAB,      0, "super+tab" },
    { "alt_tab_back",   KA_ALTTAB_BACK, 0, "super+shift+tab" },
    { "close",          KA_CLOSE,       0, "super+q" },
    { "close_alt",      KA_CLOSE,       0, "super+c" },
    { "fullscreen",     KA_FULLSCREEN,  0, "super+f" },
    { "maximize",       KA_MAXIMIZE,    0, "super+m" },
    { "minimize",       KA_MINIMIZE,    0, "super+i" },
    { "settings",       KA_SETTINGS,    0, "super+s" },
    { "tiling",         KA_TILING,      0, "super+t" },
    { "next",           KA_FOCUS_NEXT,  0, "super+j" },
    { "prev",           KA_FOCUS_PREV,  0, "super+k" },
    { "ratio_down",     KA_RATIO_DOWN,  0, "super+h" },
    { "ratio_up",       KA_RATIO_UP,    0, "super+l" },
    { "snap_left",      KA_SNAP_LEFT,   0, "super+left" },
    { "snap_right",     KA_SNAP_RIGHT,  0, "super+right" },
    { "snap_top",       KA_SNAP_TOP,    0, "super+up" },
    { "snap_bottom",    KA_SNAP_BOTTOM, 0, "super+down" },
    { "snap_top_left",  KA_SNAP_TL,     0, "super+ctrl+left" },
    { "snap_top_right", KA_SNAP_TR,     0, "super+ctrl+right" },
    { "snap_bottom_left",  KA_SNAP_BL,  0, "super+shift+left" },
    { "snap_bottom_right", KA_SNAP_BR,  0, "super+shift+right" },
    { "nudge_left",     KA_NUDGE_LEFT,  0, "super+alt+left" },
    { "nudge_right",    KA_NUDGE_RIGHT, 0, "super+alt+right" },
    { "nudge_up",       KA_NUDGE_UP,    0, "super+alt+up" },
    { "nudge_down",     KA_NUDGE_DOWN,  0, "super+alt+down" },
    { "ws_1", KA_WS, 0, "super+1" }, { "ws_2", KA_WS, 1, "super+2" },
    { "ws_3", KA_WS, 2, "super+3" }, { "ws_4", KA_WS, 3, "super+4" },
    { "ws_5", KA_WS, 4, "super+5" }, { "ws_6", KA_WS, 5, "super+6" },
    { "ws_7", KA_WS, 6, "super+7" }, { "ws_8", KA_WS, 7, "super+8" },
    { "ws_9", KA_WS, 8, "super+9" },
    { "send_1", KA_SEND_WS, 0, "super+shift+1" },
    { "send_2", KA_SEND_WS, 1, "super+shift+2" },
    { "send_3", KA_SEND_WS, 2, "super+shift+3" },
    { "send_4", KA_SEND_WS, 3, "super+shift+4" },
    { "send_5", KA_SEND_WS, 4, "super+shift+5" },
    { "send_6", KA_SEND_WS, 5, "super+shift+6" },
    { "send_7", KA_SEND_WS, 6, "super+shift+7" },
    { "send_8", KA_SEND_WS, 7, "super+shift+8" },
    { "send_9", KA_SEND_WS, 8, "super+shift+9" },
    { "lock",           KA_LOCK,        0, "super+escape" },
    { "sticky",         KA_STICKY,      0, "super+p" },
    { "show_desktop",   KA_SHOW_DESKTOP, 0, "super+d" },
    { "quit",           KA_QUIT,        0, "super+shift+escape" },
};

/*
 * parse_combo() — "super+shift+left" → (Mod4Mask|ShiftMask, XK_Left).
 * The final token is the key (an X keysym name); earlier tokens are
 * modifiers.  Returns False when a token is unknown, so a typo in
 * galaxy.conf falls back to the default instead of grabbing garbage.
 */

/* keysym_from_name() — XStringToKeysym with case tolerance: users
 * write "left", the canonical keysym name is "Left".  Try the token
 * as-is, then first-letter-capital, then upper, then lower. */
static KeySym keysym_from_name(const char *name)
{
    KeySym sym = XStringToKeysym(name);
    if (sym != NoSymbol)
        return sym;
    char buf[64];
    snprintf(buf, sizeof buf, "%s", name);
    if (buf[0]) {
        buf[0] = (char)toupper((unsigned char)buf[0]);
        sym = XStringToKeysym(buf);
        if (sym != NoSymbol)
            return sym;
        for (char *p = buf; *p; p++)
            *p = (char)toupper((unsigned char)*p);
        sym = XStringToKeysym(buf);
        if (sym != NoSymbol)
            return sym;
        for (char *p = buf; *p; p++)
            *p = (char)tolower((unsigned char)*p);
        sym = XStringToKeysym(buf);
    }
    return sym;
}

static bool parse_combo(const char *combo, unsigned *mods, KeySym *sym)
{
    *mods = 0;
    *sym = NoSymbol;
    if (!combo || !*combo)
        return false;
    char buf[96];
    snprintf(buf, sizeof buf, "%s", combo);
    unsigned m = 0;
    KeySym k = NoSymbol;
    bool any = false;
    char *save = nullptr;
    for (char *tok = strtok_r(buf, "+", &save); tok;
            tok = strtok_r(nullptr, "+", &save)) {
        any = true;
        if (strcasecmp(tok, "super") == 0)          m |= Mod4Mask;
        else if (strcasecmp(tok, "ctrl") == 0)      m |= ControlMask;
        else if (strcasecmp(tok, "control") == 0)   m |= ControlMask;
        else if (strcasecmp(tok, "alt") == 0)       m |= Mod1Mask;
        else if (strcasecmp(tok, "shift") == 0)     m |= ShiftMask;
        else k = keysym_from_name(tok);     /* the key (last one wins) */
    }
    if (!any || k == NoSymbol)
        return false;
    *mods = m;
    *sym = k;
    return true;
}

/*
 * wm_keybinds_init() — resolve every [keys] entry (config overrides on
 * top of the defaults), grab it through the backend and remember it
 * for wm_key().  Bindings beyond the live workspace count are still
 * grabbed; wm_key ignores out-of-range workspaces.
 */
static void wm_keybinds_init(void)
{
    char key[32];
    for (size_t i = 0; i < sizeof s_key_defaults / sizeof s_key_defaults[0]
                 && s_nbinds < MAX_BINDS; i++) {
        snprintf(key, sizeof key, "keys.%s", s_key_defaults[i].name);
        const char *combo = cfg_str(key, s_key_defaults[i].combo);
        unsigned mods = 0;
        KeySym sym = NoSymbol;
        if (!combo || !*combo)
            continue;                          /* disabled: set to ""     */
        if (!parse_combo(combo, &mods, &sym) || sym == NoSymbol) {
            fprintf(stderr, GALAXY_NAME ": ignoring bad keybinding "
                    "'%s = %s'\n", s_key_defaults[i].name, combo);
            continue;
        }
        if (!backend->grab_key(mods, (uint32_t)sym))
            continue;                          /* not on this keyboard   */
        s_binds[s_nbinds++] = (KeyBind){
            .mods = mods, .sym = sym,
            .action = s_key_defaults[i].action, .arg = s_key_defaults[i].arg,
        };
    }
}

/* The live bindings' modifier masks are stored with the lock bits
 * cleared; matches ignore Caps/Num/ScrollLock exactly like the grab. */
#define WM_LOCK_MASKS (LockMask | Mod2Mask | Mod5Mask)

static KeyBind *find_bind(KeySym sym, unsigned state)
{
    unsigned mods = state & ~WM_LOCK_MASKS;
    for (int i = 0; i < s_nbinds; i++)
        if (s_binds[i].sym == sym && s_binds[i].mods == mods)
            return &s_binds[i];
    return nullptr;
}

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

    /* A bare X session inherits no useful root cursor from a display
     * manager.  Install one explicitly before any shell surfaces map. */
    Cursor pointer = galaxy_cursor("left_ptr", XC_left_ptr);
    if (pointer != None)
        XDefineCursor(dpy, root, pointer);

    /* keyboard shortcuts: the [keys] table (config overrides on the
     * built-in defaults), grabbed through the backend's lock-tolerant
     * grab — a passive grab matches the modifier mask exactly, so a
     * plain Mod4 grab silently stops working the moment NumLock is
     * on; the backend grabs each binding for all 8 lock states. */
    wm_keybinds_init();

    /* Super+drag decoration: clients keep all input over their content. */
    for (int button = 1; button <= 3; button++) {
        if (button != 1 && button != 3)      /* only buttons 1 and 3 */
            continue;
        backend->grab_button(button, GMOD_SUPER);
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
 * apply_opacity() — read the client's _NET_WM_WINDOW_OPACITY (spec: a
 * CARDINAL, the opacity scaled by 0xffffffff) and scale the
 * compositor's paint factor of its FRAME — the toplevel the
 * compositor actually paints.  A missing property means fully
 * opaque; the property is reread whenever the app changes it.
 */
static void apply_opacity(Client *c)
{
    Atom type = None;
    int fmt = 0;
    unsigned long n = 0, rest = 0;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(dpy, c->win, a_net_wm_window_opacity, 0, 1,
                           False, XA_CARDINAL, &type, &fmt, &n, &rest,
                           &data) == Success && data && n >= 1) {
        unsigned long v = *(unsigned long *)data;
        compositor_set_opacity(c->frame, (double)v / (double)0xffffffffu);
    }
    if (data)
        XFree(data);
    else
        compositor_set_opacity(c->frame, 1.0);
}

/*
 * client_read_size_hints() — (re)read the client's WM_NORMAL_HINTS into
 * the Client's constraint fields, resetting them to sane defaults
 * first so a withdrawn property can never leave stale hints behind.
 * Called at manage time and whenever the client rewrites the property
 * (terminals resize their grid hints as their font changes).
 */
void client_read_size_hints(Client *c)
{
    c->min_w = c->min_h = 1;                  /* sane floor defaults */
    c->max_w = c->max_h = 0;                  /* 0 = no maximum */
    c->base_w = c->base_h = 0;
    c->inc_w = c->inc_h = 1;
    c->hint_flags = 0;
    XSizeHints sh;
    long supplied = 0;
    if (XGetWMNormalHints(dpy, c->win, &sh, &supplied)) {
        c->hint_flags = sh.flags;
        if (sh.flags & PMinSize) { c->min_w = sh.min_width;  c->min_h = sh.min_height; }
        if (sh.flags & PBaseSize) { c->base_w = sh.base_width; c->base_h = sh.base_height; }
        if (sh.flags & PResizeInc) { c->inc_w = sh.width_inc ? sh.width_inc : 1;
                                     c->inc_h = sh.height_inc ? sh.height_inc : 1; }
        if (sh.flags & PMaxSize) { c->max_w = sh.max_width; c->max_h = sh.max_height; }
    }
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
 * Windows that are override-redirect, InputOnly, already managed, or
 * content of the system tray (Applets/tray.c) are ignored.
 */
void wm_manage(Window w)
{
    if (w == root || wm_find_client(w) || tray_owns_window(w))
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
    /* A window that is VIEWABLE here was adopted by the startup scan
     * (windows that existed before the shell became the WM) — it is
     * mapped at reparent time, and XReparentWindow then generates
     * real UnmapNotify events for it (one per event channel the WM
     * listens on).  Those unmaps are the reparent's own doing, not a
     * withdrawal (ICCCM 4.1.4): remember the request's serial so the
     * dispatch can drop exactly those events and keep the client. */
    c->reparent_unmap_serial = wa.map_state == IsViewable ? 1 : 0;
    c->dock = ewmh_is_dock(w);
    /* a dock may reserve screen edges through struts; a toplevel may
     * map asking to be left out of taskbars — both read before the
     * state property is rewritten below. */
    c->skip_taskbar = !c->dock && ewmh_mapped_skip_taskbar(w);

    /* Listen for the client's lifecycle and property changes BEFORE any
     * property is read: a change racing the read would otherwise be lost
     * (ICCCM 4.1.9 — select first, then query).  Click-to-focus uses
     * passive grabs on inactive clients, then replays clicks to the
     * application. */
    XSelectInput(dpy, w, StructureNotifyMask | PropertyChangeMask);
    XAddToSaveSet(dpy, w);                    /* survive us if we crash */
    /* Forced internal decoration — unified desktop policy: every
     * non-dock toplevel receives the shell's own Material frame, and
     * NO client request can lift it.  A _GTK_FRAME_EXTENTS property
     * is not honored as an undecoration request: the shell keeps
     * advertising the atom in _NET_SUPPORTED so GTK popup menus map
     * on 32-bit ARGB surfaces, but a client that draws its own
     * header bar simply renders it inside the shell frame, exactly
     * like any other app content.  No MWM decoration hints are
     * honored either — the decoration is non-overridable. */
    /* A window may map with EWMH state already set — a player that went
     * fullscreen before showing itself, or one that is re-mapped while
     * fullscreen.  The hint has to be read now: ewmh_set_client_states()
     * below replaces the property with the state the shell tracks. */
    bool wants_fullscreen = !c->dock && ewmh_mapped_fullscreen(w);
    /* a window may equally map already pinned to every desktop */
    c->sticky = !c->dock && ewmh_mapped_sticky(w);

    client_name(c);

    Window trans = None;
    if (XGetTransientForHint(dpy, w, &trans) && trans != None && trans != w)
        c->transient = true;                  /* a dialog: always floats */
    c->floating = c->transient || c->dock || !ws_tiling[ws_current];

    /* ICCCM size hints */
    client_read_size_hints(c);

    /* EWMH struts of a dock client (_NET_WM_STRUT_PARTIAL / legacy) */
    ewmh_read_struts(c);

    /* CSD content insets — read AFTER the PropertyChangeMask select
     * above, so an update that lands mid-manage still arrives as a
     * PropertyNotify.  frame_create() wraps the CONTENT, not the
     * shadow margins. */
    client_read_content_extents(c);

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

    frame_create(c, &wa);                     /* build + reparent frame  */
    /* Per-window rules from galaxy.conf [rules] (Window/rules.c):
     * matched by WM_CLASS, applied after the frame exists (a size rule
     * needs the decoration insets) but before the first map/layout, so
     * a ruled window never flashes in the wrong place. */
    wm_apply_rules(c);
    apply_opacity(c);                /* honor a pre-set _NET_WM_OPACITY */
    client_link(c);                           /* MRU head (it's focused) */
    ewmh_update_net_client_list();
    ewmh_set_client_states(c);

    frame_show(c);                            /* map frame + NormalState */
    if (c->ws != ws_current && !c->sticky) {
        /* a rule placed the window on another workspace: it maps out
         * of sight immediately, exactly like a switch arrived between
         * the map and the layout */
        frame_hide(c);
        if (g_focused == c) {
            g_focused = nullptr;
            XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
            ewmh_update_active();
        }
    }
    frame_send_configure(c);            /* ICCCM: tell it its geometry */
    ewmh_set_frame_extents(c);

    wm_focus(c);                             /* focus first, so a tiled  */
    if (ws_tiling[c->ws] && !c->floating)    /* layout makes it master   */
        wm_arrange();
    taskbar_update();                        /* a new button joins the bar */
    ewmh_struts_recheck();     /* a docking panel may have reserved edges */
    if (wants_fullscreen)                    /* honor the state it mapped with */
        wm_set_fullscreen(c, true);
}

/*
 * client_is_viewable() — whether the client window itself is on screen
 * right now (mapped all the way up to the root).  A dead window is not.
 */
static bool client_is_viewable(Window w)
{
    XWindowAttributes wa;
    xtrap_push();                           /* the window may already be gone */
    bool viewable = XGetWindowAttributes(dpy, w, &wa) &&
                    wa.map_state == IsViewable;
    xtrap_pop();
    return viewable;
}

/*
 * wm_unmanage() — drop a client from the shell.
 *
 * <destroyed> says whether the application window still exists: when
 * it does (unmanage on quit / reparent away), the client is handed
 * back to the root at its on-screen position, unmapped from our frame
 * and removed from the save set — it must be fully usable by the next
 * WM.  The frame window is destroyed either way, its caches dropped,
 * and the compositor told (after a copy of its last pixels when the
 * window leaves the screen, so that it fades out).  Afterwards focus
 * moves to the next window on this workspace (or the root), and the
 * layout + panel refresh.
 */
void wm_unmanage(Client *c, bool destroyed)
{
    frame_cancel_drag(c);
    if (g_focused == c)
        g_focused = nullptr;
    client_unlink(c);
    if (s_alttab_c == c) {
        s_alttab_c = nullptr;
        if (s_alttab_active)
            osd_alt_tab_clear();
    }

    /* Keep a copy of the window's last painted pixels before the frame
     * goes away: it fades and shrinks out over [animation] fade_ms
     * instead of vanishing between two frames.  Only when the window really
     * leaves the screen: a client handed elsewhere (adopted by the tray,
     * reparented by someone else) stays visible where it is and must not
     * get a fading double.  Ahead of the warp cancel: a window that is
     * mid-genie is already animated away, and the compositor skips it (the
     * scene holds its strips, not the window). */
    if (destroyed || !client_is_viewable(c->win))
        compositor_fade_out(c->frame);
    compositor_warp_cancel(c->frame);          /* a dying genie lands now */
    taskbar_icon_free(c);                     /* its cached icon too */

    if (!destroyed) {
        /* hand the still-alive client back to the root: undo the WM's
         * bounding shape and restore its own CSD geometry (the window
         * keeps its content + shadow size — exactly what it published) */
        xtrap_push();                         /* the window may die mid-way */
        XUngrabButton(dpy, AnyButton, AnyModifier, c->win);
        XUnmapWindow(dpy, c->frame);
        if (c->shaped_by_wm)              /* undo our bounding shape; a set
                                          * flag implies the extension ran */
            XShapeCombineMask(dpy, c->win, ShapeBounding, 0, 0, None,
                              ShapeSet);
        XReparentWindow(dpy, c->win, root, c->x, c->y);
        XMoveResizeWindow(dpy, c->win, c->x, c->y,
                          (unsigned)(c->w - c->decw + c->content_left +
                                     c->content_right),
                          (unsigned)(c->h - c->dech + c->content_top +
                                     c->content_bottom));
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
    ewmh_struts_recheck();   /* a panel leaving may free reserved edges */
}

/* ------------------------------------------------------------------ */
/* Focus / actions                                                      */
/* ------------------------------------------------------------------ */

/*
 * Keep the override-redirect panel above managed application frames.  The
 * XEmbed tray host (Applets/tray.c) shares the bar's strip but is its own
 * window, so it is raised right after the panel: raising the full-width
 * panel alone would leave the tray slots buried under it after the first
 * focus change.
 *
 * Chrome ordering rule: a client window may overlap the panel and the
 * dock — geometry is never clamped to the bar's rectangles — but the
 * bars are always z-above any window.  Raising a client (focus,
 * maximize, fullscreen, an application's own ConfigureRequest) must
 * not put it between the shell surfaces and the rest of the stack.
 * The XEmbed tray host (Applets/tray.c) shares the bar's strip but is
 * its own window, so it is raised right after the panel: raising the
 * full-width panel alone would leave the tray slots buried under it
 * after the first focus change.
 *
 * The guard is idempotent: when the chrome already sits above every
 * other root child (the common case — the restack callers fire on
 * every focus change) no X request is issued at all.  XRaiseWindow
 * on the panel alone would also raise it above the menus and popovers
 * spawned at its edge, so the raise (when needed) re-asserts the full
 * chrome order: panel, tray host, dock — the menus and popovers are
 * transient and keep their own position at the very top.
 */
static bool chrome_above_all(Window chrome[], int n)
{
    /* true when none of the root's mapped children above the chrome
     * stack's own members is a client window (i.e. chrome is on top) */
    Window rret, pret, *children = nullptr;
    unsigned nc = 0;
    if (!XQueryTree(dpy, root, &rret, &pret, &children, &nc))
        return true;                            /* unknowable: assume fine */
    bool ok = true;
    for (unsigned i = 0; i < nc && ok; i++) {
        bool own = false;                        /* part of the chrome set */
        for (int k = 0; k < n && !own; k++)
            if (children[i] == chrome[k] || children[i] == root)
                own = true;
        if (own)
            continue;                            /* chrome member: fine  */
        if (wm_find_frame(children[i]) || wm_find_client(children[i]))
            ok = false;                          /* a client above chrome */
    }
    XFree(children);
    return ok;
}

void wm_restack_panel(void)
{
    if (!g_panel_win && taskbar_window() == None)
        return;
    Window chrome[2];
    int n = 0;
    if (g_panel_win)
        chrome[n++] = g_panel_win;
    if (taskbar_window() != None)
        chrome[n++] = taskbar_window();
    if (chrome_above_all(chrome, n))
        return;                                  /* already on top: no-op */
    if (g_panel_win)
        XRaiseWindow(dpy, g_panel_win);
    tray_restack();
    /* the dock stays above client frames too: a tiled or maximized
     * window raised over it (bug [4]) must not bury the strip again */
    if (taskbar_window() != None)
        XRaiseWindow(dpy, taskbar_window());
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
 * which resets to root focus). The focused frame is raised to keep the
 * active window on top.
 */
static void client_click_grab(Client *c, bool grab)
{
    if (!c)
        return;
    if (!grab) {
        XUngrabButton(dpy, AnyButton, AnyModifier, c->win);
        return;
    }

    for (unsigned mods = 0; mods < (1u << 8); mods++) {
        if (mods & Mod4Mask)
            continue;
        XGrabButton(dpy, AnyButton, mods, c->win, False, ButtonPressMask,
                    GrabModeSync, GrabModeAsync, None, None);
    }
}

void wm_focus(Client *c)
{
    if (!c || c->ws != ws_current || c->hidden || c->minimized) {
        if (!c) {                             /* explicit root focus */
            client_click_grab(g_focused, true);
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
        wm_restack_panel();
        return;
    }
    if (old && old != c) {                    /* deactivate the old one */
        old->urgent = false;
        frame_draw(old);
        client_click_grab(old, true);
    }
    if (!s_replaying_click)
        client_click_grab(c, false);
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
    frame_iconify(c);                         /* unmap frame, keep child mapped */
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
    if (compositor_warp_active(c->frame)) {
        /* A MINIMIZE genie still funneling this window in: a second
         * minimize request (the dock button, Super+I, the titlebar
         * button) means the user changed their mind — cancel it and
         * keep the window on screen.  Nothing has been hidden yet,
         * so the cancel alone is a full undo.  A RESTORE genie is
         * just finishing; let it land. */
        if (compositor_warp_mode(c->frame) == WARP_MINIMIZE) {
            compositor_warp_cancel(c->frame);
            taskbar_update();         /* the button leaves its dim state */
        }
        return;
    }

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

    /* An application that remaps a window living on another desktop
     * wants it seen (EWMH activation): follow it there first, instead
     * of mapping the frame onto a desktop the user is not looking
     * at. */
    if (c->ws != ws_current)
        wm_switch_ws(c->ws, true);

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
    if (target < 0 || target >= ws_count)
        return;
    if (target != ws_current) {
        /* A minimized client is already out of sight (its frame is
         * unmapped and its child deliberately kept mapped): only its
         * hidden flag must flip — frame_hide() would also unmap the
         * child, which frame_iconify() avoided on purpose, and the
         * return pass would never bring a minimized client's flag
         * back, dropping it from the dock for good. */
        for (Client *c = g_clients; c; c = c->next)
            if (c->ws == ws_current && !c->hidden && !c->sticky) {
                compositor_warp_cancel(c->frame);   /* genies land now */
                if (c->minimized)
                    c->hidden = true;        /* left sight, still iconic */
                else
                    frame_hide(c);            /* old desktop leaves sight */
            }
        ws_current = target;
        for (Client *c = g_clients; c; c = c->next)
            if (c->ws == ws_current && c->hidden) {
                if (c->minimized)
                    c->hidden = false;   /* back here, still in the dock */
                else
                    frame_show(c);        /* new desktop comes back   */
            }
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
    ewmh_update_hidden_states();   /* HIDDEN: windows left the view */
    ipc_emit_workspace(ws_current);       /* Sec 9: subscribed bars */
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
    if (!c || target < 0 || target >= ws_count || target == c->ws)
        return;
    if (c->sticky)
        return;                     /* pinned everywhere: ws is meaningless */
    bool was_here = (c->ws == ws_current);
    bool was_iconic = c->minimized;          /* snapshot before the move */
    if (was_here && !c->hidden) {
        if (was_iconic)
            c->hidden = true;    /* already out of sight; flag it left */
        else
            frame_hide(c);                   /* leave the old desktop */
    }
    c->ws = target;
    ewmh_set_client_states(c);                /* _NET_WM_DESKTOP moved */
    if (target == ws_current) {
        if (c->minimized)
            c->hidden = false;   /* arrives iconified, dock-visible */
        else {
            frame_show(c);                    /* arrived here: visible  */
            wm_focus(c);
        }
        wm_arrange();
    } else if (was_here && !was_iconic) {  /* a visible window left us: refocus */
        Client *next = first_on_ws(ws_current);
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
        /* EWMH _NET_WM_FULLSCREEN_MONITORS: a client may pin its
         * fullscreen surface to the union of specific RandR outputs
         * (a video player spanning two monitors, or one monitor of a
         * mirrored pair).  ewmh_fullscreen_geometry() resolves the
         * request into a rectangle; a client that never sent the
         * message fullscreens over the whole screen, as before. */
        int fx = 0, fy = 0, fw = sw, fh = sh;
        ewmh_fullscreen_geometry(c, &fx, &fy, &fw, &fh);
        frame_set_geometry(c, fx, fy, fw, fh);
        XRaiseWindow(dpy, c->frame);          /* above everything */
        wm_restack_panel();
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
 * The frame fills the usable area below the panel and above any reserved
 * dock work area.
 * Geometry is saved on enter and restored on leave. EWMH exposes
 * maximize as VERT+HORZ together, so one toggle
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
        /* The frame fills the work area (below the panel, clear of
         * reserved dock and strut bands — ewmh_workarea combines the
         * shell's own chrome with external _NET_WM_STRUT reservations).
         * It may extend under the dock: the taskbar is z-above every
         * window (see wm_restack_panel and the compositor's
         * chrome-last paint order), so overlap is a visual layering
         * question, not a geometry one.  Only a dock that reserves
         * work area (the opt-in [taskbar] reserve_area config) keeps
         * windows clear of the strip. */
        int wx, wy, ww, wh;
        ewmh_workarea(&wx, &wy, &ww, &wh);
        frame_set_geometry(c, wx, wy, ww, wh);
        if (c->ws == ws_current && !c->hidden)
            XRaiseWindow(dpy, c->frame);      /* cover the tiled windows */
        wm_restack_panel();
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
 * wm_snap() — snap a window to half or a quarter of the work area
 * (section 7: window snapping).  <zone> is one of the SNAP_* edges
 * and corners below.  Snapping opts the window out of tiling (it
 * becomes floating, like a drag does) and out of maximize/fullscreen
 * first so the saved geometry survives.
 */
void wm_snap(Client *c, int zone)
{
    if (!c)
        return;
    if (c->fullscreen)
        wm_set_fullscreen(c, false);
    if (c->maximized)
        wm_set_maximized(c, false);
    c->floating = true;                       /* a snapped window floats */

    int outer_gap = cfg_int("tiling.outer_gap",
                            DEFAULT_CONFIG_TILING_OUTER_GAP, 0, 40);
    /* snap targets fill the strut-aware work area */
    int wx, wy, ww, wh;
    ewmh_workarea(&wx, &wy, &ww, &wh);
    const int ax = wx + outer_gap;
    const int ay = wy + outer_gap;
    const int aw = ww - 2 * outer_gap;
    const int ah = wh - 2 * outer_gap;
    if (aw < 60 || ah < 60)
        return;

    int x = ax, y = ay, w = aw / 2, h = ah / 2;
    switch (zone) {
    case SNAP_L:  h = ah;                 break;   /* left half     */
    case SNAP_R:  x += aw / 2; h = ah; w = aw - aw / 2; break;
    case SNAP_T:  w = aw; h = ah / 2;     break;   /* top half      */
    case SNAP_B:  y += ah / 2; w = aw; h = ah - ah / 2; break;
    case SNAP_TL: break;                           /* quarters      */
    case SNAP_TR: x += aw / 2; w = aw - aw / 2; break;
    case SNAP_BL: y += ah / 2; h = ah - ah / 2; break;
    case SNAP_BR: x += aw / 2; y += ah / 2;
                  w = aw - aw / 2; h = ah - ah / 2; break;
    default: return;
    }
    compositor_layout_transition_begin(c->frame);
    frame_set_geometry(c, x, y, w, h);
    compositor_layout_transition_end(c->frame, c->x, c->y, c->w, c->h);
    frame_draw(c);
}

/*
 * nudge() — move a floating window 24 px, the arrow-key fine adjust
 * (kept on Super+Alt+arrows now that Super+arrows snap).
 */
static void nudge(int dx, int dy)
{
    if (g_focused && g_focused->floating && !g_focused->hidden)
        frame_set_geometry(g_focused, g_focused->x + dx,
                           /* the panel rule clamps the top here too —
                            * frame_set_geometry applies it, but the y we
                            * pass must still be the requested one so the
                            * clamp sees the raw movement */
                           g_focused->y + dy,
                           g_focused->w, g_focused->h);
}

/*
 * wm_key() — one KeyPress reached the WM (root grab).  The keybind
 * table (wm_keybinds_init) maps the combo to a KeyAction; the switch
 * implements the action.  Bindings for workspaces beyond ws_count are
 * ignored here.  While alt-tab is armed, any other bound key commits
 * the cycle.
 */
static void wm_key(XKeyEvent *e)
{
    KeySym sym = XLookupKeysym(e, (e->state & ShiftMask) ? 1 : 0);
    KeyBind *b = find_bind(sym, e->state);
    if (!b)
        return;                                /* not one of ours */

    if (s_alttab_active && b->action != KA_ALTTAB && b->action != KA_ALTTAB_BACK)
        wm_alt_tab_commit();                  /* any other key finishes it */

    switch (b->action) {
    case KA_LAUNCHER:
        launcher_toggle();
        break;
    case KA_ALTTAB:
        wm_alt_tab_step(1);
        break;
    case KA_ALTTAB_BACK:
        wm_alt_tab_step(-1);
        break;
    case KA_CLOSE:
        if (g_focused) wm_close(g_focused);
        break;
    case KA_FULLSCREEN:
        if (g_focused) wm_set_fullscreen(g_focused, !g_focused->fullscreen);
        break;
    case KA_MAXIMIZE:
        if (g_focused) wm_set_maximized(g_focused, !g_focused->maximized);
        break;
    case KA_MINIMIZE:
        if (g_focused) {
            if (g_focused->minimized)
                wm_restore(g_focused);
            else
                wm_minimize(g_focused);
        }
        break;
    case KA_SETTINGS:
        settings_toggle();
        break;
    case KA_TILING:
        wm_toggle_tiling();
        break;
    case KA_FOCUS_NEXT:
        wm_cycle_focus(1);
        break;
    case KA_FOCUS_PREV:
        wm_cycle_focus(-1);
        break;
    case KA_RATIO_DOWN:
        ws_master_ratio[ws_current] =
            fmax(0.25, ws_master_ratio[ws_current] - 0.05);
        wm_arrange();
        break;
    case KA_RATIO_UP:
        ws_master_ratio[ws_current] =
            fmin(0.75, ws_master_ratio[ws_current] + 0.05);
        wm_arrange();
        break;
    case KA_SNAP_LEFT:  wm_snap(g_focused, SNAP_L); break;
    case KA_SNAP_RIGHT: wm_snap(g_focused, SNAP_R); break;
    case KA_SNAP_TOP:   wm_snap(g_focused, SNAP_T); break;
    case KA_SNAP_BOTTOM: wm_snap(g_focused, SNAP_B); break;
    case KA_SNAP_TL:    wm_snap(g_focused, SNAP_TL); break;
    case KA_SNAP_TR:    wm_snap(g_focused, SNAP_TR); break;
    case KA_SNAP_BL:    wm_snap(g_focused, SNAP_BL); break;
    case KA_SNAP_BR:    wm_snap(g_focused, SNAP_BR); break;
    case KA_NUDGE_LEFT:  nudge(-24, 0);  break;
    case KA_NUDGE_RIGHT: nudge(24, 0);   break;
    case KA_NUDGE_UP:    nudge(0, -24);  break;
    case KA_NUDGE_DOWN:  nudge(0, 24);   break;
    case KA_WS:
        if (b->arg < ws_count)
            wm_switch_ws(b->arg, true);
        break;
    case KA_SEND_WS:
        if (b->arg < ws_count && g_focused)
            wm_send_to_ws(g_focused, b->arg);
        break;
    case KA_LOCK:
        lock_screen_show();
        break;
    case KA_STICKY:
        if (g_focused)
            wm_set_sticky(g_focused, !g_focused->sticky);
        break;
    case KA_SHOW_DESKTOP:
        wm_show_desktop(!s_show_desktop);
        break;
    case KA_QUIT:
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
            /* the request may have raised this window above the shell
             * chrome — the chrome ordering rule says that can't stand */
            wm_restack_panel();
            break;
        }
        /* ours: the request came through the frame's SubstructureRedirect
         * (the client resizes itself — VS Code / Chromium / GTK all do).
         * The requested size is the client WINDOW: content plus its own
         * CSD insets; the frame wraps the content.  Grant size changes
         * unless a layout owns the geometry. */
        int l = 0, r = 0, t = 0, b = 0;
        frame_effective_extents(c, &l, &r, &t, &b);
        int nw = c->w, nh = c->h;
        if (ev->value_mask & CWWidth)
            nw = ev->width  - (l + r) + c->decw;
        if (ev->value_mask & CWHeight)
            nh = ev->height - (t + b) + c->dech;
        bool fixed = c->fullscreen || c->maximized || c->dock ||
                     (ws_tiling[c->ws] && !c->floating && !c->transient);
        if (!fixed) {
            /* The WM owns top-level placement. Applications may request
             * their size, but an X/Y request belongs to the frame, not to
             * the child client and must never shift content inside it. */
            frame_set_geometry(c, c->x, c->y, nw, nh);
            if (ev->value_mask & CWStackMode)
                wm_restack_panel();             /* an app restack request */
        } else {
            /* refused: ICCCM 4.1.6 — answer with the real geometry so the
             * client does not sit on a wrong idea of its own size */
            frame_send_configure(c);
        }
        break;
    }

    case CirculateNotify: {
        /* XRaiseWindow/XLowerWindow/XCirculate raise/lower events land
         * here: some other client (or a toolkit acting for one) has
         * been shuffled in the stack.  The chrome ordering rule — the
         * panel and the dock sit above any window — is re-asserted,
         * idempotently, whenever that happened. */
        wm_restack_panel();
        break;
    }

    case UnmapNotify: {
        /* WM-induced unmaps during hide/minimize keep the client managed.
         * A visible client's own unmap is a withdrawal. */
        if (e->xunmap.send_event)
            break;
        Client *c = wm_find_client(e->xunmap.window);
        if (c && c->reparent_unmap_serial &&
                e->xunmap.serial == c->reparent_unmap_serial) {
            /* an unmap XReparentWindow generated for a window that was
             * mapped at adoption time — not a withdrawal.  The request
             * produces one such event per channel (root substructure +
             * client structure), both with the reparent's serial. */
            break;
        }
        if (c && !c->hidden && !c->minimized) {
            wm_unmanage(c, false);
        }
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
        if (c && ev->parent != c->frame) {
            wm_unmanage(c, false);      /* someone took the client away */
        }
        break;
    }

    case EnterNotify: {
        XCrossingEvent *ev = &e->xcrossing;
        if (ev->mode != NotifyGrab && ev->mode != NotifyUngrab) {
            Client *frame = wm_find_frame(ev->window);
            if (frame)
                frame_pointer_hover(frame, ev->x, ev->y);
        }
        break;
    }

    case ButtonPress: {
        XButtonEvent *ev = &e->xbutton;
        /* UI surfaces (panel applets, popovers, taskbar buttons, the
         * launcher overlay, Settings rows) are routed by shell_dispatch()
         * in main.c before wm_dispatch() runs; what arrives here is
         * window management: Super+drag, frames, clients. */
        if (ev->window == root) {
            /* A Super+drag on decoration still follows the normal
             * frame rules.  Application content remains wholly owned
             * by the client, so selecting/dragging text cannot move it. */
            if (ev->state & Mod4Mask) {
                Client *c = wm_find_frame(ev->subwindow);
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
            s_replaying_click = true;
            wm_focus(c);
            s_replaying_click = false;
            XAllowEvents(dpy, ReplayPointer, ev->time);
            client_click_grab(c, false);
        }
        break;
    }

    case LeaveNotify: {
        /* the panel and the dock track their own hover state through
         * shell_dispatch() in main.c */
        Client *frame = wm_find_frame(e->xcrossing.window);
        if (frame)
            frame_pointer_hover(frame, -1, -1);
        break;
    }

    case MotionNotify: {
        /* panel / dock hover goes through shell_dispatch() in main.c */
        Client *frame = wm_find_frame(e->xmotion.window);
        if (frame)
            frame_pointer_hover(frame, e->xmotion.x, e->xmotion.y);
        frame_pointer_motion(&e->xmotion);     /* an active drag updates */
        break;
    }

    case ButtonRelease:
        /* the panel's press feedback ends via shell_dispatch() in
         * main.c; here only the frame drag needs finishing */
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
        else if (ev->atom == a_net_wm_window_opacity)
            apply_opacity(c);              /* transset-style tools changed it */
        else if (ev->atom == a_net_wm_strut ||
                 ev->atom == a_net_wm_strut_partial) {
            /* a dock just reserved (or freed) screen edges */
            ewmh_read_struts(c);
            ewmh_struts_recheck();
        }
        else if (ev->atom == a_gtk_frame_extents) {
            /* the CSD shadow margins changed (focus shadow, a maximized
             * GTK window dropping its shadow, ...).  The frame keeps the
             * CONTENT area; only the client window is re-fit into it. */
            int ol = c->content_left, or_ = c->content_right;
            int ot = c->content_top,  ob  = c->content_bottom;
            bool was = c->extents_valid;
            client_read_content_extents(c);
            if (c->extents_valid != was ||
                    ol != c->content_left || or_ != c->content_right ||
                    ot != c->content_top  || ob  != c->content_bottom) {
                frame_sync_client(c);
                frame_draw(c);
                frame_send_configure(c);
                ewmh_set_frame_extents(c);
            }
        }
        else if (ev->atom == XA_WM_NORMAL_HINTS) {
            /* grid hints changed: re-read and re-apply them */
            client_read_size_hints(c);
        }
        else if (ev->atom == XA_WM_HINTS) { /* urgency flag changed */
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
        /* shell surfaces (panel, popovers, taskbar, launcher, Settings,
         * OSD bubbles) repaint through shell_dispatch() in main.c; here
         * only a damaged frame decoration needs redrawing */
        Client *fc = wm_find_frame(e->xexpose.window);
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
            break;
        }
        Client *c = wm_find_client(e->xconfigure.window);
        if (c) {
            if (e->xconfigure.send_event)
                break;            /* our own synthetic echo (ICCCM 4.1.5) */
            /* the geometry the client window is expected to have inside
             * the frame: interior + its own effective CSD insets */
            int l, r, t, b;
            frame_effective_extents(c, &l, &r, &t, &b);
            int x = c->fullscreen ? 0 : c->offx - l;
            int y = c->fullscreen ? 0 : c->offy - t;
            int width = c->w - (c->fullscreen ? 0 : c->decw) + l + r;
            int height = c->h - (c->fullscreen ? 0 : c->dech) + t + b;
            if (e->xconfigure.x != x || e->xconfigure.y != y ||
                    e->xconfigure.width != width ||
                    e->xconfigure.height != height)
                frame_sync_client(c);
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
