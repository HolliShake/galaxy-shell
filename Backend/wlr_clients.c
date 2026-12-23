/*
 * wlr_clients.c — the xdg-shell and XWayland toplevel glue
 * (Backend/).
 *
 * This is the "client windows" half of the wlroots backend: it watches
 * every xdg_toplevel and wlr_xwayland_surface, forwards lifecycle
 * events into the WM core (Window/wm.c manages Clients — the same
 * manage / unmanage / title / maximize / fullscreen / close flow the
 * X11 MapRequest / PropertyNotify / ClientMessage path drove), and
 * implements the GalaxyClientGal helpers the WM and frames.c use to
 * configure, focus, close and identify toplevels.
 *
 * Scene placement: every managed toplevel gets one tree in the client
 * layer — frames.c paints the Material decoration canvas at its base
 * and the client's own surface tree sits inside it (galaxy_client_
 * attach_content).  The content nodes are tagged CLIENT_CONTENT and
 * the frame canvas node CLIENT_DECO so backend_wayland.c's input
 * router can tell a press on a title bar from a press on application
 * content.
 */
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include "galaxy/galaxy.h"
#include "galaxy/wayland_internal.h"

#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/xwayland/xwayland.h>
#include <xkbcommon/xkbcommon.h>

#include <cairo/cairo.h>
#include <drm_fourcc.h>
#include <stdlib.h>
#include <string.h>

/* The renderer (for icon/preview readbacks) is provided by the
 * backend at boot. */
struct wlr_renderer *galaxy_backend_renderer(void);
struct wlr_scene_tree *galaxy_clients_tree(void);

/* ================================================================== */
/* Per-toplevel watchers                                              */
/* ================================================================== */

typedef struct ClientWatcher {
    enum GalaxyClientKind kind;
    void *surface;                 /* wlr_xdg_toplevel* or
                                       wlr_xwayland_surface*           */
    struct wl_listener destroy;
    struct wl_listener set_title;
    struct wl_listener set_app_id;  /* xdg app_id / xwayland class     */
    struct wl_listener set_parent;
    struct wl_listener request_minimize;
    struct wl_listener request_maximize;
    struct wl_listener request_fullscreen;
    struct wl_listener request_move;
    struct wl_listener request_resize;
    struct wl_listener request_activate; /* xwayland                  */
    /* the wlr_surface's own map/unmap (both kinds share it)          */
    struct wl_listener surface_map;
    struct wl_listener surface_unmap;
    struct wl_listener associate;  /* xwayland surface pairing         */
    struct wl_listener dissociate;
    struct wl_list link;
} ClientWatcher;

static struct wl_list s_watchers;

/* The tray host: an XWayland window this shell owns (Applets/tray.c
 * creates it on the X side); its composited surface is placed over the
 * strip the tray module paints on its own scene canvas, and it never
 * becomes a managed client. */
typedef struct TrayHostNode {
    struct wlr_xwayland_surface *xs;
    struct wlr_scene_tree *tree;
    struct wl_listener associate;
    struct wl_listener dissociate;
    struct wl_listener destroy;
    struct wl_listener request_configure;
    int x, y, width, height;
} TrayHostNode;

static TrayHostNode *s_tray_host;

static void tray_host_destroy_notify(struct wl_listener *l, void *data);

static void tray_host_attach(TrayHostNode *node)
{
    struct wlr_xwayland_surface *xs = node->xs;
    if (!xs->surface)
        return;
    if (!node->tree) {
        node->tree = wlr_scene_subsurface_tree_create(galaxy_shell_tree(),
                                                      xs->surface);
        if (node->tree) {
            /* input passes straight through to the X window (the
             * plugs); the shell never treats it as a client */
            galaxy_node_tag(&node->tree->node,
                            GALAXY_NODE_CLIENT_CONTENT, nullptr);
            wlr_scene_node_set_position(&node->tree->node,
                                        node->x, node->y);
        }
    }
    wlr_xwayland_surface_configure(xs, (int16_t)node->x, (int16_t)node->y,
                                   (uint16_t)node->width,
                                   (uint16_t)node->height);
}

static void tray_host_associate_notify(struct wl_listener *l, void *data)
{
    (void)data;
    TrayHostNode *node = wl_container_of(l, node, associate);
    tray_host_attach(node);
}

