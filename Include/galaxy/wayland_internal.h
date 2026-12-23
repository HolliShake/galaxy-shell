/*
 * wayland_internal.h — the interface between the wlroots backend
 * (Backend/backend_wayland.c) and the compositor-side consumers
 * (Window/wm.c, Window/frames.c, Compositor/compositor.c).
 *
 * The GalaxyBackend vtable (Include/galaxy/backend.h) stays the
 * backend-neutral contract every UI module sees; this header is the
 * wlroots-private extension the WM core needs on the other side of the
 * seam (client toplevels, scene nodes, seat focus), per Docs/BACKEND.md
 * "the WM and the compositor stay per-backend by design".
 *
 * Only Backend/, Window/, Compositor/, main.c and the taskbar (client
 * identity + icon readback for its buttons) may include it.
 */
#ifndef GALAXY_WAYLAND_INTERNAL_H
#define GALAXY_WAYLAND_INTERNAL_H

#include "galaxy/galaxy.h"
#include "galaxy/backend.h"

#include <wlr/util/box.h>
#include <wlr/backend.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_xdg_shell.h>

struct wlr_xwayland_surface;

/* ------------------------------------------------------------------ */
/* Node tagging — mapping scene nodes back to their owners             */
/* ------------------------------------------------------------------ */

enum GalaxyNodeKind {
    GALAXY_NODE_NONE = 0,
    GALAXY_NODE_SHELL,          /* a backend_surface_* shell surface    */
    GALAXY_NODE_CLIENT_CONTENT, /* a client's application surface       */
    GALAXY_NODE_CLIENT_DECO,    /* a client's frame decoration          */
};

typedef struct GalaxyNodeTag {
    enum GalaxyNodeKind kind;
    void *owner;                /* GalaxySurface* or Client*           */
} GalaxyNodeTag;

/* Tag a scene node (wlr_scene_node->data = GalaxyNodeTag*). */
void galaxy_node_tag(struct wlr_scene_node *node, enum GalaxyNodeKind kind,
                     void *owner);

/* ------------------------------------------------------------------ */
/* Shell surfaces (the backend_surface_* implementation)              */
/* ------------------------------------------------------------------ */

/* The wlroots implementation of one shell surface: a scene tree with
 * a canvas-backed buffer node, the Cairo ARGB32 image the canvas layer
 * (Common/draw.c) paints into, and the surface's geometry / input
 * region.  The handle stored in the surface table IS the GWindow the
 * UI modules pass around. */
typedef struct GalaxySurface {
    GWindow handle;
    int x, y, width, height;
    unsigned events;            /* GEM_*                                */
    bool glass;
    bool mapped;
    bool click_through;
    GalaxyRect input_rects[16];
    int n_input_rects;

    cairo_surface_t *canvas;    /* persistent ARGB32 image (gdraw)      */
    cairo_t *canvas_cr;
    struct wlr_buffer *buffer;  /* CPU buffer wrapping the canvas       */
    struct wlr_scene_tree *tree;
    struct wlr_scene_buffer *node;
    struct GalaxyNodeTag *tag;  /* input routing                        */
} GalaxySurface;

/* Frame-decoration canvas flush (frames.c uses galaxy_cairo_*). */
cairo_t *galaxy_surface_context(GWindow w);
void galaxy_surface_flush(GWindow w, int damage_x, int damage_y,
                          int damage_w, int damage_h);
void galaxy_surface_resize_canvas(GWindow w, int width, int height);

/* A shell surface created inside an arbitrary parent tree (the WM's
 * frame canvases live inside the client's own scene tree). */
GWindow galaxy_surface_create_in(struct wlr_scene_tree *parent,
                                  const GalaxySurfaceDesc *desc);

/* Re-tag a shell surface's node as a client decoration (frames.c). */
void galaxy_surface_set_deco(GWindow w, Client *c);

/* The gdraw flush's back half: copy the canvas double buffer into the
 * surface's scene canvas (Common/draw.c calls this). */
void galaxy_surface_blit(GWindow w, cairo_surface_t *buffer, double scale);

/* The surface's own canvas (borrowed; for the wallpaper readback). */
cairo_surface_t *galaxy_surface_canvas(GWindow w);

