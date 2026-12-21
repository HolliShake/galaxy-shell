/*
 * wm.c — GalaxyShell window management core (Window/).
 *
 * The Wayland port of the X11 WM: the same manage / focus / tiling /
 * workspaces / alt-tab / rules / shortcuts machinery, but the
 * "windows" are xdg_toplevels and XWayland surfaces the compositor
 * side (Backend/wlr_clients.c) hands over, and every geometry /
 * focus / close operation goes through the GalaxyClientGal seam
 * (Include/galaxy/wayland_internal.h) instead of X requests.
 *
 * What survived the port unchanged, line for line where possible:
 * the MRU client list, the workspace model, the master/stack tiling
 * driver, the alt-tab cycle, the snap zones, the [keys] binding table
 * and the show-desktop / sticky modes.
 */
#include "galaxy/galaxy.h"
#include "galaxy/wayland_internal.h"

#include <xkbcommon/xkbcommon.h>

#include <ctype.h>

/* ------------------------------------------------------------------ */
/* Client list                                                         */
/* ------------------------------------------------------------------ */

static int s_wm_started;
static bool s_show_desktop;

Client *wm_find_client(GWindow win)
{
    if (!win)
        return nullptr;
    for (Client *c = g_clients; c; c = c->next)
        if (c->win == win)
            return c;
    return nullptr;
}

Client *wm_find_frame(GWindow frame)
{
    if (!frame)
        return nullptr;
    for (Client *c = g_clients; c; c = c->next)
        if (c->frame == frame)
            return c;
    return nullptr;
}

Client *wm_find_toplevel(enum GalaxyClientKind kind, void *surface)
{
    for (Client *c = g_clients; c; c = c->next) {
        if (!c->gal)
            continue;
        if (c->gal->kind == kind &&
                ((kind == GALAXY_CLIENT_XDG && (void *)c->gal->xdg == surface) ||
                 (kind == GALAXY_CLIENT_XWAYLAND &&
                  (void *)c->gal->xwayland == surface)))
            return c;
    }
    return nullptr;
}

static void client_link(Client *c)
{
    c->prev = nullptr;
    c->next = g_clients;
    if (g_clients)
        g_clients->prev = c;
    g_clients = c;
}

static void client_unlink(Client *c)
{
    if (c->prev)
        c->prev->next = c->next;
    else
        g_clients = c->next;
    if (c->next)
        c->next->prev = c->prev;
    c->next = c->prev = nullptr;
}

static void client_move_head(Client *c)
{
    if (g_clients == c)
        return;
    client_unlink(c);
    client_link(c);
}

/* The first interactable client of workspace <ws> (MRU order). */
static Client *first_on_ws(int ws)
{
    for (Client *c = g_clients; c; c = c->next)
        if (c->ws == ws && !c->hidden && !c->minimized)
            return c;
    return nullptr;
}

/* ------------------------------------------------------------------ */
/* Show desktop / sticky                                               */
/* ------------------------------------------------------------------ */

void wm_show_desktop(bool on)
{
    if (on == s_show_desktop)
        return;
    s_show_desktop = on;
    for (Client *c = g_clients; c; c = c->next) {
        if (c->ws != ws_current || c->hidden || c->minimized || c->dock)
            continue;
        if (on) {
            c->shades = true;
            frame_hide(c);
        } else if (c->shades) {
            c->shades = false;
            frame_show(c);
        }
    }
    panel_update();
    taskbar_update();
    if (!on)
        wm_arrange();
}

bool wm_showing_desktop(void)
{
    return s_show_desktop;
}

void wm_set_sticky(Client *c, bool on)
{
    if (!c || c->sticky == on)
        return;
    c->sticky = on;
    if (on) {
        c->hidden = false;
        if (c->ws != ws_current) {
            c->ws = ws_current;
            frame_show(c);
        }
        wm_arrange();
    } else if (c->ws != ws_current) {
        frame_hide(c);
        if (g_focused == c) {
            g_focused = nullptr;
            wm_refocus_keyboard();
        }
    }
    panel_update();
    taskbar_update();
}