static void tray_host_dissociate_notify(struct wl_listener *l, void *data)
{
    (void)data;
    TrayHostNode *node = wl_container_of(l, node, dissociate);
    if (node->tree) {
        wlr_scene_node_destroy(&node->tree->node);
        node->tree = nullptr;
    }
}

static void tray_host_configure_notify(struct wl_listener *l, void *data)
{
    (void)data;
    TrayHostNode *node = wl_container_of(l, node, request_configure);
    tray_host_attach(node);
}

static void tray_host_destroy_notify(struct wl_listener *l, void *data)
{
    (void)data;
    TrayHostNode *node = wl_container_of(l, node, destroy);
    if (node->tree)
        wlr_scene_node_destroy(&node->tree->node);
    wl_list_remove(&node->associate.link);
    wl_list_remove(&node->dissociate.link);
    wl_list_remove(&node->destroy.link);
    wl_list_remove(&node->request_configure.link);
    free(node);
    s_tray_host = nullptr;
}

static void tray_host_watch(struct wlr_xwayland_surface *xs)
{
    if (s_tray_host)
        tray_host_destroy_notify(&s_tray_host->destroy, nullptr);
    TrayHostNode *node = xmalloc(sizeof *node);
    memset(node, 0, sizeof *node);
    node->xs = xs;
    node->width = 1;
    node->height = panel_height();
    node->associate.notify = tray_host_associate_notify;
    wl_signal_add(&xs->events.associate, &node->associate);
    node->dissociate.notify = tray_host_dissociate_notify;
    wl_signal_add(&xs->events.dissociate, &node->dissociate);
    node->destroy.notify = tray_host_destroy_notify;
    wl_signal_add(&xs->events.destroy, &node->destroy);
    node->request_configure.notify = tray_host_configure_notify;
    wl_signal_add(&xs->events.request_configure, &node->request_configure);
    s_tray_host = node;
    tray_host_attach(node);
}

static ClientWatcher *watcher_find(enum GalaxyClientKind kind, void *surface)
{
    ClientWatcher *w;
    wl_list_for_each(w, &s_watchers, link)
        if (w->kind == kind && w->surface == surface)
            return w;
    return nullptr;
}

static void watcher_free(ClientWatcher *w)
{
    wl_list_remove(&w->link);
    free(w);
}

/* ---- xdg lifecycle ------------------------------------------------ */

static void surface_map_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, surface_map);
    wm_manage_toplevel(w->kind, w->surface);
}

static void surface_unmap_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, surface_unmap);
    /* like every wlroots compositor: an unmap is a withdrawal */
    wm_unmanage_toplevel(w->kind, w->surface);
}

static void xdg_destroy_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, destroy);
    struct wlr_xdg_toplevel *toplevel = w->surface;
    wm_unmanage_toplevel(GALAXY_CLIENT_XDG, toplevel);
    watcher_free(w);
}

static void xdg_title_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, set_title);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XDG, w->surface);
    if (c)
        wm_update_title(c);
}

static void xdg_app_id_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, set_app_id);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XDG, w->surface);
    if (c) {
        wm_update_title(c);
        taskbar_icon_free(c);
        frame_draw(c);
        taskbar_update();
    }
}

static void xdg_parent_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, set_parent);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XDG, w->surface);
    if (c) {
        /* a dialog: always floats (the transient-for rule) */
        struct wlr_xdg_toplevel *toplevel = w->surface;
        if (toplevel->parent) {
            c->transient = true;
            c->floating = true;
        }
    }
}

static void xdg_request_minimize(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_minimize);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XDG, w->surface);
    if (c) {
        if (c->minimized)
            wm_restore(c);
        else
            wm_minimize(c);
    }
}

static void xdg_request_maximize(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_maximize);
    struct wlr_xdg_toplevel *toplevel = w->surface;
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XDG, w->surface);
    if (c)
        wm_set_maximized(c, toplevel->requested.maximized);
}

static void xdg_request_fullscreen(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_fullscreen);
    struct wlr_xdg_toplevel *toplevel = w->surface;
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XDG, w->surface);
    if (c)
        wm_set_fullscreen(c, toplevel->requested.fullscreen);
}

static void xdg_request_move(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_move);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XDG, w->surface);
    if (c)
        wm_interactive_move(c);
}

static void xdg_request_resize(struct wl_listener *l, void *data)
{
    ClientWatcher *w = wl_container_of(l, w, request_resize);
    struct wlr_xdg_toplevel_resize_event *event = data;
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XDG, w->surface);
    if (c)
        wm_interactive_resize(c, (int)event->edges);
}