/* The wallpaper layer (the backdrop canvas lives here). */
struct wlr_scene_tree *galaxy_wallpaper_tree(void);

/* Whole-surface + subtree opacity (the fade / ghost animations). */
void galaxy_surface_set_opacity(GWindow w, double opacity);
void galaxy_node_set_opacity_tree(struct wlr_scene_node *node, double v);

/* Stack one shell surface directly below another (the frost
 * backdrop sits under its glass surface). */
void galaxy_surface_stack_below(GWindow w, GWindow anchor);

/* The first output's refresh interval in microseconds. */
unsigned long long galaxy_refresh_interval_us(void);

/* Readback variant that can skip chosen shell surfaces. */
cairo_surface_t *galaxy_scene_readback_ex(int x, int y, int width,
                                          int height,
                                          bool (*skip)(GWindow, void *),
                                          void *user);

/* Look up by the GWindow handle modules use; null when unknown. */
GalaxySurface *galaxy_surface_from_handle(GWindow w);

/* Damage bookkeeping for the animated wallpaper / effects. */
void galaxy_output_damage(int x, int y, int w, int h);

/* ------------------------------------------------------------------ */
/* Clients (toplevels the WM manages)                                 */
/* ------------------------------------------------------------------ */

/* What the WM created the client from (declared in galaxy.h as
 * enum GalaxyClientKind: GALAXY_CLIENT_XDG / GALAXY_CLIENT_XWAYLAND). */

/* The backend-facing client record: wm.c embeds this in its Client
 * (field "gal") — frames.c places the decoration nodes and the backend
 * places the content node inside `tree`. */
typedef struct GalaxyClientGal {
    enum GalaxyClientKind kind;
    struct wlr_xdg_toplevel *xdg;         /* when kind == XDG          */
    struct wlr_xwayland_surface *xwayland;/* when kind == XWAYLAND     */
    struct wlr_scene_tree *tree;          /* decoration + content      */
    struct wlr_scene_tree *content_tree;  /* the client surface tree   */
} GalaxyClientGal;

/* Called by backend_wayland.c when a new toplevel appears; implemented
 * in Window/wm.c (wm_manage_toplevel creates the Client + frame). */
void wm_manage_toplevel(enum GalaxyClientKind kind, void *surface);
void wm_unmanage_toplevel(enum GalaxyClientKind kind, void *surface);

/* Reverse lookup — Client for a given toplevel surface (nullptr if the
 * surface is not managed). Implemented in Window/wm.c. */
Client *wm_find_toplevel(enum GalaxyClientKind kind, void *surface);

/* Seat focus: give keyboard focus to a client surface (or none). */
void galaxy_seat_focus_client(GalaxyClientGal *gal);
void galaxy_seat_focus_clear(void);

/* Activate/deactivate notifications to xdg toplevels (focus changes). */
void galaxy_client_set_activated(GalaxyClientGal *gal, bool active);

/* Apply a geometry to the client's surface (the frame's interior,
 * scene-tree positioned decoration): returns the actually-accepted
 * content size at the client. */
void galaxy_client_configure(GalaxyClientGal *gal, int x, int y, int w,
                             int h);

/* Attach the client's surface tree inside <parent>; frames.c places
 * it at the content offset and tags its node. */
struct wlr_scene_tree *galaxy_client_attach_content(GalaxyClientGal *gal,
                                                    struct wlr_scene_tree *parent);

/* Ask a client to close (xdg_toplevel.close / WM_DELETE on XWayland). */
void galaxy_client_close(GalaxyClientGal *gal);

/* Kill a client outright (connection teardown). */
void galaxy_client_kill(GalaxyClientGal *gal);

/* Send "iconic/minimized" / "normal" state to the client protocol. */
void galaxy_client_set_minimized(GalaxyClientGal *gal, bool minimized);

/* Publish maximized / fullscreen state to the client protocol. */
void galaxy_client_set_maximized(GalaxyClientGal *gal, bool on);
void galaxy_client_set_fullscreen(GalaxyClientGal *gal, bool on);

/* The client's current content size (last accepted configure). */
void galaxy_client_content_size(GalaxyClientGal *gal, int *w, int *h);

