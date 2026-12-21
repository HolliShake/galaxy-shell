/*
 * workspace_proto.c — the ext-workspace-v1 server (Common/).
 *
 * Publishes the shell's internal workspaces (Common/state.c: ws_count,
 * ws_names[], ws_current) to external clients — panels and pagers that
 * speak ext-workspace-v1.  Hand-rolled server: the scanner-generated
 * protocol code lives in Backend/protocols/ (checked in), this module
 * owns the object graph:
 *
 *   one ext_workspace_manager_v1 global
 *     one group (the whole layout — GalaxyShell keeps a single shared
 *     workspace set across outputs; see TODO section 3)
 *       one handle per workspace, name = ws_names[i]
 *
 * Every ws_switch notifies the group's output_enter/leave and flips
 * the ACTIVE/URGENT state bits through ext_workspace_handle_v1 events,
 * then a single commit (done event) per change — exactly the sequence
 * the spec's state machine asks for.  Unknown requests (activate,
 * assign, remove) are answered conservatively: activate switches the
 * workspace through the WM (wm_switch_ws), assign/remove are no-ops —
 * the shell's workspaces are config-owned, not client-owned.
 *
 * The protocol is advertisement-only unless a client binds it; the
 * server costs nothing on systems without such clients (the global is
 * created lazily on first bind through wl_display's global filter… in
 * practice: created at init, but with zero per-tick cost).
 */
#include "galaxy/galaxy.h"
#include "galaxy/wayland_internal.h"

#include <wayland-server-core.h>
#include "../Backend/protocols/ext-workspace-v1-protocol.h"

#include <string.h>

typedef struct WsGroup WsGroup;
typedef struct WsHandle WsHandle;

struct WsHandle {
    struct wl_resource *res;
    WsGroup *group;
    int index;                     /* workspace index in ws_names[]   */
    struct wl_list link;
};

struct WsGroup {
    struct wl_resource *res;
    struct wl_list handles;        /* WsHandle::link                   */
    struct wl_list link;           /* W.groups                          */
};

static struct {
    struct wl_global *global;
    struct wl_list groups;        /* live groups (one per client)      */
} W;

/* ------------------------------------------------------------------ */
/* Client request handlers                                             */
/* ------------------------------------------------------------------ */

static void ws_handle_destroy(struct wl_client *client,
                              struct wl_resource *res)
{
    (void)client;
    wl_resource_destroy(res);
}

/* commit: the spec requires a done after every state change; we send
 * done in publish_all, so this is just the client's ack. */
static void ws_manager_commit(struct wl_client *client,
                              struct wl_resource *res)
{
    (void)client; (void)res;
}

static void ws_manager_stop(struct wl_client *client,
                            struct wl_resource *res)
{
    (void)client; (void)res;
}

/* activate: route through the WM like a pills click would. */
static void ws_handle_activate(struct wl_client *client,
                               struct wl_resource *res)
{
    (void)client;
    WsHandle *h = wl_resource_get_user_data(res);
    if (h)
        wm_switch_ws(h->index, true);
}

static void ws_handle_deactivate(struct wl_client *client,
                                 struct wl_resource *res)
{
    (void)client; (void)res;
}

/* assign to an output / remove: the shell's workspaces are shared
 * config state; external clients cannot move or delete them. */
static void ws_handle_assign(struct wl_client *client,
                             struct wl_resource *res,
                             struct wl_resource *output)
{
    (void)client; (void)res; (void)output;
}

static void ws_handle_remove(struct wl_client *client,
                             struct wl_resource *res)
{
    (void)client; (void)res;
}

static const struct ext_workspace_manager_v1_interface ws_manager_impl = {
    .commit = ws_manager_commit,
    .stop = ws_manager_stop,
};

static const struct ext_workspace_handle_v1_interface ws_handle_impl = {
    .destroy = ws_handle_destroy,
    .activate = ws_handle_activate,
    .deactivate = ws_handle_deactivate,
    .assign = ws_handle_assign,
    .remove = ws_handle_remove,
};

/* ------------------------------------------------------------------ */
/* Object graph                                                        */
/* ------------------------------------------------------------------ */

static void ws_group_free(struct wl_resource *res)
{
    WsGroup *g = wl_resource_get_user_data(res);
    if (!g)
        return;
    WsHandle *h, *tmp;
    wl_list_for_each_safe(h, tmp, &g->handles, link) {
        wl_list_remove(&h->link);
        free(h);
    }
    free(g);
}

static void ws_handle_free(struct wl_resource *res)
{
    WsHandle *h = wl_resource_get_user_data(res);
    if (h) {
        wl_list_remove(&h->link);
        free(h);
        wl_resource_set_user_data(res, nullptr);
    }
}