static void xdg_watcher_create(struct wlr_xdg_toplevel *toplevel)
{
    ClientWatcher *w = xmalloc(sizeof *w);
    memset(w, 0, sizeof *w);
    w->kind = GALAXY_CLIENT_XDG;
    w->surface = toplevel;

    w->destroy.notify = xdg_destroy_notify;
    wl_signal_add(&toplevel->base->events.destroy, &w->destroy);
    w->set_title.notify = xdg_title_notify;
    wl_signal_add(&toplevel->events.set_title, &w->set_title);
    w->set_app_id.notify = xdg_app_id_notify;
    wl_signal_add(&toplevel->events.set_app_id, &w->set_app_id);
    w->set_parent.notify = xdg_parent_notify;
    wl_signal_add(&toplevel->events.set_parent, &w->set_parent);
    w->request_minimize.notify = xdg_request_minimize;
    wl_signal_add(&toplevel->events.request_minimize, &w->request_minimize);
    w->request_maximize.notify = xdg_request_maximize;
    wl_signal_add(&toplevel->events.request_maximize, &w->request_maximize);
    w->request_fullscreen.notify = xdg_request_fullscreen;
    wl_signal_add(&toplevel->events.request_fullscreen,
                  &w->request_fullscreen);
    w->request_move.notify = xdg_request_move;
    wl_signal_add(&toplevel->events.request_move, &w->request_move);
    w->request_resize.notify = xdg_request_resize;
    wl_signal_add(&toplevel->events.request_resize, &w->request_resize);

    /* mapping is the wlr_surface's own lifecycle (wlroots 0.18) */
    struct wlr_surface *surface = toplevel->base->surface;
    w->surface_map.notify = surface_map_notify;
    wl_signal_add(&surface->events.map, &w->surface_map);
    w->surface_unmap.notify = surface_unmap_notify;
    wl_signal_add(&surface->events.unmap, &w->surface_unmap);

    wl_list_insert(&s_watchers, &w->link);
}

/* One per toplevel or popup: answers the initial commit (wlroots 0.18
 * requires it, or the client never maps) and the decoration request. */
typedef struct {
    struct wlr_xdg_surface *xdg;
    struct wlr_xdg_toplevel_decoration_v1 *deco;
    struct wl_listener commit, destroy, deco_mode, deco_destroy;
} XdgState;

static void xdg_commit_notify(struct wl_listener *l, void *data)
{
    (void)data;
    XdgState *s = wl_container_of(l, s, commit);
    if (!s->xdg->initial_commit)
        return;
    if (s->deco)
        wlr_xdg_toplevel_decoration_v1_set_mode(s->deco,
            WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    wlr_xdg_surface_schedule_configure(s->xdg);
}

static void xdg_deco_drop(XdgState *s)
{
    if (!s->deco)
        return;
    s->deco = nullptr;
    wl_list_remove(&s->deco_mode.link);
    wl_list_remove(&s->deco_destroy.link);
}

static void xdg_state_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    XdgState *s = wl_container_of(l, s, destroy);
    xdg_deco_drop(s);
    wl_list_remove(&s->commit.link);
    wl_list_remove(&s->destroy.link);
    s->xdg->data = nullptr;
    free(s);
}

/* xdg_surface->data holds the XdgState; its scene tree lives on the
 * wlr_surface so popups can find their parent. */
static void xdg_state_create(struct wlr_xdg_surface *xdg,
                             struct wl_signal *destroy)
{
    XdgState *s = xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->xdg = xdg;
    xdg->data = s;
    s->commit.notify = xdg_commit_notify;
    wl_signal_add(&xdg->surface->events.commit, &s->commit);
    s->destroy.notify = xdg_state_destroy;
    wl_signal_add(destroy, &s->destroy);
}