/* Read the client's surface back into a Cairo image surface (for the
 * taskbar previews and the minimize "genie" effect); caller owns the
 * surface. Implemented in Backend/wlr_clients.c. */
cairo_surface_t *galaxy_client_content_readback(Client *c, int max_w,
                                                int max_h);

/* Title / identity, resolved at manage time and refreshed by the
 * backend on title events (returns pointers owned by the backend). */
const char *galaxy_client_title(GalaxyClientGal *gal);
const char *galaxy_client_app_id(GalaxyClientGal *gal);   /* xdg app_id */
const char *galaxy_client_class(GalaxyClientGal *gal);    /* XWayland   */

/* Size hints (xdg tiled bounds are honored by frames.c itself). */
void galaxy_client_size_hints(GalaxyClientGal *gal, int *min_w, int *min_h,
                              int *max_w, int *max_h, int *base_w,
                              int *base_h, int *inc_w, int *inc_h);

/* Transient-for: xdg parent / XWayland transient, as a handle
 * registered earlier, or 0. */
GWindow galaxy_client_transient_for(GalaxyClientGal *gal,
                                    GalaxyClientGal *parent_candidate);

/* Icon as a Cairo surface (xdg_toplevel_icon or XWayland
 * _NET_WM_ICON); null when the client offered none.  Ownership passes
 * to the caller. */
cairo_surface_t *galaxy_client_icon(GalaxyClientGal *gal, int size);

/* Fullscreen-over-output geometry resolution (randr-less). */
void galaxy_output_primary_box(int *x, int *y, int *w, int *h);

/* The output containing (x, y) — the STABLE per-window resolver the
 * tiling/maximize/snap geometry uses (keyed on the window's own
 * position, not the pointer).  Returns false when the point is on no
 * output; the fallback box is still filled. */
bool galaxy_output_box_at(int x, int y, int *ox, int *oy, int *ow, int *oh);

/* Foreign-toplevel export: external bars/pagers see the managed
 * window list (wlr-foreign-toplevel-management + ext list). */
void galaxy_toplevel_export_attach(Client *c);
void galaxy_toplevel_export_detach(Client *c);
void galaxy_toplevel_export_sync(Client *c);

/* Is this client a dock/panel type? (layer-shell for XDG clients of
 * others is not applicable — we only see our own toplevels.) */
bool galaxy_client_is_dock(GalaxyClientGal *gal);

/* Urgency (xdg toplevel has no urgency; XWayland WM_HINTS does). */
bool galaxy_client_urgent(GalaxyClientGal *gal);

/* ------------------------------------------------------------------ */
/* Screen / outputs                                                    */
/* ------------------------------------------------------------------ */

/* The global screen box (all outputs) and the primary output box. */
void galaxy_screen_size(int *w, int *h);

/* Apply a display-dialog answer to the wlr output layout (the xrandr
 * replacement): 1 mirror, 2 extend right, 3 primary-only. */
void galaxy_output_arrange(int choice, const char *extra_name, int count,
                           const GalaxyOutput *outputs);

/* ------------------------------------------------------------------ */
/* Pointer / keyboard helpers used by the WM and frames               */
/* ------------------------------------------------------------------ */

/* Query the global pointer position (the XQueryPointer port). */
bool galaxy_pointer_position(int *root_x, int *root_y);

/* Set the visible cursor (an XCursor shape name: "left_ptr",
 * "bottom_side", "fleur", … or null for default). */
void galaxy_set_cursor(const char *cursor_name, int fallback_shape);

/* Grab tracking for frame drags (all pointer events to the WM until
 * release — the frame_pointer_motion/release port). */
void galaxy_begin_frame_drag(void);
void galaxy_end_frame_drag(void);
bool galaxy_frame_drag_active(void);

/* ------------------------------------------------------------------ */
/* Effects seam (Compositor/compositor.c on the scene)                */
/* ------------------------------------------------------------------ */

/* Node access for fade / warp / snapshot animations. */
struct wlr_scene_tree *galaxy_client_tree(GalaxyClientGal *gal);
void galaxy_node_set_opacity(struct wlr_scene_node *node, double opacity);
double galaxy_node_get_opacity(struct wlr_scene_node *node);