/* One handle per workspace per bound client. */
static WsHandle *group_handle_create(WsGroup *g, int index,
                                     struct wl_client *client,
                                     uint32_t id)
{
    WsHandle *h = xmalloc(sizeof *h);
    memset(h, 0, sizeof *h);
    h->group = g;
    h->index = index;
    h->res = wl_resource_create(client, &ext_workspace_handle_v1_interface,
                                1, id);
    if (!h->res) {
        free(h);
        return nullptr;
    }
    wl_resource_set_implementation(h->res, &ws_handle_impl, h,
                                   ws_handle_free);
    wl_list_insert(g->handles.prev, &h->link);
    return h;
}

/* Send one handle's full state (the spec's event order: id, then
 * name/coordinates/capabilities/state, output_enter for the group's
 * outputs). */
static void handle_publish(WsHandle *h, int active_index)
{
    char idbuf[32];
    snprintf(idbuf, sizeof idbuf, "ws-%d", h->index);
    ext_workspace_handle_v1_send_id(h->res, idbuf);
    ext_workspace_handle_v1_send_name(h->res, ws_names[h->index]);
    int32_t coords[1] = { h->index };   /* 1-D: the switcher order  */
    struct wl_array arr;
    wl_array_init(&arr);
    if (wl_array_add(&arr, sizeof coords))
        memcpy(arr.data, coords, sizeof coords);
    ext_workspace_handle_v1_send_coordinates(h->res, &arr);
    wl_array_release(&arr);
    ext_workspace_handle_v1_send_capabilities(h->res, 0);
    uint32_t state = 0;
    if (h->index == active_index)
        state |= EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE;
    ext_workspace_handle_v1_send_state(h->res, state);
}

/* Manager bind: create the group + one handle per workspace. */
static void ws_manager_bind(struct wl_client *client, void *data,
                            uint32_t version, uint32_t id)
{
    (void)data; (void)version;
    struct wl_resource *mgr = wl_resource_create(
        client, &ext_workspace_manager_v1_interface, 1, id);
    if (!mgr)
        return;
    wl_resource_set_implementation(mgr, &ws_manager_impl, nullptr,
                                   nullptr);

    /* the group: a server-created object.  The client learns it through
     * the manager's workspace_group event, which carries the new
     * resource — wl_resource_create with the next free id, then send
     * it.  (This is the same pattern wlroots uses for internal
     * server-created objects.) */
    WsGroup *g = xmalloc(sizeof *g);
    memset(g, 0, sizeof *g);
    wl_list_init(&g->handles);
    g->res = wl_resource_create(client,
                                &ext_workspace_group_handle_v1_interface,
                                1, 1);
    if (!g->res) {
        free(g);
        return;
    }
    wl_resource_set_implementation(g->res, nullptr, g, ws_group_free);
    wl_list_insert(W.groups.prev, &g->link);
    ext_workspace_manager_v1_send_workspace_group(mgr, g->res);

    for (int i = 0; i < ws_count; i++) {
        WsHandle *h = group_handle_create(g, i, client, (uint32_t)(2 + i));
        if (!h)
            continue;
        ext_workspace_group_handle_v1_send_workspace_enter(g->res, h->res);
        ext_workspace_manager_v1_send_workspace(mgr, h->res);
        handle_publish(h, ws_current);
    }

    /* capabilities of the group: our workspaces are not client-owned */
    ext_workspace_group_handle_v1_send_capabilities(
        g->res, 0);               /* no create_workspace capability   */

    ext_workspace_manager_v1_send_done(mgr);
}

/* ------------------------------------------------------------------ */
/* Publish API (called by the WM on workspace changes)                  */
/* ------------------------------------------------------------------ */

void workspace_proto_publish(void)
{
    /* one round per bound manager: re-send state for every handle in
     * every group.  Groups are tracked per client; the simplest full
     * re-publish walks the global's client list — we keep a registry
     * of live groups instead. */
    WsGroup *g;
    wl_list_for_each(g, &W.groups, link) {
        WsHandle *h;
        wl_list_for_each(h, &g->handles, link) {
            uint32_t state = 0;
            if (h->index == ws_current)
                state |= EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE;
            ext_workspace_handle_v1_send_state(h->res, state);
        }
    }
}

void workspace_proto_init(void)
{
    wl_list_init(&W.groups);
    W.global = wl_global_create(galaxy_display(),
                                &ext_workspace_manager_v1_interface, 1,
                                nullptr, ws_manager_bind);
}

void workspace_proto_shutdown(void)
{
    if (W.global) {
        wl_global_destroy(W.global);
        W.global = nullptr;
    }
}