static void xdg_deco_mode(struct wl_listener *l, void *data)
{
    (void)data;
    XdgState *s = wl_container_of(l, s, deco_mode);
    if (s->xdg->initialized)
        wlr_xdg_toplevel_decoration_v1_set_mode(s->deco,
            WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void xdg_deco_destroy(struct wl_listener *l, void *data)
{
    (void)data;
    XdgState *s = wl_container_of(l, s, deco_destroy);
    xdg_deco_drop(s);
}

void xdg_new_decoration_notify(struct wl_listener *listener, void *data)
{
    (void)listener;
    struct wlr_xdg_toplevel_decoration_v1 *deco = data;
    XdgState *s = deco->toplevel->base->data;
    if (!s)
        return;
    s->deco = deco;
    s->deco_mode.notify = xdg_deco_mode;
    wl_signal_add(&deco->events.request_mode, &s->deco_mode);
    s->deco_destroy.notify = xdg_deco_destroy;
    wl_signal_add(&deco->events.destroy, &s->deco_destroy);
    xdg_deco_mode(&s->deco_mode, nullptr);
}

void xdg_new_toplevel_notify(struct wl_listener *listener, void *data)
{
    (void)listener;
    struct wlr_xdg_toplevel *toplevel = data;
    xdg_state_create(toplevel->base, &toplevel->base->events.destroy);
    xdg_watcher_create(toplevel);
}

void xdg_new_popup_notify(struct wl_listener *listener, void *data)
{
    (void)listener;
    struct wlr_xdg_popup *popup = data;
    xdg_state_create(popup->base, &popup->base->events.destroy);
    struct wlr_scene_tree *parent =
        popup->parent ? popup->parent->data : nullptr;
    if (parent)
        popup->base->surface->data =
            wlr_scene_xdg_surface_create(parent, popup->base);
}

/* ---- xwayland lifecycle ------------------------------------------- */

static void xw_destroy_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, destroy);
    struct wlr_xwayland_surface *xs = w->surface;
    wm_unmanage_toplevel(GALAXY_CLIENT_XWAYLAND, xs);
    watcher_free(w);
}

static void xw_associate_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, associate);
    struct wlr_xwayland_surface *xs = w->surface;
    if (!xs->surface)
        return;
    /* the surface exists now: watch its map/unmap lifecycle */
    wl_list_remove(&w->surface_map.link);
    wl_list_init(&w->surface_map.link);
    w->surface_map.notify = surface_map_notify;
    wl_signal_add(&xs->surface->events.map, &w->surface_map);
    wl_list_remove(&w->surface_unmap.link);
    wl_list_init(&w->surface_unmap.link);
    w->surface_unmap.notify = surface_unmap_notify;
    wl_signal_add(&xs->surface->events.unmap, &w->surface_unmap);

    if (xs->surface->mapped)
        wm_manage_toplevel(GALAXY_CLIENT_XWAYLAND, xs);
}

static void xw_dissociate_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, dissociate);
    wl_list_remove(&w->surface_map.link);
    wl_list_init(&w->surface_map.link);
    wl_list_remove(&w->surface_unmap.link);
    wl_list_init(&w->surface_unmap.link);
    wm_unmanage_toplevel(w->kind, w->surface);
}

static void xw_title_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, set_title);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XWAYLAND, w->surface);
    if (c)
        wm_update_title(c);
}

static void xw_class_notify(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, set_app_id);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XWAYLAND, w->surface);
    if (c) {
        taskbar_icon_free(c);
        frame_draw(c);
        taskbar_update();
    }
}

static void xw_request_minimize(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_minimize);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XWAYLAND, w->surface);
    if (c && c->minimized)
        wm_restore(c);
    /* minimizing an X window without asking is surprising: ignore */
}

static void xw_request_maximize(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_maximize);
    struct wlr_xwayland_surface *xs = w->surface;
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XWAYLAND, w->surface);
    if (c)
        wm_set_maximized(c, xs->maximized_horz || xs->maximized_vert);
}

static void xw_request_fullscreen(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_fullscreen);
    struct wlr_xwayland_surface *xs = w->surface;
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XWAYLAND, w->surface);
    if (c)
        wm_set_fullscreen(c, xs->fullscreen);
}

static void xw_request_activate(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_activate);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XWAYLAND, w->surface);
    if (c)
        wm_activate(c);          /* EWMH _NET_ACTIVE_WINDOW port */
}

static void xw_request_move(struct wl_listener *l, void *data)
{
    (void)data;
    ClientWatcher *w = wl_container_of(l, w, request_move);
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XWAYLAND, w->surface);
    if (c)
        wm_interactive_move(c);
}

static void xw_request_resize(struct wl_listener *l, void *data)
{
    ClientWatcher *w = wl_container_of(l, w, request_resize);
    struct wlr_xwayland_resize_event *event = data;
    Client *c = wm_find_toplevel(GALAXY_CLIENT_XWAYLAND, w->surface);
    if (c)
        wm_interactive_resize(c, (int)event->edges);
}