/* The clients layer (one tree per managed toplevel). */
struct wlr_scene_tree *galaxy_clients_tree_at(Client *c);
struct wlr_scene_tree *galaxy_clients_tree(void);
struct wlr_scene_tree *galaxy_shell_tree(void);
/* A shell surface's own tree — the per-surface fade entry point for
 * the compositor's alpha list (settings, session menu, OSD). */
struct wlr_scene_tree *galaxy_surface_tree(GWindow w);
struct wlr_renderer *galaxy_backend_renderer(void);

/* Pointer-event seams the backend calls into (Window/frames.c):
 * hover, frame button presses, drags, content focus clicks. */
void wm_pointer_hover_frame(Client *c, int x, int y);
void wm_pointer_hover_client(Client *c, int root_x, int root_y);
bool wm_super_drag(Client *c, unsigned button, int root_x, int root_y);
void wm_frame_button(Client *c, unsigned button, unsigned mods,
                     int local_x, int local_y, int root_x, int root_y);
void wm_frame_release(Client *c);
void wm_pointer_drag_motion(int root_x, int root_y);
void wm_pointer_drag_release(unsigned button);
void wm_focus_content(Client *c);
void wm_refocus_keyboard(void);

/* Backend-side toplevel sources (Backend/wlr_clients.c): the server
 * routes new xdg / layer / XWayland surfaces through these. */
void xdg_new_toplevel_notify(struct wl_listener *listener, void *data);
void xdg_new_popup_notify(struct wl_listener *listener, void *data);
void xdg_new_decoration_notify(struct wl_listener *listener, void *data);
void layer_new_surface_notify(struct wl_listener *listener, void *data);
void xwayland_surface_created(struct wlr_xwayland_surface *xs);
/* wl_list_init(&s_watchers) — MUST run before the first client surface
 * arrives (wl_connect calls it); a zeroed list crashes watcher_find. */
void wlr_clients_init(void);

/* Open the Xlib side of XWayland: the tray host's connection, the
 * XSETTINGS publication and the DISPLAY plumbing. */
void backend_xwayland_connect(void);

/* Screenshot compositor readback used by the tools. */
cairo_surface_t *galaxy_scene_readback(int x, int y, int width,
                                       int height);
bool galaxy_screenshot_to_png(const char *path);

/* The server display (hand-rolled protocol globals). */
struct wl_display *galaxy_display(void);

/* The event-loop integration main.c drives. */
void backend_wayland_dispatch(int timeout_ms);
bool backend_wayland_init(void);

/* Render one client (or any scene subtree region) into a CPU Cairo
 * surface for the taskbar previews — the compositor_window_preview
 * port. */
cairo_surface_t *galaxy_scene_readback(int x, int y, int width,
                                       int height);

/* Output pixels as PNG path for the screenshot tool (internal). */
bool galaxy_screenshot_to_png(const char *path);

/* ------------------------------------------------------------------ */
/* XWayland / tray integration                                        */
/* ------------------------------------------------------------------ */

/* True when the XWayland server is up (tray.c and the XSETTINGS
 * publication on XWayland depend on it). */
bool galaxy_xwayland_ready(void);

/* The XWayland display name ("" when down) — tray.c's DISPLAY. */
const char *galaxy_xwayland_display(void);

/* Position an XWayland tray host surface to a screen rectangle. */
void galaxy_xwayland_place_tray(unsigned long xid, int x, int y,
                               int width, int height);

/* Raise/lower the tray host with the panel. */
void galaxy_xwayland_raise_tray(void);

/* Tray host XID → scene tree node ownership (so the input router can
 * recognize it as shell chrome). */
void galaxy_xwayland_own_tray(unsigned long xid, GalaxySurface *as_shell);

/* Keyboard layout group names (Applets/kbd.c): the compositor-side
 * xkb keymap's group names. */
int galaxy_kbd_group_count(void);
const char *galaxy_kbd_group_name(int index);
int galaxy_kbd_group_current(void);
void galaxy_kbd_lock_group(int group);

#endif /* GALAXY_WAYLAND_INTERNAL_H */