/* ------------------------------------------------------------------ */
/* Key bindings (the [keys] table)                                    */
/* ------------------------------------------------------------------ */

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
    unsigned   mods;                         /* GMOD_* mask             */
    uint32_t   sym;
    KeyAction  action;
    int        arg;
} KeyBind;

#define MAX_BINDS 64
static KeyBind s_binds[MAX_BINDS];
static int     s_nbinds;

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
    { "fullscreen",     KA_FULLSCREEN,   0, "super+f" },
    { "maximize",       KA_MAXIMIZE,    0, "super+m" },
    { "minimize",       KA_MINIMIZE,    0, "super+i" },
    { "settings",       KA_SETTINGS,    0, "super+s" },
    { "tiling",         KA_TILING,      0, "super+t" },
    { "next",           KA_FOCUS_NEXT,   0, "super+j" },
    { "prev",           KA_FOCUS_PREV,   0, "super+k" },
    { "ratio_down",     KA_RATIO_DOWN,   0, "super+h" },
    { "ratio_up",       KA_RATIO_UP,     0, "super+l" },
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

/* keysym_from_name() — the xkbcommon port of XStringToKeysym with the
 * same case tolerance (users write "left", the canonical name is
 * "Left"). */
static uint32_t keysym_from_name(const char *name)
{
    xkb_keysym_t sym = xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS);
    if (sym != XKB_KEY_NoSymbol)
        return (uint32_t)sym;
    char buf[64];
    snprintf(buf, sizeof buf, "%s", name);
    if (buf[0]) {
        buf[0] = (char)toupper((unsigned char)buf[0]);
        sym = xkb_keysym_from_name(buf, XKB_KEYSYM_NO_FLAGS);
        if (sym != XKB_KEY_NoSymbol)
            return (uint32_t)sym;
        for (char *p = buf; *p; p++)
            *p = (char)toupper((unsigned char)*p);
        sym = xkb_keysym_from_name(buf, XKB_KEYSYM_NO_FLAGS);
        if (sym != XKB_KEY_NoSymbol)
            return (uint32_t)sym;
        for (char *p = buf; *p; p++)
            *p = (char)tolower((unsigned char)*p);
        sym = xkb_keysym_from_name(buf, XKB_KEYSYM_NO_FLAGS);
    }
    return (uint32_t)sym;
}

static bool parse_combo(const char *combo, unsigned *mods, uint32_t *sym)
{
    *mods = 0;
    *sym = 0;
    if (!combo || !*combo)
        return false;
    char buf[96];
    snprintf(buf, sizeof buf, "%s", combo);
    unsigned m = 0;
    uint32_t k = 0;
    bool any = false;
    char *save = nullptr;
    for (char *tok = strtok_r(buf, "+", &save); tok;
            tok = strtok_r(nullptr, "+", &save)) {
        any = true;
        if (strcasecmp(tok, "super") == 0)          m |= GMOD_SUPER;
        else if (strcasecmp(tok, "ctrl") == 0)      m |= GMOD_CONTROL;
        else if (strcasecmp(tok, "control") == 0)    m |= GMOD_CONTROL;
        else if (strcasecmp(tok, "alt") == 0)        m |= GMOD_ALT;
        else if (strcasecmp(tok, "shift") == 0)      m |= GMOD_SHIFT;
        else k = keysym_from_name(tok);       /* the key (last one wins) */
    }
    if (!any || !k)
        return false;
    *mods = m;
    *sym = k;
    return true;
}

/* The lock bits every binding ignores (the X11 grab registered each
 * of the 8 lock combinations; matching here just strips them). */
#define WM_LOCK_MASKS GMOD_LOCK

static KeyBind *find_bind(uint32_t sym, unsigned state)
{
    unsigned mods = state & ~WM_LOCK_MASKS;
    uint32_t lower = (uint32_t)xkb_keysym_to_lower((xkb_keysym_t)sym);
    for (int i = 0; i < s_nbinds; i++) {
        if (s_binds[i].sym == sym || (lower && s_binds[i].sym == lower))
            if (s_binds[i].mods == mods)
                return &s_binds[i];
    }
    return nullptr;
}