void xwayland_surface_created(struct wlr_xwayland_surface *xs)
{
    /* the tray host's own window: scene-placed chrome, never a client */
    if (tray_owns_xwayland_window((unsigned long)xs->window_id)) {
        tray_host_watch(xs);
        return;
    }
    /* a docked XEmbed plug (a tray icon): managed by Applets/tray.c's
     * host on its Xlib connection — the backend ignores it entirely */
    if (tray_embeds_xwayland_window((unsigned long)xs->window_id))
        return;
    if (watcher_find(GALAXY_CLIENT_XWAYLAND, xs))
        return;
    ClientWatcher *w = xmalloc(sizeof *w);
    memset(w, 0, sizeof *w);
    w->kind = GALAXY_CLIENT_XWAYLAND;
    w->surface = xs;

    w->destroy.notify = xw_destroy_notify;
    wl_signal_add(&xs->events.destroy, &w->destroy);
    w->set_title.notify = xw_title_notify;
    wl_signal_add(&xs->events.set_title, &w->set_title);
    w->set_app_id.notify = xw_class_notify;
    wl_signal_add(&xs->events.set_class, &w->set_app_id);
    w->request_activate.notify = xw_request_activate;
    wl_signal_add(&xs->events.request_activate, &w->request_activate);
    w->request_minimize.notify = xw_request_minimize;
    wl_signal_add(&xs->events.request_minimize, &w->request_minimize);
    w->request_maximize.notify = xw_request_maximize;
    wl_signal_add(&xs->events.request_maximize, &w->request_maximize);
    w->request_fullscreen.notify = xw_request_fullscreen;
    wl_signal_add(&xs->events.request_fullscreen, &w->request_fullscreen);
    w->request_move.notify = xw_request_move;
    wl_signal_add(&xs->events.request_move, &w->request_move);
    w->request_resize.notify = xw_request_resize;
    wl_signal_add(&xs->events.request_resize, &w->request_resize);
    wl_list_init(&w->surface_map.link);
    wl_list_init(&w->surface_unmap.link);
    w->associate.notify = xw_associate_notify;
    wl_signal_add(&xs->events.associate, &w->associate);
    w->dissociate.notify = xw_dissociate_notify;
    wl_signal_add(&xs->events.dissociate, &w->dissociate);

    wl_list_insert(&s_watchers, &w->link);

    if (xs->surface) {
        xw_associate_notify(&w->associate, nullptr);
    }
}

/* The tray host's XWayland window: owned by Applets/tray.c (its Xlib
 * connection manages it), so the watcher here must not adopt it as a
 * WM client — tray_owns_xwayland_window() recognizes its XID. */
bool tray_owns_xwayland_window(unsigned long xid);

/* ================================================================== */
/* Scene content placement                                             */
/* ================================================================== */

/* Attach the client's surface tree inside <parent>; frames.c places
 * it at the content offset and tags its node. */
struct wlr_scene_tree *galaxy_client_attach_content(GalaxyClientGal *gal,
                                                    struct wlr_scene_tree *parent)
{
    if (!gal || !parent)
        return nullptr;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg)
    {
        struct wlr_scene_tree *tree =
            wlr_scene_xdg_surface_create(parent, gal->xdg->base);
        gal->xdg->base->surface->data = tree;
        return tree;
    }
    if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland &&
            gal->xwayland->surface)
        return wlr_scene_subsurface_tree_create(parent,
                                                gal->xwayland->surface);
    return nullptr;
}

/* ================================================================== */
/* GalaxyClientGal helpers                                             */
/* ================================================================== */

void galaxy_client_configure(GalaxyClientGal *gal, int x, int y, int w,
                             int h)
{
    if (!gal || w < 1 || h < 1)
        return;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg) {
        wlr_xdg_toplevel_set_size(gal->xdg, (uint32_t)w, (uint32_t)h);
        wlr_xdg_toplevel_set_activated(gal->xdg, gal->xdg->current.activated);
    } else if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland) {
        wlr_xwayland_surface_configure(gal->xwayland, (int16_t)x,
                                       (int16_t)y, (uint16_t)w,
                                       (uint16_t)h);
    }
}

void galaxy_client_close(GalaxyClientGal *gal)
{
    if (!gal)
        return;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg)
        wlr_xdg_toplevel_send_close(gal->xdg);
    else if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland)
        wlr_xwayland_surface_close(gal->xwayland);
}

void galaxy_client_kill(GalaxyClientGal *gal)
{
    if (!gal)
        return;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg) {
        wl_client_destroy(gal->xdg->base->client->client);
    } else if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland) {
        if (gal->xwayland->surface)
            wl_client_destroy(gal->xwayland->surface->resource->client);
    }
}

void galaxy_client_set_minimized(GalaxyClientGal *gal, bool minimized)
{
    if (!gal)
        return;
    if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland)
        wlr_xwayland_surface_set_minimized(gal->xwayland, minimized);
    /* xdg has no minimized state: hiding the tree is the whole story */
}

void galaxy_client_set_maximized(GalaxyClientGal *gal, bool on)
{
    if (!gal)
        return;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg)
        wlr_xdg_toplevel_set_maximized(gal->xdg, on);
    else if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland)
        wlr_xwayland_surface_set_maximized(gal->xwayland, on);
}

void galaxy_client_set_fullscreen(GalaxyClientGal *gal, bool on)
{
    if (!gal)
        return;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg)
        wlr_xdg_toplevel_set_fullscreen(gal->xdg, on);
    else if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland)
        wlr_xwayland_surface_set_fullscreen(gal->xwayland, on);
}

void galaxy_client_set_activated(GalaxyClientGal *gal, bool active)
{
    if (!gal)
        return;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg)
        wlr_xdg_toplevel_set_activated(gal->xdg, active);
    else if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland)
        wlr_xwayland_surface_activate(gal->xwayland, active);
}

void galaxy_client_content_size(GalaxyClientGal *gal, int *w, int *h)
{
    if (w) *w = 1;
    if (h) *h = 1;
    if (!gal)
        return;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg) {
        if (w) *w = gal->xdg->base->surface->current.width;
        if (h) *h = gal->xdg->base->surface->current.height;
    } else if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland) {
        if (w) *w = gal->xwayland->surface ? gal->xwayland->surface->current.width : 1;
        if (h) *h = gal->xwayland->surface ? gal->xwayland->surface->current.height : 1;
    }
    if (w && *w < 1) *w = 1;
    if (h && *h < 1) *h = 1;
}

const char *galaxy_client_title(GalaxyClientGal *gal)
{
    if (!gal)
        return "Stardust";
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg)
        return gal->xdg->title ? gal->xdg->title : "Stardust";
    if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland)
        return gal->xwayland->title ? gal->xwayland->title : "Stardust";
    return "Stardust";
}

const char *galaxy_client_app_id(GalaxyClientGal *gal)
{
    if (!gal || gal->kind != GALAXY_CLIENT_XDG || !gal->xdg)
        return nullptr;
    return gal->xdg->app_id;
}

const char *galaxy_client_class(GalaxyClientGal *gal)
{
    if (!gal || gal->kind != GALAXY_CLIENT_XWAYLAND || !gal->xwayland)
        return nullptr;
    return gal->xwayland->class;
}

void galaxy_client_size_hints(GalaxyClientGal *gal, int *min_w, int *min_h,
                              int *max_w, int *max_h, int *base_w,
                              int *base_h, int *inc_w, int *inc_h)
{
    if (min_w) *min_w = 1;
    if (min_h) *min_h = 1;
    if (max_w) *max_w = 0;
    if (max_h) *max_h = 0;
    if (base_w) *base_w = 0;
    if (base_h) *base_h = 0;
    if (inc_w) *inc_w = 1;
    if (inc_h) *inc_h = 1;
    if (!gal)
        return;
    if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland) {
        xcb_size_hints_t *hints = gal->xwayland->size_hints;
        if (!hints)
            return;
        if (min_w) *min_w = hints->min_width;
        if (min_h) *min_h = hints->min_height;
        if (max_w) *max_w = hints->max_width;
        if (max_h) *max_h = hints->max_height;
        if (base_w) *base_w = hints->base_width;
        if (base_h) *base_h = hints->base_height;
        if (inc_w) *inc_w = hints->width_inc;
        if (inc_h) *inc_h = hints->height_inc;
        if (min_w && *min_w < 1) *min_w = 1;
        if (min_h && *min_h < 1) *min_h = 1;
        if (inc_w && *inc_w < 1) *inc_w = 1;
        if (inc_h && *inc_h < 1) *inc_h = 1;
    }
}