static void wm_keybinds_init(void)
{
    char key[32];
    for (size_t i = 0; i < sizeof s_key_defaults / sizeof s_key_defaults[0]
                 && s_nbinds < MAX_BINDS; i++) {
        snprintf(key, sizeof key, "keys.%s", s_key_defaults[i].name);
        const char *combo = cfg_str(key, s_key_defaults[i].combo);
        unsigned mods = 0;
        uint32_t sym = 0;
        if (!combo || !*combo)
            continue;                          /* disabled: set to ""     */
        if (!parse_combo(combo, &mods, &sym) || !sym) {
            fprintf(stderr, GALAXY_NAME ": ignoring bad keybinding "
                    "'%s = %s'\n", s_key_defaults[i].name, combo);
            continue;
        }
        if (!backend->grab_key(mods, sym))
            continue;
        s_binds[s_nbinds++] = (KeyBind){
            .mods = mods, .sym = sym,
            .action = s_key_defaults[i].action, .arg = s_key_defaults[i].arg,
        };
    }
}

/*
 * wm_init() — the key bindings and the Super gesture grabs.  On
 * Wayland the compositor already owns the seat: there is no WM role
 * to claim and nothing to adopt (toplevels arrive as they map).
 */
void wm_init(void)
{
    if (s_wm_started)
        return;
    s_wm_started = 1;

    wm_keybinds_init();

    /* Super+drag decoration: clients keep all input over their content. */
    for (int button = 1; button <= 3; button++) {
        if (button != 1 && button != 3)      /* only buttons 1 and 3 */
            continue;
        backend->grab_button(button, GMOD_SUPER);
    }
}

/* ------------------------------------------------------------------ */
/* Manage / unmanage                                                   */
/* ------------------------------------------------------------------ */

static void client_name(Client *c)
{
    const char *title = galaxy_client_title(c->gal);
    snprintf(c->name, sizeof c->name, "%s",
             (title && *title) ? title : "Stardust");
    galaxy_toplevel_export_sync(c);   /* title moved: bars follow  */
}

/* Per-client unique handle. */
static GWindow s_next_client_handle = 0x100;

void wm_manage_toplevel(enum GalaxyClientKind kind, void *surface)
{
    Client *existing = wm_find_toplevel(kind, surface);
    if (existing) {
        /* remapped after a hide: bring it back */
        if (existing->hidden) {
            frame_show(existing);
            wm_focus(existing);
        }
        return;
    }

    Client *c = xmalloc(sizeof *c);
    memset(c, 0, sizeof *c);                 /* zero = every flag false */
    c->win = ++s_next_client_handle;
    c->gal = xmalloc(sizeof *c->gal);
    memset(c->gal, 0, sizeof *c->gal);
    c->gal->kind = kind;
    c->gal->xdg = kind == GALAXY_CLIENT_XDG ? surface : nullptr;
    c->gal->xwayland = kind == GALAXY_CLIENT_XWAYLAND ? surface : nullptr;
    c->ws = ws_current;                       /* born on the visible desktop */

    c->dock = galaxy_client_is_dock(c->gal);
    c->skip_taskbar = c->dock;
    c->transient = galaxy_client_transient_for(c->gal, nullptr) != 0;
    c->floating = c->transient || c->dock || !ws_tiling[ws_current];
    client_name(c);

    /* ICCCM size hints (XWayland clients keep theirs) */
    galaxy_client_size_hints(c->gal, &c->min_w, &c->min_h, &c->max_w,
                             &c->max_h, &c->base_w, &c->base_h,
                             &c->inc_w, &c->inc_h);

    frame_create(c);                          /* decoration + scene tree */
    wm_apply_rules(c);                        /* [rules], by app_id/class */
    client_link(c);                           /* MRU head (it's focused) */

    frame_show(c);
    if (c->ws != ws_current && !c->sticky) {
        /* a rule placed the window on another workspace */
        frame_hide(c);
    }

    galaxy_toplevel_export_attach(c);
    wm_focus(c);                             /* focus first, so a tiled  */
    if (ws_tiling[c->ws] && !c->floating)    /* layout makes it master   */
        wm_arrange();
    taskbar_update();                        /* a new button joins the bar */
    panel_update();
}