bool galaxy_client_is_dock(GalaxyClientGal *gal)
{
    /* an XWayland panel/dock (_NET_WM_WINDOW_TYPE_DOCK) is adopted
     * frameless, exactly like the X11 WM did */
    if (!gal || gal->kind != GALAXY_CLIENT_XWAYLAND || !gal->xwayland)
        return false;
    struct wlr_xwayland_surface *xs = gal->xwayland;
    for (size_t i = 0; i < xs->window_type_len; i++) {
        /* resolve _NET_WM_WINDOW_TYPE_DOCK on the XWayland connection
         * once (the tray code owns that connection; without it there
         * are no X windows at all) */
        static xcb_atom_t dock_atom = XCB_ATOM_NONE;
        static bool dock_atom_tried = false;
        if (!dock_atom_tried && !dock_atom) {
            dock_atom_tried = true;
            if (dpy)
                dock_atom = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DOCK",
                                        True);
        }
        if (dock_atom && xs->window_type[i] == dock_atom)
            return true;
    }
    return false;
}

/*
 * galaxy_client_icon() — the per-client icon, ported from the X11
 * taskbar's _NET_WM_ICON walker.  XWayland windows get their property
 * read here; xdg clients have no icon protocol in wlroots 0.18, so
 * they return nullptr and the caller's themed-icon fallback applies
 * (the launcher's app-id machinery — the same source a dock button
 * uses, so a frame icon and its dock icon can never differ).
 *
 * The property is a concatenation of [width, height, ARGB pixels...]
 * icons: prefer the smallest image at least <target> big, falling
 * back to the largest available, then convert to Cairo's
 * premultiplied BGRA layout.  The caller owns the returned surface.
 */
cairo_surface_t *galaxy_client_icon(GalaxyClientGal *gal, int target)
{
    if (!gal || gal->kind != GALAXY_CLIENT_XWAYLAND || !gal->xwayland)
        return nullptr;
    if (!dpy || target < 1)
        return nullptr;
    static Atom net_wm_icon = None;
    if (!net_wm_icon) {
        net_wm_icon = XInternAtom(dpy, "_NET_WM_ICON", False);
        if (!net_wm_icon)
            return nullptr;
    }

    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(dpy, gal->xwayland->window_id, net_wm_icon,
                           0, 1UL << 18, False, XA_CARDINAL, &type, &fmt,
                           &nitems, &bytes, &data) != Success || !data ||
            type != XA_CARDINAL || fmt != 32) {
        if (data)
            XFree(data);
        return nullptr;                      /* no usable icon */
    }

    unsigned long *d = (unsigned long *)data;
    unsigned long pos = 0;
    int best_w = 0, best_h = 0, best_off = 0, best_edge = 0;
    bool best_large_enough = false;
    while (pos + 2 < nitems) {               /* walk every icon in the list */
        /* Range-check as unsigned long before narrowing: the values
         * come from an untrusted client and a truncating cast could
         * let a huge value slip past the limits. */
        unsigned long uw = d[pos], uh = d[pos + 1];
        if (uw == 0 || uh == 0 || uw > 512 || uh > 512)
            break;                           /* malformed: stop */
        int w = (int)uw, h = (int)uh;
        if (pos + 2 + uw * uh > nitems)
            break;                           /* truncated: stop */
        int edge = w < h ? w : h;
        bool large_enough = edge >= target;
        if (!best_w || (large_enough && !best_large_enough) ||
                (large_enough == best_large_enough &&
                 (large_enough ? edge < best_edge : edge > best_edge))) {
            best_w = w; best_h = h; best_off = (int)(pos + 2);
            best_edge = edge;
            best_large_enough = large_enough;
        }
        pos += 2 + uw * uh;
    }

    cairo_surface_t *out = nullptr;
    if (best_w) {                            /* convert ARGB → BGRA */
        uint8_t *bgra = xmalloc((size_t)best_w * best_h * 4);
        for (int i = 0; i < best_w * best_h; i++) {
            unsigned long px = d[best_off + i];
            uint8_t a = (uint8_t)(px >> 24);
            /* the spec's pixels are straight alpha; Cairo wants them
             * premultiplied.  ZPixmap byte order is [B, G, R, A] on
             * LSB-first machines. */
            bgra[i * 4 + 0] = (uint8_t)((px & 0xff) * a / 255);
            bgra[i * 4 + 1] = (uint8_t)(((px >> 8) & 0xff) * a / 255);
            bgra[i * 4 + 2] = (uint8_t)(((px >> 16) & 0xff) * a / 255);
            bgra[i * 4 + 3] = a;
        }
        static cairo_user_data_key_t icon_data_key;
        out = cairo_image_surface_create_for_data(
            bgra, CAIRO_FORMAT_ARGB32, best_w, best_h, best_w * 4);
        if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS ||
                cairo_surface_set_user_data(out, &icon_data_key,
                                            bgra, free) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(out);
            free(bgra);
            out = nullptr;
        }
    }
    XFree(data);
    return out;
}

bool galaxy_client_urgent(GalaxyClientGal *gal)
{
    if (!gal || gal->kind != GALAXY_CLIENT_XWAYLAND || !gal->xwayland)
        return false;
    xcb_icccm_wm_hints_t *hints = gal->xwayland->hints;
    return hints && xcb_icccm_wm_hints_get_urgency(hints);
}

GWindow galaxy_client_transient_for(GalaxyClientGal *gal,
                                    GalaxyClientGal *parent_candidate)
{
    (void)parent_candidate;
    if (!gal)
        return 0;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg && gal->xdg->parent)
        return 1;                    /* any parent: it is a dialog    */
    if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland &&
            gal->xwayland->parent)
        return 1;
    return 0;
}

/* ================================================================== */
/* Client content readback (previews + screenshots)                    */
/* ================================================================== */

static cairo_surface_t *surface_to_cairo(struct wlr_surface *surface,
                                         int *width, int *height)
{
    if (!surface || !surface->current.buffer)
        return nullptr;
    struct wlr_renderer *renderer = galaxy_backend_renderer();
    if (!renderer)
        return nullptr;
    struct wlr_texture *texture =
        wlr_texture_from_buffer(renderer, surface->current.buffer);
    if (!texture)
        return nullptr;
    int w = texture->width, h = texture->height;
    if (w < 1 || h < 1) {
        wlr_texture_destroy(texture);
        return nullptr;
    }
    cairo_surface_t *out =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(out);
        wlr_texture_destroy(texture);
        return nullptr;
    }
    struct wlr_texture_read_pixels_options options = {
        .data = cairo_image_surface_get_data(out),
        .format = DRM_FORMAT_ARGB8888,
        .stride = (uint32_t)cairo_image_surface_get_stride(out),
        .src_box = { .x = 0, .y = 0, .width = w, .height = h },
    };
    bool ok = wlr_texture_read_pixels(texture, &options);
    wlr_texture_destroy(texture);
    if (!ok) {
        cairo_surface_destroy(out);
        return nullptr;
    }
    cairo_surface_mark_dirty(out);
    if (width) *width = w;
    if (height) *height = h;
    return out;
}

cairo_surface_t *galaxy_client_content_readback(Client *c, int max_w,
                                                int max_h)
{
    if (!c || !c->gal || !c->gal->content_tree)
        return nullptr;
    struct wlr_surface *surface = nullptr;
    if (c->gal->kind == GALAXY_CLIENT_XDG && c->gal->xdg)
        surface = c->gal->xdg->base->surface;
    else if (c->gal->kind == GALAXY_CLIENT_XWAYLAND && c->gal->xwayland)
        surface = c->gal->xwayland->surface;
    return surface_to_cairo(surface, nullptr, nullptr);
}

/* ================================================================== */
/* Init                                                                */
/* ================================================================== */

/* Place the tray host's XWayland surface at a screen rectangle: the
 * X window and its scene node move together. */
void galaxy_xwayland_place_tray(unsigned long xid, int x, int y,
                                int width, int height)
{
    TrayHostNode *node = s_tray_host;
    if (!node || (unsigned long)node->xs->window_id != xid)
        return;
    node->x = x;
    node->y = y;
    if (width > 0)
        node->width = width;
    if (height > 0)
        node->height = height;
    if (node->tree)
        wlr_scene_node_set_position(&node->tree->node, x, y);
    wlr_xwayland_surface_configure(node->xs, (int16_t)x, (int16_t)y,
                                   (uint16_t)node->width,
                                   (uint16_t)node->height);
}

void galaxy_xwayland_raise_tray(void)
{
    if (s_tray_host && s_tray_host->tree)
        wlr_scene_node_raise_to_top(&s_tray_host->tree->node);
}

void wlr_clients_init(void)
{
    wl_list_init(&s_watchers);
}