/* Alt-Tab state (shared with the Alt-Tab section below). */
static Client *s_alttab_c;
static int s_alttab_idx;
static int s_alttab_active;

void wm_unmanage_toplevel(enum GalaxyClientKind kind, void *surface)
{
    Client *c = wm_find_toplevel(kind, surface);
    if (c)
        wm_unmanage(c, true);
}

void wm_unmanage(Client *c, bool destroyed)
{
    if (!c)
        return;
    frame_cancel_drag(c);
    galaxy_toplevel_export_detach(c);
    if (g_focused == c)
        g_focused = nullptr;
    client_unlink(c);
    if (s_alttab_c == c) {
        s_alttab_c = nullptr;
        if (s_alttab_active)
            osd_alt_tab_clear();
    }

    /* a fading ghost keeps the window on screen a moment longer */
    if (destroyed)
        compositor_fade_out(c->frame);
    compositor_warp_cancel(c->frame);
    taskbar_icon_free(c);                     /* its cached icon too */

    frame_destroy(c);                         /* the decoration canvas */

    if (c->gal) {
        free(c->gal);
        c->gal = nullptr;
    }
    free(c);

    /* refocus the survivor on this workspace */
    Client *next = first_on_ws(ws_current);
    if (next)
        wm_focus(next);
    else
        wm_refocus_keyboard();
    panel_update();                           /* bar content changed        */
    taskbar_update();                         /* a button left the bar */
    wm_arrange();                             /* fill the gap in the tile */
}

/* ------------------------------------------------------------------ */
/* Focus                                                               */
/* ------------------------------------------------------------------ */

/* Raise the shell chrome above every client — on the scene this is the
 * layer order (wallpaper, clients, shell), a structural no-op that
 * only exists so callers from the X11 world keep working. */
void wm_restack_panel(void)
{
    /* the shell layer is always above the client layer: nothing to do */
}

void wm_focus(Client *c)
{
    if (!c || c->ws != ws_current || c->hidden || c->minimized) {
        if (!c) {                             /* explicit root focus */
            g_focused = nullptr;
            galaxy_seat_focus_clear();
            panel_update();
        }
        return;
    }

    Client *old = g_focused;
    if (old == c) {
        if (c->urgent) {
            c->urgent = false;
            frame_draw(c);
        }
        galaxy_client_set_activated(c->gal, true);
        galaxy_seat_focus_client(c->gal);
        return;
    }
    if (old) {                                /* deactivate the old one */
        old->urgent = false;
        galaxy_client_set_activated(old->gal, false);
        frame_draw(old);
    }
    client_move_head(c);                      /* MRU: focus = head */
    g_focused = c;

    galaxy_toplevel_export_sync(c);
    galaxy_client_set_activated(c->gal, true);
    galaxy_seat_focus_client(c->gal);
    frame_draw(c);                            /* repaint in active colors */
    panel_update();                           /* the bar follows the focus  */
    taskbar_update();                         /* the active button moved */
}

void wm_activate(Client *c)
{
    /* EWMH _NET_ACTIVE_WINDOW: an app on another workspace wants to
     * be seen — follow it there first. */
    if (!c)
        return;
    if (c->ws != ws_current) {
        wm_switch_ws(c->ws, true);
        return;
    }
    if (c->minimized)
        wm_restore(c);
    wm_focus(c);
}

void wm_refocus_keyboard(void)
{
    if (g_focused && g_focused->gal)
        galaxy_seat_focus_client(g_focused->gal);
    else
        galaxy_seat_focus_clear();
}

void wm_reassert_keyboard_focus(void)
{
    wm_refocus_keyboard();
}

/* A press on application content: click-to-focus. */
void wm_focus_content(Client *c)
{
    if (c)
        wm_focus(c);
}

/* ------------------------------------------------------------------ */
/* Minimize / restore                                                  */
/* ------------------------------------------------------------------ */

static void wm_minimize_finish(Client *c)
{
    c->minimized = true;
    frame_iconify(c);                         /* hide the frame tree */
    galaxy_client_set_minimized(c->gal, true);

    Client *next = first_on_ws(ws_current);   /* focus falls to a survivor */
    if (next)
        wm_focus(next);
    else
        wm_refocus_keyboard();
    wm_arrange();                             /* the tile has a hole now */
    panel_update();
    taskbar_update();
}

void wm_minimize(Client *c)
{
    if (!c || c->hidden || c->minimized || c->dock || c->fullscreen)
        return;
    if (compositor_warp_active(c->frame)) {
        if (compositor_warp_mode(c->frame) == WARP_MINIMIZE) {
            compositor_warp_cancel(c->frame);
            taskbar_update();
        }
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

void wm_on_warp_done(GWindow frame)
{
    Client *c = wm_find_frame(frame);
    if (c)
        wm_minimize_finish(c);
}

void wm_restore(Client *c)
{
    if (!c || !c->minimized)
        return;
    if (compositor_warp_active(c->frame))
        return;                               /* already mid-genie */

    if (c->ws != ws_current)
        wm_switch_ws(c->ws, true);

    c->minimized = false;
    frame_show(c);
    galaxy_client_set_minimized(c->gal, false);
    galaxy_toplevel_export_sync(c);

    /* the genie pulls back out of the button */
    int tx = sw / 2, ty = sh - taskbar_height() / 2;
    int bx, by, bw, bh;
    if (taskbar_button_rect(c->frame, &bx, &by, &bw, &bh)) {
        tx = bx + bw / 2;
        ty = by + bh / 2;
    }
    compositor_warp_start(c->frame, WARP_RESTORE,
                          c->x, c->y, c->w, c->h, tx, ty);

    wm_focus(c);
    wm_arrange();
    panel_update();
    taskbar_update();
}

void wm_close(Client *c)
{
    if (!c)
        return;
    galaxy_client_close(c->gal);              /* xdg close / WM_DELETE */
}

/* ------------------------------------------------------------------ */
/* Workspaces                                                          */
/* ------------------------------------------------------------------ */

void wm_switch_ws(int target, bool show_osd)
{
    if (target < 0 || target >= ws_count)
        return;
    if (target != ws_current) {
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
    else
        wm_refocus_keyboard();
    ipc_emit_workspace(ws_current);       /* Sec 9: subscribed bars */
    workspace_proto_publish();      /* ext-workspace-v1 clients too */
    panel_update();                           /* pills: the active one moved */
    taskbar_update();                         /* buttons: new desktop's set */
    if (show_osd)
        osd_desktop(target);
    wm_arrange();
}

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
        else
            wm_refocus_keyboard();
        wm_arrange();
    }
    panel_update();
    taskbar_update();                 /* its button left / joined this bar */
}

/* ------------------------------------------------------------------ */
/* Fullscreen / maximized / tiling                                     */
/* ------------------------------------------------------------------ */

void wm_fullscreen_geometry(Client *c, int *x, int *y, int *w, int *h)
{
    /* fullscreen stays on the output the WINDOW is on: the mouse can
     * wander mid-request without dragging the geometry to another
     * head (the fullscreen twin of the tiling fix below). */
    if (c && (c->w > 0 || c->h > 0))
        galaxy_output_box_at(c->x + c->w / 2, c->y + c->h / 2,
                             x, y, w, h);
    else
        galaxy_output_primary_box(x, y, w, h);
}

void wm_set_fullscreen(Client *c, bool on)
{
    if (!c || on == c->fullscreen)
        return;
    if (on) {
        c->save_x = c->x; c->save_y = c->y;   /* remember where we were */
        c->save_w = c->w; c->save_h = c->h;
        c->fullscreen = true;
        galaxy_client_set_fullscreen(c->gal, true);
        int fx = 0, fy = 0, fw = sw, fh = sh;
        wm_fullscreen_geometry(c, &fx, &fy, &fw, &fh);
        frame_set_geometry(c, fx, fy, fw, fh);
    } else {
        c->fullscreen = false;
        galaxy_client_set_fullscreen(c->gal, false);
        frame_set_geometry(c, c->save_x, c->save_y, c->save_w, c->save_h);
    }
    frame_draw(c);
    wm_arrange();
    panel_update();
}

/*
 * wm_output_box() — the output box the WM's geometry decisions should
 * anchor to.  STABILITY RULE: when a focused window exists, its own
 * center picks the output (the monitor the window is already on); only
 * with no window under consideration does the pointer's output (the
 * active output, first head as fallback) decide.  Keying the workarea
 * on the POINTER made every wm_arrange() re-flow the whole tile
 * whenever the mouse crossed between monitors — the "tiling is not
 * stable" report: windows jumped heads, sizes churned on every mouse
 * move.  With the window-anchored box, moving the mouse changes
 * NOTHING in the layout.
 */
static void wm_output_box(int *x, int *y, int *w, int *h, const Client *c)
{
    if (c && c->w > 0) {
        galaxy_output_box_at(c->x + c->w / 2, c->y + c->h / 2,
                             x, y, w, h);
        return;
    }
    galaxy_output_primary_box(x, y, w, h);
}

void wm_workarea(int *x, int *y, int *w, int *h)
{
    /* the usable work area: below the panel, clear of the reserved
     * dock band ([taskbar] reserve_area) — the EWMH workarea port,
     * PER OUTPUT: the focused window's output (see wm_output_box),
     * not the layout union and not the pointer's output. */
    int ox, oy, ow, oh;
    wm_output_box(&ox, &oy, &ow, &oh, g_focused);
    int width = ow, height = oh - panel_height();
    int reserve = cfg_bool("taskbar.reserve_area", false)
        ? taskbar_workarea_height() : 0;
    height -= reserve;
    if (height < 100)
        height = oh - panel_height();
    if (x) *x = ox;
    if (y) *y = oy + panel_height();
    if (w) *w = width;
    if (h) *h = height;
}

void wm_set_maximized(Client *c, bool on)
{
    if (!c || on == c->maximized)
        return;
    if (on) {
        c->save_x = c->x; c->save_y = c->y;
        c->save_w = c->w; c->save_h = c->h;
        c->maximized = true;
        galaxy_client_set_maximized(c->gal, true);
        /* maximize on the OUTPUT THE WINDOW IS ON (wm_output_box),
         * not across the whole layout union and not wherever the
         * pointer happens to sit */
        int ox, oy, ow, oh;
        wm_output_box(&ox, &oy, &ow, &oh, c);
        int height = oh - panel_height();
        int reserve = cfg_bool("taskbar.reserve_area", false)
            ? taskbar_workarea_height() : 0;
        height -= reserve;
        if (height < 100)
            height = oh - panel_height();
        frame_set_geometry(c, ox, oy + panel_height(), ow, height);
    } else {
        c->maximized = false;
        galaxy_client_set_maximized(c->gal, false);
        frame_set_geometry(c, c->save_x, c->save_y, c->save_w, c->save_h);
    }
    frame_draw(c);
    wm_arrange();
    panel_update();
}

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

void wm_update_title(Client *c)
{
    if (!c)
        return;
    client_name(c);
    frame_draw(c);
    panel_update();
    taskbar_update();                    /* the button label follows */
}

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

void wm_quit_graceful(void)
{
    g_running = false;
}

/* ------------------------------------------------------------------ */
/* Alt-Tab  (state statics are declared near the top of this file)    */
/* ------------------------------------------------------------------ */


bool wm_alt_tab_active(void)
{
    return s_alttab_active;
}

static int collect_ws_clients(Client **list, int max)
{
    int n = 0;
    for (Client *c = g_clients; c && n < max; c = c->next)
        if (c->ws == ws_current && !c->hidden && !c->minimized)
            list[n++] = c;                    /* interactable windows only */
    return n;
}

void wm_alt_tab_step(int dir)
{
    Client *list[128];
    int n = collect_ws_clients(list, 128);
    if (!n)
        return;
    if (!s_alttab_active) {
        s_alttab_active = 1;
        /* the compositor-side keyboard grab: every key until release */
        backend->grab_keyboard();
        s_alttab_idx = (n > 1) ? (dir > 0 ? 1 : n - 1) : 0;
    } else {
        s_alttab_idx = ((s_alttab_idx + dir) % n + n) % n;   /* step + wrap */
    }
    s_alttab_c = list[s_alttab_idx];
    osd_alt_tab(s_alttab_c->name, s_alttab_idx + 1, n);
}

void wm_alt_tab_commit(void)
{
    if (!s_alttab_active)
        return;
    s_alttab_active = 0;
    backend->ungrab_keyboard();
    osd_alt_tab_clear();
    if (s_alttab_c && s_alttab_c->ws == ws_current && !s_alttab_c->hidden)
        wm_focus(s_alttab_c);
    s_alttab_c = nullptr;
}

void wm_alt_tab_abort(void)
{
    if (!s_alttab_active)
        return;
    s_alttab_active = 0;
    backend->ungrab_keyboard();
    osd_alt_tab_clear();
    s_alttab_c = nullptr;
}

/* ------------------------------------------------------------------ */
/* Snapping / keyboard actions                                        */
/* ------------------------------------------------------------------ */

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
    int wx, wy, ww, wh;
    wm_output_box(&wx, &wy, &ww, &wh, c);   /* the window's own output */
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

static void nudge(int dx, int dy)
{
    if (g_focused && g_focused->floating && !g_focused->hidden)
        frame_set_geometry(g_focused, g_focused->x + dx,
                           g_focused->y + dy,
                           g_focused->w, g_focused->h);
}

/* wm_key_event() — one key press reached the WM (a binding matched or
 * a keyboard grab is active).  While alt-tab is armed, any other bound
 * key commits the cycle. */
void wm_key_event(const GalaxyKeyEvent *e)
{
    KeyBind *b = find_bind(e->keysym, e->modifiers);
    if (!b)
        return;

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

void wm_key_release_event(const GalaxyKeyEvent *e)
{
    if (!s_alttab_active)
        return;
    if (e->keysym == 0xffeb || e->keysym == 0xffec)   /* Super_L / Super_R */
        wm_alt_tab_commit();
}

/* ------------------------------------------------------------------ */
/* Pointer seams (backend_wayland.c calls these)                       */
/* ------------------------------------------------------------------ */

void wm_pointer_hover_frame(Client *c, int x, int y)
{
    frame_pointer_hover(c, x, y);
}

void wm_pointer_hover_client(Client *c, int root_x, int root_y)
{
    (void)c; (void)root_x; (void)root_y;
}

bool wm_super_drag(Client *c, unsigned button, int root_x, int root_y)
{
    if (!c)
        return false;
    frame_begin_super_drag(c, button, root_x, root_y);
    return true;
}

void wm_frame_button(Client *c, unsigned button, unsigned mods,
                     int local_x, int local_y, int root_x, int root_y)
{
    if (!c)
        return;
    frame_pointer_press(c, button, mods, local_x, local_y, root_x, root_y);
}

void wm_frame_release(Client *c)
{
    frame_pointer_release();
}

void wm_pointer_drag_motion(int root_x, int root_y)
{
    frame_pointer_motion(root_x, root_y);
}

void wm_pointer_drag_release(unsigned button)
{
    (void)button;
    frame_pointer_release();
}

/* Client-requested interactive move / resize (xdg toplevel requests
 * and XWayland _NET_WM_MOVERESIZE).  <edges> is the EDGE_T/B/L/R
 * bitmask (identical to the xdg resize-edge values); <direction> is
 * the EWMH _NET_WM_MOVERESIZE direction code. */
void wm_interactive_move(Client *c)
{
    if (!c)
        return;
    int px, py;
    galaxy_pointer_position(&px, &py);
    frame_begin_external_drag(c, 8, px, py);
}

void wm_interactive_resize(Client *c, int edges)
{
    if (!c)
        return;
    int px, py;
    galaxy_pointer_position(&px, &py);
    frame_begin_edge_drag(c, edges, px, py);
}

void wm_interactive_resize_dir(Client *c, int direction)
{
    if (!c)
        return;
    int px, py;
    galaxy_pointer_position(&px, &py);
    frame_begin_external_drag(c, direction, px, py);
}
