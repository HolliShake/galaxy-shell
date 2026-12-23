/*
 * backend_wayland.c — the wlroots implementation of the backend
 * contract (Backend/, see Include/galaxy/backend.h and
 * Docs/BACKEND.md).
 *
 * GalaxyShell as a native Wayland compositor: this module boots the
 * wlroots server (display, backend, renderer, allocator, scene graph,
 * seat, xdg-shell, layer-shell, XWayland, screencopy) and implements
 * the GalaxyBackend vtable on top of it:
 *
 *   - connection: wlr_backend_autocreate + wl_display_add_socket_auto;
 *     the loop fd is the wl event loop's, so main.c's select() keeps
 *     driving the whole shell exactly as it drove the X socket
 *   - events: wlroots is callback-driven, so every pointer / key /
 *     surface / output callback is translated into a neutral
 *     GalaxyEvent and queued; pending()/next()/translate() drain the
 *     queue in the main loop's established order (UI first, WM second)
 *   - surfaces: backend_surface_* creates GalaxySurface records — a
 *     scene tree with a Cairo ARGB32 canvas wrapped in a CPU
 *     wlr_buffer (zero-copy: the canvas IS the buffer memory), which
 *     is exactly the "wl_shm buffer with no UI-code change" plan of
 *     Docs/BACKEND.md section 1
 *   - grabs: the compositor owns the seat, so key bindings, the modal
 *     pointer grab (the popover dismissal pattern) and the keyboard
 *     grab (launcher / lock / polkit) are all implemented directly —
 *     the lock-tolerant X11 grab semantics become "strip lock bits
 *     while matching", which is what the WM's find_bind() did anyway
 *   - outputs: the wlr output layout; the panel keeps spanning the
 *     screen exactly like it spanned the RandR screen
 *   - idle: the compositor sees every input event, so user-idle is a
 *     timestamp check (the XSync IDLETIME replacement)
 *   - XWayland: kept for legacy apps and the XEmbed tray host
 *     (Applets/tray.c connects its own Xlib Display to it and keeps
 *     the _NET_SYSTEM_TRAY selection; XSETTINGS is published there so
 *     nm-applet & friends follow the configured GTK theme)
 *
 * The stacking order mirrors the X11 root children: one flat shell
 * tree where backend_surface_raise() moves a node to the top, one
 * client tree per managed toplevel (the WM's frame decoration canvas
 * plus the client's surface tree), and the wallpaper below everything.
 */
#include "galaxy/galaxy.h"
#include "galaxy/backend.h"
#include "galaxy/wayland_internal.h"
#include "galaxy/default_config_value.h"

#include <wlr/backend.h>
#include <wlr/backend/session.h>
#include <wlr/backend/x11.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_method_v2.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard_group.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_text_input_v3.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <wlr/xwayland/xwayland.h>
#include <xkbcommon/xkbcommon-names.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <cairo/cairo.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <linux/input-event-codes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ================================================================== */
/* The server                                                          */
/* ================================================================== */

struct GalaxyServer {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wlr_backend *backend;
    struct wlr_renderer *renderer;
    struct wlr_allocator *allocator;
    struct wlr_compositor *compositor;

    struct wlr_scene *scene;
    struct wlr_scene_tree *tree_wallpaper;    /* the backdrop          */
    struct wlr_scene_tree *tree_clients;     /* managed toplevels     */
    struct wlr_scene_tree *tree_shell;       /* panel, dock, popovers */
    struct wlr_output_layout *layout;
    struct wl_list outputs;                  /* GalaxyOutputNode      */

    struct wlr_seat *seat;
    struct wlr_cursor *cursor;
    struct wlr_xcursor_manager *xcursors;
    struct wlr_keyboard_group *kbds;

    struct wlr_xdg_shell *xdg_shell;
    struct wlr_xwayland *xwayland;
    struct wlr_output_manager_v1 *output_manager;
    struct wlr_idle_notifier_v1 *idle_notifier;
    struct wlr_foreign_toplevel_manager_v1 *foreign_toplevel;
    struct wlr_ext_foreign_toplevel_list_v1 *ext_foreign_toplevel_list;

    struct {
        struct wl_listener new_output;
        struct wl_listener output_destroy;
        struct wl_listener layout_change;
        struct wl_listener new_input;
        struct wl_listener kbds_key;
        struct wl_listener kbds_mods;
        struct wl_listener cursor_motion;
        struct wl_listener cursor_motion_absolute;
        struct wl_listener cursor_button;
        struct wl_listener cursor_axis;
        struct wl_listener cursor_frame;
        struct wl_listener xdg_new_toplevel;
        struct wl_listener xdg_new_popup;
        struct wl_listener xdg_new_decoration;
        struct wl_listener xwayland_new_surface;
        struct wl_listener xwayland_ready;
    } on;
};

/* One managed output (headless, DRM or nested). */
typedef struct GalaxyOutputNode {
    struct wlr_output *output;
    struct wlr_scene_output *scene_output;
    struct wl_listener frame;
    struct wl_listener destroy;
    /* the size this node last re-fitted the shell for (the stale-repaint
     * guard in output_frame_notify); -1 = never seen */
    int last_width, last_height;
    struct wl_list link;
} GalaxyOutputNode;

static struct GalaxyServer S;

/* ================================================================== */
/* Globals the shell still shares (defined in Common/state.c; the     */
/* Xlib display now points at the XWayland connection for the tray)   */
/* ================================================================== */

/* ================================================================== */
/* The neutral event queue                                            */
/* ================================================================== */

/* wlroots is callback-driven; main.c is queue-driven.  Every input
 * and lifecycle callback pushes a neutral GalaxyEvent here and the
 * backend vtable's pending()/next()/translate() drain them in the
 * shell's established order: shell_dispatch() first, wm_dispatch()
 * second.  The queue is a growable ring; it never drops input. */
#define EQ_INIT_CAP 256
static GalaxyEvent *eq_ring;
static size_t eq_cap, eq_head, eq_count;

static void eq_push(const GalaxyEvent *ev)
{
    if (!ev || ev->type == GEV_NONE)
        return;
    if (eq_count == eq_cap) {                    /* grow the ring */
        size_t cap = eq_cap ? eq_cap * 2 : EQ_INIT_CAP;
        GalaxyEvent *ring = xmalloc(cap * sizeof *ring);
        for (size_t i = 0; i < eq_count; i++)
            ring[i] = eq_ring[(eq_head + i) % eq_cap];
        free(eq_ring);
        eq_ring = ring;
        eq_cap = cap;
        eq_head = 0;
    }
    eq_ring[(eq_head + eq_count) % eq_cap] = *ev;
    eq_count++;
}

/* ================================================================== */
/* Shell surfaces — the backend_surface_* implementation              */
/* ================================================================== */

#define SURFACE_MAX 192

static GalaxySurface *s_surfaces[SURFACE_MAX];
static GWindow s_next_handle = 0x10;      /* 0/None stays "no window" */

GalaxySurface *galaxy_surface_from_handle(GWindow w)
{
    if (w == 0)
        return nullptr;
    for (int i = 0; i < SURFACE_MAX; i++)
        if (s_surfaces[i] && s_surfaces[i]->handle == w)
            return s_surfaces[i];
    return nullptr;
}

/* The canvas layer's X11 query replacement. */
bool galaxy_surface_size(GWindow w, int *width, int *height)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s)
        return false;
    if (width) *width = s->width;
    if (height) *height = s->height;
    return true;
}

/* ---- the CPU buffer: the canvas memory is the wlr_buffer ---- */

typedef struct GalaxyCpuBuffer {
    struct wlr_buffer base;
    cairo_surface_t *canvas;
} GalaxyCpuBuffer;

static void cpu_buffer_destroy(struct wlr_buffer *b)
{
    free(b);
}

static bool cpu_begin_ptr(struct wlr_buffer *b, uint32_t flags,
                          void **data, uint32_t *format, size_t *stride)
{
    (void)flags;
    GalaxyCpuBuffer *buf = (GalaxyCpuBuffer *)b;
    cairo_surface_t *c = buf->canvas;
    if (!c || !cairo_image_surface_get_data(c))
        return false;
    *data = cairo_image_surface_get_data(c);
    *format = DRM_FORMAT_ARGB8888;
    *stride = (size_t)cairo_image_surface_get_stride(c);
    return true;
}

static void cpu_end_ptr(struct wlr_buffer *b) { (void)b; }

static const struct wlr_buffer_impl cpu_buffer_impl = {
    .destroy = cpu_buffer_destroy,
    .get_dmabuf = nullptr,
    .get_shm = nullptr,
    .begin_data_ptr_access = cpu_begin_ptr,
    .end_data_ptr_access = cpu_end_ptr,
};

static struct wlr_buffer *cpu_buffer_from_canvas(cairo_surface_t *canvas)
{
    GalaxyCpuBuffer *buf = xmalloc(sizeof *buf);
    wlr_buffer_init(&buf->base, &cpu_buffer_impl,
                    cairo_image_surface_get_width(canvas),
                    cairo_image_surface_get_height(canvas));
    buf->canvas = canvas;
    return &buf->base;
}

/* Create (or replace) a surface's canvas at the given size. */
static void surface_canvas_create(GalaxySurface *s, int width, int height)
{
    if (s->canvas && cairo_image_surface_get_width(s->canvas) == width &&
            cairo_image_surface_get_height(s->canvas) == height)
        return;
    if (s->canvas_cr)
        cairo_destroy(s->canvas_cr);
    if (s->buffer)
        wlr_buffer_drop(s->buffer);
    if (s->canvas)
        cairo_surface_destroy(s->canvas);
    s->canvas_cr = nullptr;
    s->buffer = nullptr;
    s->canvas = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                           width, height);
    if (cairo_surface_status(s->canvas) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s->canvas);
        s->canvas = nullptr;
        return;
    }
    s->canvas_cr = cairo_create(s->canvas);
    cairo_set_antialias(s->canvas_cr, CAIRO_ANTIALIAS_BEST);
    cairo_set_line_cap(s->canvas_cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(s->canvas_cr, CAIRO_LINE_JOIN_ROUND);
    s->buffer = cpu_buffer_from_canvas(s->canvas);
    if (s->node)
        wlr_scene_buffer_set_buffer(s->node, s->buffer);
}

static void surface_canvas_free(GalaxySurface *s)
{
    if (s->canvas_cr)
        cairo_destroy(s->canvas_cr);
    if (s->buffer)
        wlr_buffer_drop(s->buffer);
    if (s->canvas)
        cairo_surface_destroy(s->canvas);
    s->canvas_cr = nullptr;
    s->buffer = nullptr;
    s->canvas = nullptr;
}

cairo_t *galaxy_surface_context(GWindow w)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s || s->width < 1 || s->height < 1)
        return nullptr;
    surface_canvas_create(s, s->width, s->height);
    cairo_t *cr = s->canvas_cr;
    if (!cr)
        return nullptr;
    cairo_new_path(cr);
    cairo_identity_matrix(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    return cr;
}

/* The surface's own canvas (borrowed; null when never painted). */
cairo_surface_t *galaxy_surface_canvas(GWindow w)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    return s ? s->canvas : nullptr;
}

/* Flush the surface's direct-draw (galaxy_cairo_*) canvas to the
 * scene with the given damage rect (buffer-local). */
static void surface_flush(GalaxySurface *s, int dx, int dy, int dw, int dh)
{
    if (!s || !s->node || !s->buffer || !s->canvas)
        return;
    pixman_region32_t damage;
    pixman_region32_init_rect(&damage, dx, dy,
                              dw > 0 ? dw : s->width, dh > 0 ? dh : s->height);
    wlr_scene_buffer_set_buffer_with_damage(s->node, s->buffer, &damage);
    pixman_region32_fini(&damage);
}

void galaxy_surface_flush(GWindow w, int dx, int dy, int dw, int dh)
{
    surface_flush(galaxy_surface_from_handle(w), dx, dy, dw, dh);
}

void galaxy_surface_resize_canvas(GWindow w, int width, int height)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s || width < 1 || height < 1)
        return;
    if (s->width == width && s->height == height && s->canvas)
        return;
    s->width = width;
    s->height = height;
    if (s->canvas)                            /* recreate at new size */
        surface_canvas_create(s, width, height);
    surface_flush(s, 0, 0, width, height);
}

/* Flush the gdraw double buffer (Common/draw.c) into the surface's
 * scene canvas: the ARGB image is copied ONCE into the surface's own
 * canvas, which is the scene buffer's memory (the gdraw scale is
 * undone — the buffer was painted at scale, the canvas is 1:1). */
void galaxy_surface_blit(GWindow w, cairo_surface_t *buffer, double scale)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s || !buffer)
        return;
    surface_canvas_create(s, s->width, s->height);
    if (!s->canvas || !s->canvas_cr)
        return;
    cairo_save(s->canvas_cr);
    cairo_set_operator(s->canvas_cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_surface(s->canvas_cr, buffer, 0, 0);
    if (scale != 1.0)
        cairo_scale(s->canvas_cr, 1.0 / scale, 1.0 / scale);
    cairo_paint(s->canvas_cr);
    cairo_restore(s->canvas_cr);
    surface_flush(s, 0, 0, s->width, s->height);
}

/* ---- the surface API the UI modules call ---- */

/* Shared creator: <parent> is the tree the surface lives in (the
 * shell layer, or a client's frame tree). */
static GWindow surface_new(struct wlr_scene_tree *parent,
                           const GalaxySurfaceDesc *desc)
{
    if (!desc || !parent)
        return 0;
    int slot = -1;
    for (int i = 0; i < SURFACE_MAX; i++)
        if (!s_surfaces[i]) { slot = i; break; }
    if (slot < 0)
        return 0;

    GalaxySurface *s = xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->handle = ++s_next_handle;
    s->x = desc->x;
    s->y = desc->y;
    s->width = desc->width < 1 ? 1 : desc->width;
    s->height = desc->height < 1 ? 1 : desc->height;
    s->events = desc->events;
    s->glass = desc->glass;
    s->mapped = false;

    s->tree = wlr_scene_tree_create(parent);
    s->node = wlr_scene_buffer_create(s->tree, nullptr);
    wlr_scene_node_set_position(&s->tree->node, s->x, s->y);
    wlr_scene_node_set_enabled(&s->tree->node, false);

    /* the input tag: a hit on this node routes to the UI layer */
    s->tag = xmalloc(sizeof *s->tag);
    s->tag->kind = GALAXY_NODE_SHELL;
    s->tag->owner = s;
    s->node->node.data = s->tag;

    s_surfaces[slot] = s;
    return s->handle;
}

GWindow backend_surface_create(const GalaxySurfaceDesc *desc)
{
    return surface_new(S.tree_shell, desc);
}

/* A shell surface inside an arbitrary parent tree (the WM frames). */
GWindow galaxy_surface_create_in(struct wlr_scene_tree *parent,
                                  const GalaxySurfaceDesc *desc)
{
    return surface_new(parent, desc);
}

/* One tree per managed client, in the client layer (frames.c owns it). */
struct wlr_scene_tree *galaxy_clients_tree_at(Client *c)
{
    if (!c || !c->gal)
        return nullptr;
    if (!c->gal->tree)
        c->gal->tree = wlr_scene_tree_create(S.tree_clients);
    return c->gal->tree;
}

/* Re-tag a shell surface's buffer node as a client decoration, so a
 * press on the frame routes to frames.c instead of the UI layer. */
void galaxy_surface_set_deco(GWindow w, Client *c)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s || !s->tag)
        return;
    s->tag->kind = GALAXY_NODE_CLIENT_DECO;
    s->tag->owner = c;
}

/* The renderer/scene accessors the client glue needs. */
struct wlr_renderer *galaxy_backend_renderer(void)
{
    return S.renderer;
}

struct wlr_scene_tree *galaxy_clients_tree(void)
{
    return S.tree_clients;
}

/* The shell chrome layer (panel, dock, popovers — and the tray host). */
struct wlr_scene_tree *galaxy_shell_tree(void)
{
    return S.tree_shell;
}

/* A shell surface's own scene tree (the per-surface fade / animation
 * entry point the compositor's alpha list uses). */
struct wlr_scene_tree *galaxy_surface_tree(GWindow w)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    return s ? s->tree : nullptr;
}

void backend_surface_configure(GWindow w, int x, int y, int wd, int ht)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s)
        return;
    s->x = x;
    s->y = y;
    wlr_scene_node_set_position(&s->tree->node, x, y);
    if (wd < 1)
        wd = 1;
    if (ht < 1)
        ht = 1;
    if (wd != s->width || ht != s->height) {
        s->width = wd;
        s->height = ht;
        if (s->canvas)
            surface_canvas_create(s, wd, ht);
    }
}

void backend_surface_move(GWindow w, int x, int y)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s)
        return;
    s->x = x;
    s->y = y;
    wlr_scene_node_set_position(&s->tree->node, x, y);
}

void backend_surface_map(GWindow w)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s || s->mapped)
        return;
    s->mapped = true;
    wlr_scene_node_set_enabled(&s->tree->node, true);
    /* like an X11 map+expose: the first paint lands through the
     * module's expose handler */
    GalaxyEvent ev = {
        .type = GEV_EXPOSE,
        .window = w,
        .u.expose = { 0, 0, s->width, s->height },
    };
    eq_push(&ev);
}

void backend_surface_unmap(GWindow w)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s)
        return;
    s->mapped = false;
    wlr_scene_node_set_enabled(&s->tree->node, false);
}

void backend_surface_raise(GWindow w)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s)
        return;
    wlr_scene_node_raise_to_top(&s->tree->node);
}

void backend_surface_destroy(GWindow w)
{
    for (int i = 0; i < SURFACE_MAX; i++) {
        if (!s_surfaces[i] || s_surfaces[i]->handle != w)
            continue;
        GalaxySurface *s = s_surfaces[i];
        s_surfaces[i] = nullptr;
        surface_canvas_free(s);
        wlr_scene_node_destroy(&s->tree->node);
        free(s->tag);
        free(s);
        return;
    }
}

void backend_surface_input_region(GWindow w, const GalaxyRect *rects,
                                  int count)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s)
        return;
    s->click_through = (!rects || count <= 0);
    s->n_input_rects = 0;
    if (s->click_through)
        return;
    if (count > 16)
        count = 16;
    for (int i = 0; i < count; i++)
        s->input_rects[i] = rects[i];
    s->n_input_rects = count;
}

/* A shell surface accepts input only inside its registered rectangles
 * (the XShape input-region port) — or everywhere when none are set. */
static bool surface_accepts_input(GalaxySurface *s, int x, int y)
{
    if (s->click_through)
        return false;
    if (s->n_input_rects == 0)
        return x >= 0 && y >= 0 && x < s->width && y < s->height;
    for (int i = 0; i < s->n_input_rects; i++)
        if (x >= s->input_rects[i].x && y >= s->input_rects[i].y &&
                x < s->input_rects[i].x + s->input_rects[i].width &&
                y < s->input_rects[i].y + s->input_rects[i].height)
            return true;
    return false;
}

/* ================================================================== */
/* Node tagging                                                        */
/* ================================================================== */

void galaxy_node_tag(struct wlr_scene_node *node, enum GalaxyNodeKind kind,
                     void *owner)
{
    GalaxyNodeTag *tag = xmalloc(sizeof *tag);
    tag->kind = kind;
    tag->owner = owner;
    node->data = tag;
}

/* Node opacity for the fade / ghost animations: the scene buffer's
 * own opacity (trees have none; a client tree's buffer nodes get it
 * applied individually). */
void galaxy_node_set_opacity(struct wlr_scene_node *node, double opacity)
{
    if (!node || !S.scene)
        return;
    if (node->type == WLR_SCENE_NODE_BUFFER) {
        struct wlr_scene_buffer *buf = wlr_scene_buffer_from_node(node);
        float o = (float)opacity;
        if (o < 0.0f) o = 0.0f;
        if (o > 1.0f) o = 1.0f;
        wlr_scene_buffer_set_opacity(buf, o);
    }
}

double galaxy_node_get_opacity(struct wlr_scene_node *node)
{
    if (!node || node->type != WLR_SCENE_NODE_BUFFER)
        return 1.0;
    return (double)wlr_scene_buffer_from_node(node)->opacity;
}

/* Recursively apply an opacity to every buffer under a tree (the
 * per-client fade / ghost animations). */
static void node_opacity_walk(struct wlr_scene_node *node, double v)
{
    if (node->type == WLR_SCENE_NODE_BUFFER) {
        struct wlr_scene_buffer *buf = wlr_scene_buffer_from_node(node);
        wlr_scene_buffer_set_opacity(buf, (float)v);
    }
    if (node->type == WLR_SCENE_NODE_TREE) {
        struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
        struct wlr_scene_node *child;
        wl_list_for_each(child, &tree->children, link)
            node_opacity_walk(child, v);
    }
}

void galaxy_node_set_opacity_tree(struct wlr_scene_node *node, double v)
{
    if (!node)
        return;
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    node_opacity_walk(node, v);
}

struct wlr_scene_tree *galaxy_client_tree(GalaxyClientGal *gal)
{
    return gal ? gal->tree : nullptr;
}

/* The wallpaper layer (the backdrop canvas lives here). */
struct wlr_scene_tree *galaxy_wallpaper_tree(void)
{
    return S.tree_wallpaper;
}

/* The first output's refresh interval in microseconds (the animation
 * clock's frame budget), capped by [compositor] fps_cap when the user
 * set one (0 = the display rate).  Previously fps_cap was a dead key:
 * the Settings row existed but nothing consumed it. */
unsigned long long galaxy_refresh_interval_us(void)
{
    unsigned long long interval = 16688;        /* ~60 Hz default       */
    GalaxyOutputNode *node;
    wl_list_for_each(node, &S.outputs, link) {
        int32_t mhz = node->output->refresh;
        if (mhz > 1000)                   /* sane: below 1 kHz            */
            interval = (unsigned long long)1000000000ULL / (unsigned)mhz;
        break;
    }
    int cap = cfg_int("compositor.fps_cap", 0, 0, 240);
    if (cap > 0) {
        unsigned long long capped = 1000000ULL / (unsigned)cap;
        if (capped > interval)
            interval = capped;            /* a cap can only slow us down */
    }
    return interval;
}

/* Whole-surface opacity (the fade / ghost animations). */
void galaxy_surface_set_opacity(GWindow w, double opacity)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    if (!s)
        return;
    float o = (float)opacity;
    if (o < 0.0f) o = 0.0f;
    if (o > 1.0f) o = 1.0f;
    /* the surface's canvas node — plus any children (none today) */
    galaxy_node_set_opacity(&s->node->node, (double)o);
}

/* Stack one shell surface directly below another (the frost backdrop
 * sits under its glass surface, whatever else was raised meanwhile). */
void galaxy_surface_stack_below(GWindow w, GWindow anchor)
{
    GalaxySurface *s = galaxy_surface_from_handle(w);
    GalaxySurface *a = galaxy_surface_from_handle(anchor);
    if (!s || !a || !s->tree || !a->tree)
        return;
    if (s->tree->node.parent != a->tree->node.parent)
        return;                      /* different layers: leave it be   */
    wlr_scene_node_place_below(&s->tree->node, &a->tree->node);
}

/* Readback variant that can skip chosen shell surfaces (the frost
 * blurs the backdrop BEHIND its own glass surface, so both the glass
 * and the frost itself are excluded from the source). */
cairo_surface_t *galaxy_scene_readback_ex(int x, int y, int width,
                                          int height,
                                          bool (*skip)(GWindow, void *),
                                          void *user)
{
    if (width < 1 || height < 1)
        return nullptr;
    cairo_surface_t *out =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(out);
        return nullptr;
    }
    cairo_t *cr = cairo_create(out);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);

    cairo_surface_t *wp = wallpaper_readback();
    if (wp) {
        cairo_set_source_surface(cr, wp, -x, -y);
        cairo_paint(cr);
    }
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    Client *list[160];
    int n = 0;
    for (Client *c = g_clients; c && n < 160; c = c->next)
        list[n++] = c;
    for (int i = n - 1; i >= 0; i--) {
        Client *c = list[i];
        if (c->hidden || c->minimized)
            continue;
        cairo_surface_t *shot = compositor_client_preview(c, width, height);
        if (!shot)
            continue;
        cairo_save(cr);
        cairo_set_source_surface(cr, shot, c->x - x, c->y - y);
        cairo_rectangle(cr, c->x - x, c->y - y, c->w, c->h);
        cairo_clip(cr);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_destroy(shot);
    }

    /* THIS ROUND'S FIX (two parts).
     *
     * (a) The frost surfaces live in the WALLPAPER tree (their whole
     * point is to sit under everything else), so they must be painted
     * right after the wallpaper and BEFORE any client or glass —
     * previously the readback painted every s_surface in slot order
     * (creation order), so each frost landed ON TOP of the glass it
     * blurs for, smothering it; and frost surfaces were not in
     * tree_shell at all, so the fix below alone dropped them from
     * the composite entirely (no frost visible in screenshots).
     *
     * (b) Glass surfaces are painted in the tree_shell layer's REAL
     * stacking order (wl_list children = bottom-to-top; place_below
     * moves a node toward the head), matching the scene graph. */
    {
        /* frost first: every surface whose tree is NOT in tree_shell
         * (they were created into the wallpaper tree) */
        for (int i = 0; i < SURFACE_MAX; i++) {
            GalaxySurface *s = s_surfaces[i];
            if (!s || !s->canvas || !s->tree)
                continue;
            if (s->tree->node.parent == S.tree_shell)
                continue;               /* a glass: painted below */
            if (skip && skip(s->handle, user))
                continue;
            cairo_set_source_surface(cr, s->canvas, s->x - x, s->y - y);
            cairo_paint(cr);
        }

        /* then the glasses, in stacking order */
        int order[2 * SURFACE_MAX];
        int n_order = 0;
        for (struct wl_list *l = S.tree_shell->children.next;
                l != &S.tree_shell->children && n_order < 2 * SURFACE_MAX;
                l = l->next) {
            struct wlr_scene_node *node =
                wl_container_of(l, node, link);
            if (node->type != WLR_SCENE_NODE_TREE)
                continue;
            /* a GalaxySurface's tree owns one buffer node; find its
             * slot through the registered surfaces table (indices,
             * not pointers: s_surfaces is a pointer table) */
            int found = -1;
            for (int i = 0; i < SURFACE_MAX; i++) {
                if (s_surfaces[i] && s_surfaces[i]->tree &&
                        &s_surfaces[i]->tree->node == node) {
                    found = i;
                    break;
                }
            }
            if (found >= 0 && s_surfaces[found]->canvas)
                order[n_order++] = found;
        }

        for (int k = 0; k < n_order; k++) {
            GalaxySurface *s = s_surfaces[order[k]];
            if (!s || !s->canvas)
                continue;
            if (skip && skip(s->handle, user))
                continue;
            cairo_set_source_surface(cr, s->canvas, s->x - x, s->y - y);
            cairo_paint(cr);
        }
    }
    cairo_destroy(cr);
    return out;
}

/* ================================================================== */
/* Grabs                                                               */
/* ================================================================== */

/* Key bindings — the XGrabKey replacement.  The compositor sees every
 * key event, so a binding is a (mods, keysym) pair matched with the
 * lock bits stripped, exactly the semantics the X11 grab's 8 lock
 * combinations provided. */
#define BIND_MAX 160
static struct {
    unsigned mods;
    uint32_t keysym;
    bool active;
} s_binds[BIND_MAX];
static int s_nbinds;

static bool grab_key(unsigned mods, uint32_t keysym)
{
    if (s_nbinds >= BIND_MAX)
        return false;
    for (int i = 0; i < s_nbinds; i++)
        if (s_binds[i].keysym == keysym && s_binds[i].mods == mods)
            return s_binds[i].active = true;
    s_binds[s_nbinds].mods = mods;
    s_binds[s_nbinds].keysym = keysym;
    s_binds[s_nbinds].active = true;
    s_nbinds++;
    return true;                    /* every key is matchable here */
}

static void ungrab_key(unsigned mods, uint32_t keysym)
{
    for (int i = 0; i < s_nbinds; i++)
        if (s_binds[i].keysym == keysym && s_binds[i].mods == mods)
            s_binds[i].active = false;
}

static bool binding_matches(unsigned mods, uint32_t keysym)
{
    for (int i = 0; i < s_nbinds; i++)
        if (s_binds[i].active && s_binds[i].keysym == keysym &&
                s_binds[i].mods == mods)
            return true;
    return false;
}

/* Keyboard grab: the launcher / lock screen / polkit pattern — the
 * shell eats every key (nothing reaches the focused client). */
static bool s_keyboard_grab;

/* Pointer grab: the popover dismissal pattern — every press / release
 * / motion names the grabbing surface until released. */
static GWindow s_pointer_grab_surface;

static bool grab_keyboard(void)
{
    s_keyboard_grab = true;
    galaxy_seat_focus_clear();     /* clients stop receiving keys */
    return true;
}

static void ungrab_keyboard(void)
{
    s_keyboard_grab = false;
    wm_refocus_keyboard();         /* give the focus back (Window/wm.c) */
}

static bool grab_pointer(GWindow window, unsigned events)
{
    (void)events;
    if (window && !galaxy_surface_from_handle(window))
        return false;
    s_pointer_grab_surface = window;
    return true;
}

static void ungrab_pointer(void)
{
    s_pointer_grab_surface = 0;
}

/* Super+drag: the WM's move-any-window gesture. */
static unsigned s_super_button_mods = GMOD_SUPER;

static bool grab_button(unsigned button, unsigned mods)
{
    (void)button;
    s_super_button_mods = mods;
    return true;
}

/* ================================================================== */
/* Idle                                                                */
/* ================================================================== */

static unsigned long long s_last_input_ms;

static unsigned idle_seconds(void)
{
    if (!s_last_input_ms)
        return 0;
    unsigned long long now = now_ms();
    return s_last_input_ms >= now ? 0
        : (unsigned)((now - s_last_input_ms) / 1000);
}

/* ================================================================== */
/* Outputs                                                             */
/* ================================================================== */

/* Find the node whose output covers (x,y); null when the point lies in
 * no output (the pointer can sit in a layout hole while monitors are
 * being rearranged). */
static GalaxyOutputNode *output_node_at(int x, int y);

/* Fill the user's GalaxyOutput snapshot.  primary_hint: the output that
 * must be flagged primary (null = the first head is primary). */
static void outputs_fill(GalaxyOutput *out, int cap,
                         struct wlr_output *primary_hint);

/* Per-output HiDPI scale (see the definition below). */
static void outputs_apply_scale(void);

/* Live head count (the vtable's return value). */
static int count_outputs(void);

static void layout_update_globals(void)
{
    struct wlr_box box;
    wlr_output_layout_get_box(S.layout, nullptr, &box);
    if (box.width > 0 && box.height > 0) {
        sw = box.width;
        sh = box.height;
    }
    /* keep per-output scale in step with the layout (HiDPI, per head) */
    outputs_apply_scale();
}

/* Rebuild the configuration wlr-output-management advertises to
 * external clients (wlr-randr, wdisplays).  Called whenever the
 * layout changes — before this, the global existed but never sent
 * anything, so such clients saw an empty display set. */
void output_manager_publish(void)
{
    if (!S.output_manager)
        return;
    struct wlr_output_configuration_v1 *config =
        wlr_output_configuration_v1_create();
    GalaxyOutputNode *node;
    wl_list_for_each(node, &S.outputs, link) {
        struct wlr_output_configuration_head_v1 *head =
            wlr_output_configuration_head_v1_create(config, node->output);
        if (!head)
            continue;
        struct wlr_box box;
        wlr_output_layout_get_box(S.layout, node->output, &box);
        head->state.output = node->output;
        head->state.enabled = node->output->enabled;
        head->state.mode = node->output->current_mode;
        head->state.x = box.x;
        head->state.y = box.y;
        head->state.transform = node->output->transform;
        head->state.scale = node->output->scale;
        head->state.adaptive_sync_enabled =
            node->output->adaptive_sync_status ==
            WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    }
    wlr_output_manager_v1_set_configuration(S.output_manager, config);
}

/* Per-output HiDPI scale: [display] scale (100..300, percent) applied
 * to every head, or per-head overrides from [displays] scale_<name>.
 * The canvas scale hook (gdraw) already paints shell surfaces at
 * this factor; this pushes the same factor to the outputs so client
 * surfaces and shell surfaces agree. */
static void outputs_apply_scale(void)
{
    GalaxyOutputNode *node;
    wl_list_for_each(node, &S.outputs, link) {
        int pct = cfg_int("display.scale", 100, 100, 300);
        char key[64];
        if (node->output->name) {
            snprintf(key, sizeof key, "displays.scale_%s",
                     node->output->name);
            pct = cfg_int(key, pct, 100, 300);
        }
        float scale = (float)pct / 100.0f;
        if (scale < 1.0f)
            scale = 1.0f;
        if (node->output->scale > 0 && fabsf(node->output->scale - scale) < 0.01f)
            continue;                    /* unchanged */
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_scale(&state, scale);
        wlr_output_commit_state(node->output, &state);
        wlr_output_state_finish(&state);
    }
}

/* Find the node whose output covers (x,y); null when the point lies in
 * no output (the pointer can sit in a layout hole while monitors are
 * being rearranged). */
static GalaxyOutputNode *output_node_at(int x, int y)
{
    GalaxyOutputNode *node;
    wl_list_for_each(node, &S.outputs, link) {
        struct wlr_box box;
        wlr_output_layout_get_box(S.layout, node->output, &box);
        if (x >= box.x && x < box.x + box.width &&
            y >= box.y && y < box.y + box.height)
            return node;
    }
    return nullptr;
}

/* The output the pointer is on, or the fallback output (first).  This
 * is the per-output replacement the X11 port hardcoded away: geometry
 * decisions (fullscreen, maximize, snap, focus-follows workarea) are
 * made per monitor, not across the whole layout union. */
static GalaxyOutputNode *active_output_node(void)
{
    int px, py;
    if (galaxy_pointer_position(&px, &py)) {
        GalaxyOutputNode *node = output_node_at(px, py);
        if (node)
            return node;
    }
    GalaxyOutputNode *first;
    wl_list_for_each(first, &S.outputs, link)
        return first;                    /* pointer lost: the first head */
    return nullptr;
}

static int outputs(GalaxyOutput *out, int cap)
{
    /* [displays] primary = name — the configured primary output wins
     * over the default "first head" rule; unknown names keep the
     * first output primary so a stale config never breaks the UI. */
    const char *want = cfg_str("displays.primary", "");
    if (want && *want) {
        GalaxyOutputNode *hit = nullptr;
        wl_list_for_each(hit, &S.outputs, link) {
            if (!hit->output->name)
                continue;
            if (strcmp(hit->output->name, want) == 0) {
                outputs_fill(out, cap, hit->output);
                return count_outputs();
            }
        }
    }
    outputs_fill(out, cap, nullptr);
    return count_outputs();
}

/* Live head count (the vtable's return value). */
static int count_outputs(void)
{
    int n = 0;
    GalaxyOutputNode *node;
    wl_list_for_each(node, &S.outputs, link)
        n++;
    return n;
}

/* Fill the user's GalaxyOutput snapshot.  primary_hint: the output that
 * must be flagged primary (null = the first head is primary). */
static void outputs_fill(GalaxyOutput *out, int cap,
                         struct wlr_output *primary_hint)
{
    int n = 0;
    bool filled_primary = false;
    GalaxyOutputNode *node;
    wl_list_for_each(node, &S.outputs, link) {
        if (out && n < cap) {
            struct wlr_output *o = node->output;
            struct wlr_box box;
            wlr_output_layout_get_box(S.layout, o, &box);
            memset(&out[n], 0, sizeof out[n]);
            snprintf(out[n].name, sizeof out[n].name, "%s",
                     o->name ? o->name : "OUTPUT");
            out[n].x = box.x;
            out[n].y = box.y;
            out[n].width = box.width;
            out[n].height = box.height;
            out[n].primary = primary_hint ? (o == primary_hint)
                                          : (n == 0);
            if (out[n].primary)
                filled_primary = true;
        }
        n++;
    }
    if (n == 0 && out && cap > 0) {           /* never report nothing */
        memset(&out[0], 0, sizeof out[0]);
        snprintf(out[0].name, sizeof out[0].name, "HEADLESS-0");
        out[0].x = 0;
        out[0].y = 0;
        out[0].width = sw;
        out[0].height = sh;
        out[0].primary = true;
        return;
    }
    /* a primary hint that vanished mid-arrange: first stays primary */
    (void)filled_primary;
}

/* The box of the active output (the one under the pointer; first head
 * as the fallback).  Written into *x..*h; falls back to the whole
 * screen when no output exists. */
static void active_output_box(int *x, int *y, int *w, int *h)
{
    GalaxyOutputNode *node = active_output_node();
    if (node) {
        struct wlr_box box;
        wlr_output_layout_get_box(S.layout, node->output, &box);
        if (box.width > 0 && box.height > 0) {
            if (x) *x = box.x;
            if (y) *y = box.y;
            if (w) *w = box.width;
            if (h) *h = box.height;
            return;
        }
    }
    if (x) *x = 0;
    if (y) *y = 0;
    if (w) *w = sw;
    if (h) *h = sh;
}

/*
 * Enable/disable an output through the commit-state API (wlroots 0.17+).
 */
static void output_set_enabled(struct wlr_output *output, bool enabled)
{
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, enabled);
    if (enabled) {
        if (!output->current_mode && !wl_list_empty(&output->modes)) {
            struct wlr_output_mode *mode =
                wl_container_of(output->modes.next, mode, link);
            wlr_output_state_set_mode(&state, mode);
        }
    }
    wlr_output_commit_state(output, &state);
    wlr_output_state_finish(&state);
}

/*
 * galaxy_output_arrange() — apply one of the display dialog's answers
 * directly on the wlr output layout (the xrandr CLI replacement):
 * DLG 1 = mirror the new output onto the first, 2 = extend it right
 * of the union's right edge, 3 = primary only (disable it).
 * Every path ends in output_manager_publish() so external
 * wlr-output-management clients (wlr-randr, wdisplays) learn the
 * new layout too.
 */
void galaxy_output_arrange(int choice, const char *extra_name, int count,
                           const GalaxyOutput *outputs)
{
    if (!extra_name || !outputs)
        return;
    struct wlr_output *extra = nullptr, *primary = nullptr;
    GalaxyOutputNode *node;
    wl_list_for_each(node, &S.outputs, link) {
        if (!node->output->name)
            continue;
        if (strcmp(node->output->name, extra_name) == 0) {
            extra = node->output;
            continue;
        }
        if (!primary)
            primary = node->output;
    }
    (void)count;
    (void)outputs;
    if (!extra)
        return;

    if (!primary) {                       /* only one output: enable it */
        output_set_enabled(extra, true);
        wlr_output_layout_add_auto(S.layout, extra);
    } else if (choice == 3) {             /* primary only: disable it */
        wlr_output_layout_remove(S.layout, extra);
        output_set_enabled(extra, false);
    } else if (choice == 2) {             /* extend to the right edge */
        int right_edge = 0;
        GalaxyOutputNode *n2;
        wl_list_for_each(n2, &S.outputs, link) {
            if (n2->output == extra)
                continue;
            struct wlr_box box;
            wlr_output_layout_get_box(S.layout, n2->output, &box);
            if (box.x + box.width > right_edge)
                right_edge = box.x + box.width;
        }
        output_set_enabled(extra, true);
        wlr_output_layout_add(S.layout, extra, right_edge, 0);
    } else {                              /* mirror: the primary's spot */
        output_set_enabled(extra, true);
        struct wlr_box box;
        wlr_output_layout_get_box(S.layout, primary, &box);
        wlr_output_layout_add(S.layout, extra, box.x, box.y);
    }
    output_manager_publish();
}

void galaxy_output_primary_box(int *x, int *y, int *w, int *h)
{
    /* the ACTIVE output (under the pointer, first head as fallback):
     * fullscreen on the monitor the window is on, not across the
     * whole layout union — the fix for fullscreen spanning two heads */
    active_output_box(x, y, w, h);
}

/*
 * galaxy_output_box_at() — the output whose bounds contain (x, y).
 * Returns false (and the active output's box as a fallback) when the
 * point is on no output.  This is the STABLE geometry resolver: it
 * keys on a WINDOW's own center instead of the pointer, so a tile
 * layout does not re-flow just because the mouse crossed monitors
 * (wm_workarea/wm_set_maximized/wm_snap route through it — the
 * pointer-driven active_output_box kept the tiling "jumping" between
 * heads, the wm_arrange() instability report).
 */
bool galaxy_output_box_at(int x, int y, int *ox, int *oy, int *ow, int *oh)
{
    GalaxyOutputNode *node = output_node_at(x, y);
    if (node) {
        struct wlr_box box;
        wlr_output_layout_get_box(S.layout, node->output, &box);
        if (box.width > 0 && box.height > 0) {
            if (ox) *ox = box.x;
            if (oy) *oy = box.y;
            if (ow) *ow = box.width;
            if (oh) *oh = box.height;
            return true;
        }
    }
    active_output_box(ox, oy, ow, oh);
    return false;
}

void galaxy_screen_size(int *w, int *h)
{
    if (w) *w = sw;
    if (h) *h = sh;
}

void galaxy_output_damage(int x, int y, int w, int h)
{
    /* the scene tracks damage itself; retained for the effects that
     * need to know a region changed (the wallpaper animator) */
    (void)x; (void)y; (void)w; (void)h;
}

/* ================================================================== */
/* Frame scheduling / rendering                                       */
/* ================================================================== */

/* defined below: the nested-X11 full-screen modeset driver */
static void galaxy_x11_fill_screens(void);

static void output_frame_notify(struct wl_listener *listener, void *data)
{
    (void)data;
    GalaxyOutputNode *node = wl_container_of(listener, node, frame);
    struct wlr_output *output = node->output;
    if (!output->enabled)
        return;

    /* STALE-REPAINT guard (report [6], nested X11): the X11 backend
     * reports an externally resized window through
     * wlr_output_update_custom_mode(), which in wlroots 0.18 emits NO
     * signal the output layout listens to — the layout's change event
     * never fires, sw/sh keep the old values and the shell keeps
     * painting its old geometry into the new window forever.  This
     * runs per frame and costs two integer compares: when the output's
     * size no longer matches what this node last saw, run the exact
     * re-fit the layout change does.  (The DRM backend cannot get
     * here with a size change — its modesets go through our state
     * commits — so this is effectively X11-only.) */
    if (output->width != node->last_width || output->height != node->last_height) {
        node->last_width = output->width;
        node->last_height = output->height;
        layout_update_globals();
        wallpaper_resize();
        panel_resize();
        taskbar_update();
        GalaxyEvent ev = { .type = GEV_OUTPUT_CHANGE };
        eq_push(&ev);
        /* a size change on an X11 output is an external resize of the
         * nested window: re-assert full-screen coverage */
        if (wlr_output_is_x11(output))
            galaxy_x11_fill_screens();
    }

    struct wlr_output_state state;
    wlr_output_state_init(&state);
    if (wlr_scene_output_build_state(node->scene_output, &state, nullptr))
        wlr_output_commit_state(output, &state);
    wlr_output_state_finish(&state);

    /* clients draw their next frame only after this callback */
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    wlr_scene_output_send_frame_done(node->scene_output, &now);
}

static void output_destroy_notify(struct wl_listener *listener, void *data);

/* ---- nested X11 backend: fill the whole host screen ----------------
 *
 * galaxy-session under an X session (a DM that hands the session an X
 * server, or a user running the shell nested) boots the wlr X11
 * backend: ONE output whose X window defaults to 1024x768 — on a
 * 1920x1080 screen the shell then "does not occupy the whole screen"
 * (report [2]).  The X11 backend's output has no modes and ignores
 * mode state, so the fix is direct: measure the HOST screen through a
 * private Xlib connection of our own and resize the backend's X window
 * (found by its title) to the full screen with an EWMH fullscreen
 * request on top.  All best-effort: inside a WM the window manager
 * may veto the fullscreen; the resize still sticks.
 */

/* wlroots ships wlr_x11_output_set_title in <wlr/backend/x11.h>; the
 * window search uses _NET_WM_NAME because that is the property it sets. */
/* Fetch _NET_WM_NAME (what wlr_x11_output_set_title actually sets —
 * XFetchName only reads WM_NAME, which wlroots never writes). */
static bool x11_window_named(Display *host, Window w, const char *want)
{
    Atom net_wm_name = XInternAtom(host, "_NET_WM_NAME", False);
    if (!net_wm_name)
        return false;
    XTextProperty tp;
    if (XGetTextProperty(host, w, &tp, net_wm_name) && tp.nitems &&
            tp.value) {
        bool hit = strcmp((const char *)tp.value, want) == 0;
        XFree(tp.value);
        return hit;
    }
    return false;
}

static void x11_fullscreen_host(void)
{
    Display *host = XOpenDisplay(nullptr);   /* the backend's own host */
    if (!host)
        return;
    xtrap_push();                     /* best-effort: errors are silent */

    int screen = DefaultScreen(host);
    int sw_host = DisplayWidth(host, screen);
    int sh_host = DisplayHeight(host, screen);

    /* The backend's output window is recognisable by the title we set
     * on it (top-level child of the host root).  The title travels on
     * the BACKEND's connection, which may not have flushed yet when we
     * look — so try a few times with a short wait before giving up. */
    Window found = None;
    for (int attempt = 0; attempt < 40 && found == None; attempt++) {
        if (attempt) {
            XSync(host, False);      /* also lets the title request land */
            usleep(80 * 1000);
        }
        Window root = RootWindow(host, screen), parent;
        Window *kids = nullptr;
        unsigned nkids = 0;
        if (XQueryTree(host, root, &root, &parent, &kids, &nkids)) {
            for (unsigned i = 0; i < nkids && found == None; i++) {
                if (x11_window_named(host, kids[i], "GalaxyShell"))
                    found = kids[i];
            }
            /* a WM-less host root with exactly ONE child is us — the
             * title may not have been flushed yet (wlroots posts it on
             * its own xcb connection, flushed with the first frame) */
            if (found == None && nkids == 1)
                found = kids[0];
            XFree(kids);
        }
    }

    if (found != None) {
        XResizeWindow(host, found, (unsigned)sw_host, (unsigned)sh_host);
        /* EWMH fullscreen so a running WM drops any decorations and
         * raises it above everything else */
        Atom wm_state = XInternAtom(host, "_NET_WM_STATE", False);
        Atom fullscreen =
            XInternAtom(host, "_NET_WM_STATE_FULLSCREEN", False);
        if (wm_state && fullscreen) {
            XClientMessageEvent msg = { 0 };
            msg.type = ClientMessage;
            msg.window = found;
            msg.message_type = wm_state;
            msg.format = 32;
            msg.data.l[0] = 1 /* _NET_WM_STATE_ADD */;
            msg.data.l[1] = (long)fullscreen;
            msg.data.l[2] = 0;
            XSendEvent(host, RootWindow(host, screen), False,
                       SubstructureRedirectMask | SubstructureNotifyMask,
                       (XEvent *)&msg);
        }
    }
    XSync(host, False);
    xtrap_pop();
    XCloseDisplay(host);
}

/*
 * galaxy_x11_fill_screens() — after the backend started, make every
 * X11-backend output cover the whole host screen.  wlroots' X11
 * backend understands a committed CUSTOM MODE as "resize the nested
 * window" (that is how it resizes on its own), so the modeset goes
 * through the normal output state commit; the EWMH fullscreen request
 * rides on top so a running host WM drops decorations.  The host's
 * screen size comes from a private Xlib connection of our own.
 *
 * Runs once from wl_connect() after the outputs are up (a commit before
 * backend start would fail), and again from the stale-repaint guard in
 * output_frame_notify() when an EXTERNAL resize left the output size
 * unchanged (see the guard comment there).
 */
static void galaxy_x11_fill_screens(void)
{
    /* DISPLAY may be our own XWayland, which cannot answer until the
     * event loop runs. Only touch X when an output is actually nested. */
    bool nested_x11 = false;
    GalaxyOutputNode *probe;
    wl_list_for_each(probe, &S.outputs, link)
        if (wlr_output_is_x11(probe->output))
            nested_x11 = true;
    if (!nested_x11)
        return;
    Display *host = XOpenDisplay(nullptr);
    if (!host)
        return;
    xtrap_push();
    int screen = DefaultScreen(host);
    int sw_host = DisplayWidth(host, screen);
    int sh_host = DisplayHeight(host, screen);
    XCloseDisplay(host);
    xtrap_pop();

    GalaxyOutputNode *node;
    wl_list_for_each(node, &S.outputs, link) {
        struct wlr_output *output = node->output;
        if (!wlr_output_is_x11(output))
            continue;
        if (output->width == sw_host && output->height == sh_host)
            continue;               /* already the full screen      */
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_custom_mode(&state, sw_host, sh_host, 0);
        if (!wlr_output_commit_state(output, &state))
            wlr_log(WLR_ERROR, "cannot resize the nested X11 output "
                     "%s to the host screen %dx%d",
                     output->name ? output->name : "?", sw_host, sh_host);
        wlr_output_state_finish(&state);
        node->last_width = -1;         /* re-fit at the next frame */
    }
    x11_fullscreen_host();          /* EWMH fullscreen, best-effort */
}

static void output_add(struct wlr_output *output)
{
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    if (!wl_list_empty(&output->modes)) {
        struct wlr_output_mode *mode =
            wl_container_of(output->modes.prev, mode, link);
        wlr_output_state_set_mode(&state, mode);
    }
    wlr_output_state_set_enabled(&state, true);
    wlr_output_commit_state(output, &state);
    wlr_output_state_finish(&state);

    /* the nested X11 window gets its identity here; the full-screen
     * modeset itself runs from wl_connect once the backend started
     * (see galaxy_x11_fill_screens below) */
    if (wlr_output_is_x11(output))
        wlr_x11_output_set_title(output, "GalaxyShell");

    wlr_output_create_global(output, S.display);

    /* attach the renderer/allocator to this output (scene output and
     * software-cursor buffers both require output->renderer) */
    if (S.renderer && S.allocator &&
            !wlr_output_init_render(output, S.allocator, S.renderer)) {
        wlr_log(WLR_ERROR, "cannot attach renderer to output %s",
                output->name ? output->name : "?");
    }

    wlr_output_layout_add_auto(S.layout, output);

    GalaxyOutputNode *node = xmalloc(sizeof *node);
    node->output = output;
    node->last_width = -1;
    node->last_height = -1;
    node->frame.notify = output_frame_notify;
    wl_signal_add(&output->events.frame, &node->frame);
    node->destroy.notify = output_destroy_notify;
    wl_signal_add(&output->events.destroy, &node->destroy);
    node->scene_output = wlr_scene_output_create(S.scene, output);
    wl_list_insert(&S.outputs, &node->link);

    layout_update_globals();
    wallpaper_resize();                 /* the backdrop follows      */
    panel_resize();                     /* the bar re-fits           */
    output_manager_publish();
    taskbar_update();                   /* the dock re-centers       */

    GalaxyEvent ev = { .type = GEV_OUTPUT_CHANGE };
    eq_push(&ev);
}

static void output_remove(struct wlr_output *output)
{
    GalaxyOutputNode *node, *tmp;
    wl_list_for_each_safe(node, tmp, &S.outputs, link) {
        if (node->output != output)
            continue;
        wl_list_remove(&node->link);
        wl_list_remove(&node->frame.link);
        wl_list_remove(&node->destroy.link);
        wlr_scene_output_destroy(node->scene_output);
        free(node);
        break;
    }
    wlr_output_layout_remove(S.layout, output);
    layout_update_globals();
    wallpaper_resize();
    panel_resize();                     /* the bar re-fits (was missing) */
    output_manager_publish();
    GalaxyEvent ev = { .type = GEV_OUTPUT_CHANGE };
    eq_push(&ev);
}

static void output_destroy_notify(struct wl_listener *listener, void *data)
{
    (void)data;
    GalaxyOutputNode *node = wl_container_of(listener, node, destroy);
    output_remove(node->output);
}

static void new_output_notify(struct wl_listener *listener, void *data)
{
    (void)listener;
    output_add((struct wlr_output *)data);
}

/* The layout changed (a head moved, was added or removed by anyone —
 * us, wlr-randr, a compositor-internal arrange).  Re-derive the
 * globals, re-fit the shell surfaces, tell output-management clients
 * and push the neutral event so main.c re-enumerates. */
static void layout_change_notify(struct wl_listener *listener, void *data)
{
    (void)listener;
    (void)data;
    layout_update_globals();
    wallpaper_resize();
    panel_resize();
    taskbar_update();
    output_manager_publish();
    GalaxyEvent ev = { .type = GEV_OUTPUT_CHANGE };
    eq_push(&ev);
}

/* ================================================================== */
/* Keyboard routing                                                    */
/* ================================================================== */

/* Map an xkb modifier state onto the X11-style GMOD_* bits the shell
 * speaks (the documented contract: GMOD_* deliberately match X11). */
static unsigned xkb_mods_to_gmods(struct xkb_state *state)
{
    unsigned mods = 0;
    if (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_SHIFT,
                                     XKB_STATE_MODS_EFFECTIVE))
        mods |= GMOD_SHIFT;
    if (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CAPS,
                                     XKB_STATE_MODS_EFFECTIVE))
        mods |= GMOD_LOCK;
    if (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL,
                                     XKB_STATE_MODS_EFFECTIVE))
        mods |= GMOD_CONTROL;
    if (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_ALT,
                                     XKB_STATE_MODS_EFFECTIVE))
        mods |= GMOD_ALT;
    if (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_LOGO,
                                     XKB_STATE_MODS_EFFECTIVE))
        mods |= GMOD_SUPER;
    return mods;
}

static bool key_is_binding(xkb_keysym_t sym, unsigned gmods)
{
    unsigned stripped = gmods & ~GMOD_LOCK;
    if (binding_matches(stripped, (uint32_t)sym))
        return true;
    xkb_keysym_t lower = xkb_keysym_to_lower(sym);
    return lower != sym && binding_matches(stripped, (uint32_t)lower);
}

/* Keys whose press the shell consumed (a binding or a grab): their
 * release never leaks to a client — the X11 passive-grab behavior. */
#define CONSUMED_MAX 32
static uint32_t s_consumed_press[CONSUMED_MAX];
static int s_n_consumed;

static void consumed_add(uint32_t key)
{
    if (s_n_consumed < CONSUMED_MAX)
        s_consumed_press[s_n_consumed++] = key;
}

static bool consumed_take(uint32_t key)
{
    for (int i = 0; i < s_n_consumed; i++)
        if (s_consumed_press[i] == key) {
            s_consumed_press[i] = s_consumed_press[--s_n_consumed];
            return true;
        }
    return false;
}

static struct wlr_session *s_session;

static void kbds_key_notify(struct wl_listener *listener, void *data)
{
    (void)listener;
    struct wlr_keyboard_key_event *event = data;
    struct wlr_keyboard *kb = &S.kbds->keyboard;
    struct xkb_state *state = kb->xkb_state;

    s_last_input_ms = now_ms();
    if (S.idle_notifier)
        wlr_idle_notifier_v1_notify_activity(S.idle_notifier, S.seat);

    xkb_keysym_t sym = xkb_state_key_get_one_sym(state, event->keycode + 8);
    uint32_t unicode = xkb_state_key_get_utf32(state, event->keycode + 8);
    unsigned mods = xkb_mods_to_gmods(state);

    GalaxyEvent ev = {
        .type = event->state == WL_KEYBOARD_KEY_STATE_PRESSED
            ? GEV_KEY_PRESS : GEV_KEY_RELEASE,
        .window = 0,
    };
    ev.u.key = (GalaxyKeyEvent){
        .window = 0,
        .keysym = (uint32_t)sym,
        .unicode = (mods & GMOD_CONTROL) ? 0 : unicode,
        .modifiers = mods,
    };

    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED &&
            sym >= XKB_KEY_XF86Switch_VT_1 &&
            sym <= XKB_KEY_XF86Switch_VT_12) {
        if (s_session)
            wlr_session_change_vt(s_session,
                                  sym - XKB_KEY_XF86Switch_VT_1 + 1);
        consumed_add(event->keycode);
        return;
    }

    if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        /* the keyboard grab (launcher / lock / polkit / alt-tab):
         * everything goes to the shell, nothing to clients */
        bool consumed = s_keyboard_grab || key_is_binding(sym, mods);
        if (consumed) {
            eq_push(&ev);
            consumed_add(event->keycode);
            return;
        }
        /* pass through to the focused client */
        if (!s_keyboard_grab)
            wlr_seat_keyboard_notify_key(S.seat, event->time_msec,
                                         event->keycode, event->state);
        return;
    }

    /* key release: the shell always sees releases (alt-tab commits on
     * Super release); a press the shell consumed never leaks on. */
    eq_push(&ev);
    if (!consumed_take(event->keycode) && !s_keyboard_grab)
        wlr_seat_keyboard_notify_key(S.seat, event->time_msec,
                                     event->keycode, event->state);
}

static void kbds_mods_notify(struct wl_listener *listener, void *data)
{
    (void)listener;
    struct wlr_keyboard *kb = data;
    s_last_input_ms = now_ms();
    if (S.idle_notifier)
        wlr_idle_notifier_v1_notify_activity(S.idle_notifier, S.seat);
    if (!s_keyboard_grab)
        wlr_seat_keyboard_notify_modifiers(S.seat, &kb->modifiers);
}

/* Keyboard layout groups (Applets/kbd.c): the compositor-side xkb
 * keymap's group names, replacing the XKB extension property read. */
int galaxy_kbd_group_count(void)
{
    struct xkb_keymap *km = S.kbds ? S.kbds->keyboard.keymap : nullptr;
    if (!km)
        return 0;
    return xkb_keymap_num_layouts(km);
}

const char *galaxy_kbd_group_name(int index)
{
    struct xkb_keymap *km = S.kbds ? S.kbds->keyboard.keymap : nullptr;
    if (!km || index < 0 || (unsigned)index >= xkb_keymap_num_layouts(km))
        return nullptr;
    return xkb_keymap_layout_get_name(km, index);
}

int galaxy_kbd_group_current(void)
{
    struct xkb_state *st = S.kbds ? S.kbds->keyboard.xkb_state : nullptr;
    if (!st)
        return 0;
    return (int)(xkb_state_serialize_layout(st,
                XKB_STATE_LAYOUT_DEPRESSED) & 0xff);
}

/* Lock the keyboard group (the XkbLockGroup port). */
void galaxy_kbd_lock_group(int group)
{
    struct xkb_state *st = S.kbds ? S.kbds->keyboard.xkb_state : nullptr;
    struct xkb_keymap *km = S.kbds ? S.kbds->keyboard.keymap : nullptr;
    if (!st || !km || group < 0 || (unsigned)group >= xkb_keymap_num_layouts(km))
        return;
    /* group index -> group name -> group lock through the keymap state:
     * xkbcommon locks a group by updating every locked modifier mask;
     * the keyboard group's state drives what our clients receive. */
    xkb_state_update_mask(st,
        xkb_state_serialize_mods(st, XKB_STATE_MODS_DEPRESSED),
        xkb_state_serialize_mods(st, XKB_STATE_MODS_LATCHED),
        xkb_state_serialize_mods(st, XKB_STATE_MODS_LOCKED),
        0, 0, (uint32_t)group);
}

/* ================================================================== */
/* Pointer routing                                                     */
/* ================================================================== */

/* Frame drags own every pointer event until release (frames.c). */
static bool s_frame_drag;

void galaxy_begin_frame_drag(void) { s_frame_drag = true; }
void galaxy_end_frame_drag(void)   { s_frame_drag = false; }
bool galaxy_frame_drag_active(void) { return s_frame_drag; }

/* Seat pointer state we keep for pass-through. */
static struct wlr_surface *s_pointer_focus;

static void seat_pointer_focus(struct wlr_surface *surface, int sx, int sy)
{
    if (s_pointer_focus == surface) {
        if (surface)
            wlr_seat_pointer_notify_motion(S.seat, 0, sx, sy);
        return;
    }
    if (s_pointer_focus)
        wlr_seat_pointer_notify_clear_focus(S.seat);
    s_pointer_focus = nullptr;
    if (surface) {
        wlr_seat_pointer_notify_enter(S.seat, surface, sx, sy);
        s_pointer_focus = surface;
    }
}

/* Find what is under the global pointer: a shell surface, a client
 * decoration (frame) or client content. */
typedef struct {
    enum GalaxyNodeKind kind;
    GalaxySurface *shell;
    Client *client;                 /* decoration or content owner    */
    struct wlr_surface *pass;       /* client content (pass-through)  */
    int local_x, local_y;           /* inside the found surface       */
} GalaxyHit;

static GalaxyHit hit_test(int x, int y)
{
    GalaxyHit hit = { .kind = GALAXY_NODE_NONE };
    double sx = 0, sy = 0;
    struct wlr_scene_node *node =
        wlr_scene_node_at(&S.scene->tree.node, x, y, &sx, &sy);
    if (!node)
        return hit;

    GalaxyNodeTag *tag = node->data;
    if (!tag)
        return hit;

    switch (tag->kind) {
    case GALAXY_NODE_SHELL: {
        GalaxySurface *s = tag->owner;
        if (surface_accepts_input(s, (int)sx, (int)sy)) {
            hit.kind = GALAXY_NODE_SHELL;
            hit.shell = s;
            hit.local_x = (int)sx;
            hit.local_y = (int)sy;
        }
        break;
    }
    case GALAXY_NODE_CLIENT_DECO: {
        Client *c = tag->owner;
        hit.kind = GALAXY_NODE_CLIENT_DECO;
        hit.client = c;
        hit.local_x = (int)(sx + node->x);
        hit.local_y = (int)(sy + node->y);
        break;
    }
    case GALAXY_NODE_CLIENT_CONTENT: {
        Client *c = tag->owner;
        hit.kind = GALAXY_NODE_CLIENT_CONTENT;
        hit.client = c;
        hit.local_x = (int)sx;
        hit.local_y = (int)sy;
        struct wlr_scene_surface *scene_surf =
            wlr_scene_surface_try_from_buffer(
                wlr_scene_buffer_from_node(node));
        if (scene_surf)
            hit.pass = scene_surf->surface;
        break;
    }
    default:
        break;
    }
    return hit;
}

static void push_pointer(GalaxyEventType type, GWindow window, int x,
                         int y, int rx, int ry, unsigned button,
                         unsigned mods)
{
    GalaxyEvent ev = { .type = type, .window = window };
    ev.u.pointer = (GalaxyPointerEvent){
        .window = window, .x = x, .y = y,
        .root_x = rx, .root_y = ry,
        .button = button, .modifiers = mods,
    };
    eq_push(&ev);
}

/* Track shell-surface enter/leave so the panel's hover glow works. */
static GWindow s_hover_shell_surface;

static void pointer_hover_update(GalaxyHit *hit)
{
    GWindow now = hit->kind == GALAXY_NODE_SHELL && hit->shell
        ? hit->shell->handle : 0;
    if (now == s_hover_shell_surface)
        return;
    if (s_hover_shell_surface)
        push_pointer(GEV_POINTER_LEAVE, s_hover_shell_surface, 0, 0,
                     (int)S.cursor->x, (int)S.cursor->y, 0, 0);
    s_hover_shell_surface = 0;
    if (now) {
        push_pointer(GEV_POINTER_ENTER, now, hit->local_x, hit->local_y,
                     (int)S.cursor->x, (int)S.cursor->y, 0, 0);
        s_hover_shell_surface = now;
    }
}

static unsigned axis_button_for(int32_t discrete)
{
    return discrete > 0 ? GBUTTON_WHEEL_DN : GBUTTON_WHEEL_UP;
}

static unsigned pointer_gmods(void)
{
    struct xkb_state *state = S.kbds ? S.kbds->keyboard.xkb_state : nullptr;
    return state ? xkb_mods_to_gmods(state) : 0;
}

static void cursor_motion_common(int x, int y)
{
    s_last_input_ms = now_ms();
    if (S.idle_notifier)
        wlr_idle_notifier_v1_notify_activity(S.idle_notifier, S.seat);

    /* an active frame drag (move/resize) owns the motion */
    if (s_frame_drag) {
        wm_pointer_drag_motion(x, y);           /* Window/frames.c    */
        return;
    }

    /* the modal popover grab: every motion names the grab surface */
    if (s_pointer_grab_surface) {
        GalaxySurface *g = galaxy_surface_from_handle(s_pointer_grab_surface);
        if (g) {
            push_pointer(GEV_POINTER_MOTION, g->handle,
                         x - g->x, y - g->y, x, y, 0, pointer_gmods());
            return;
        }
        s_pointer_grab_surface = 0;
    }

    GalaxyHit hit = hit_test(x, y);
    pointer_hover_update(&hit);

    if (hit.kind == GALAXY_NODE_SHELL) {
        push_pointer(GEV_POINTER_MOTION, hit.shell->handle,
                     hit.local_x, hit.local_y, x, y, 0, pointer_gmods());
        seat_pointer_focus(nullptr, 0, 0);
    } else if (hit.kind == GALAXY_NODE_CLIENT_CONTENT && hit.pass) {
        seat_pointer_focus(hit.pass, hit.local_x, hit.local_y);
        wlr_seat_pointer_notify_motion(S.seat, 0, hit.local_x, hit.local_y);
    } else {
        seat_pointer_focus(nullptr, 0, 0);
        if (hit.kind == GALAXY_NODE_CLIENT_DECO)
            wm_pointer_hover_frame(hit.client, hit.local_x, hit.local_y);
        else
            wm_pointer_hover_frame(nullptr, -1, -1);
    }
}

static void cursor_motion_notify(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_pointer_motion_event *event = data;
    wlr_cursor_move(S.cursor, &event->pointer->base,
                    event->delta_x, event->delta_y);
    cursor_motion_common((int)S.cursor->x, (int)S.cursor->y);
}

static void cursor_motion_abs_notify(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_pointer_motion_absolute_event *event = data;
    wlr_cursor_warp_absolute(S.cursor, &event->pointer->base,
                             event->x, event->y);
    cursor_motion_common((int)S.cursor->x, (int)S.cursor->y);
}

static unsigned linux_button_to_g(uint32_t button)
{
    switch (button) {
    case BTN_LEFT:   return GBUTTON_LEFT;
    case BTN_MIDDLE: return GBUTTON_MIDDLE;
    case BTN_RIGHT:  return GBUTTON_RIGHT;
    default:         return 0;
    }
}

static void cursor_button_notify(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_pointer_button_event *event = data;
    unsigned mods = pointer_gmods();
    s_last_input_ms = now_ms();
    if (S.idle_notifier)
        wlr_idle_notifier_v1_notify_activity(S.idle_notifier, S.seat);
    unsigned gbutton = linux_button_to_g(event->button);
    int x = (int)S.cursor->x, y = (int)S.cursor->y;

    if (event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
        /* the Super+anywhere gesture: frame move / resize */
        if ((mods & s_super_button_mods) && gbutton) {
            GalaxyHit hit = hit_test(x, y);
            if (hit.kind == GALAXY_NODE_CLIENT_DECO ||
                    hit.kind == GALAXY_NODE_CLIENT_CONTENT) {
                if (wm_super_drag(hit.client, gbutton, x, y))
                    return;
            }
        }
    }

    /* an active frame drag owns the buttons */
    if (s_frame_drag) {
        if (event->state == WL_POINTER_BUTTON_STATE_RELEASED)
            wm_pointer_drag_release(gbutton);
        return;
    }

    /* the modal popover grab */
    if (s_pointer_grab_surface) {
        GalaxySurface *g = galaxy_surface_from_handle(s_pointer_grab_surface);
        if (g) {
            push_pointer(event->state == WL_POINTER_BUTTON_STATE_PRESSED
                             ? GEV_POINTER_PRESS : GEV_POINTER_RELEASE,
                         g->handle, x - g->x, y - g->y, x, y, gbutton, mods);
            return;
        }
        s_pointer_grab_surface = 0;
    }

    GalaxyHit hit = hit_test(x, y);

    if (event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
        if (hit.kind == GALAXY_NODE_SHELL) {
            push_pointer(GEV_POINTER_PRESS, hit.shell->handle,
                         hit.local_x, hit.local_y, x, y, gbutton, mods);
            return;                              /* the UI ate it     */
        }
        if (hit.kind == GALAXY_NODE_CLIENT_DECO) {
            wm_frame_button(hit.client, gbutton, mods,
                            hit.local_x, hit.local_y, x, y);
            return;
        }
        if (hit.kind == GALAXY_NODE_CLIENT_CONTENT && hit.pass) {
            /* click-to-focus, then the press reaches the client */
            wm_focus_content(hit.client);
            seat_pointer_focus(hit.pass, hit.local_x, hit.local_y);
        }
    } else {
        if (hit.kind == GALAXY_NODE_SHELL)
            push_pointer(GEV_POINTER_RELEASE, hit.shell->handle,
                         hit.local_x, hit.local_y, x, y, gbutton, mods);
        if (hit.kind == GALAXY_NODE_CLIENT_DECO)
            wm_frame_release(hit.client);
    }

    if (hit.kind == GALAXY_NODE_CLIENT_CONTENT && hit.pass) {
        seat_pointer_focus(hit.pass, hit.local_x, hit.local_y);
        wlr_seat_pointer_notify_button(S.seat, event->time_msec,
                                       event->button, event->state);
    }
}

static void cursor_axis_notify(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_pointer_axis_event *event = data;
    s_last_input_ms = now_ms();
    if (S.idle_notifier)
        wlr_idle_notifier_v1_notify_activity(S.idle_notifier, S.seat);
    unsigned mods = pointer_gmods();

    /* vertical wheel ticks become GBUTTON_WHEEL_UP/DN presses — the
     * panel applets and popovers speak the X11 button vocabulary */
    if (event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL &&
            event->delta_discrete != 0) {
        if (s_pointer_grab_surface) {
            GalaxySurface *g =
                galaxy_surface_from_handle(s_pointer_grab_surface);
            if (g) {
                push_pointer(GEV_POINTER_PRESS, g->handle,
                             (int)S.cursor->x - g->x,
                             (int)S.cursor->y - g->y,
                             (int)S.cursor->x, (int)S.cursor->y,
                             axis_button_for(event->delta_discrete), mods);
                return;
            }
        }
        int x = (int)S.cursor->x, y = (int)S.cursor->y;
        GalaxyHit hit = hit_test(x, y);
        if (hit.kind == GALAXY_NODE_SHELL)
            push_pointer(GEV_POINTER_PRESS, hit.shell->handle,
                         hit.local_x, hit.local_y, x, y,
                         axis_button_for(event->delta_discrete), mods);
    }

    if (!s_frame_drag && !s_pointer_grab_surface)
        wlr_seat_pointer_notify_axis(S.seat, event->time_msec,
                                    event->orientation, event->delta,
                                    event->delta_discrete, event->source,
                                    event->relative_direction);
}

static void cursor_frame_notify(struct wl_listener *l, void *data)
{
    (void)l; (void)data;
    wlr_seat_pointer_notify_frame(S.seat);
}

bool galaxy_pointer_position(int *root_x, int *root_y)
{
    if (root_x) *root_x = (int)S.cursor->x;
    if (root_y) *root_y = (int)S.cursor->y;
    return true;
}

/* ================================================================== */
/* Cursor image                                                        */
/* ================================================================== */

void galaxy_set_cursor(const char *cursor_name, int fallback_shape)
{
    /* frames.c asks by X11 shape (cursorfont.h is still included) */
    static const struct { int shape; const char *name; } shapes[] = {
        { XC_left_ptr,            "left_ptr" },
        { XC_bottom_side,         "bottom_side" },
        { XC_left_side,           "left_side" },
        { XC_right_side,          "right_side" },
        { XC_top_side,            "top_side" },
        { XC_bottom_left_corner,  "bottom_left_corner" },
        { XC_bottom_right_corner, "bottom_right_corner" },
        { XC_top_left_corner,     "top_left_corner" },
        { XC_top_right_corner,    "top_right_corner" },
        { XC_fleur,               "fleur" },
        { XC_crosshair,           "crosshair" },
        { XC_pencil,              "pencil" },
        { XC_watch,               "watch" },
        { XC_sb_h_double_arrow,   "sb_h_double_arrow" },
        { XC_sb_v_double_arrow,   "sb_v_double_arrow" },
        { XC_xterm,               "xterm" },
    };
    const char *name = cursor_name;
    if (!name && fallback_shape) {
        for (size_t i = 0; i < sizeof shapes / sizeof shapes[0]; i++)
            if (shapes[i].shape == fallback_shape) {
                name = shapes[i].name;
                break;
            }
    }
    if (!name)
        name = "left_ptr";
    wlr_cursor_set_xcursor(S.cursor, S.xcursors, name);
}

/* ================================================================== */
/* Input devices                                                       */
/* ================================================================== */

/* The one default keymap shared by the keyboard group and every device
 * (compiled once in wl_connect; see the keymap note there). */
static struct xkb_keymap *g_keymap;

static void new_input_notify(struct wl_listener *listener, void *data)
{
    (void)listener;
    struct wlr_input_device *device = data;
    switch (device->type) {
    case WLR_INPUT_DEVICE_KEYBOARD: {
        struct wlr_keyboard *kb = wlr_keyboard_from_input_device(device);
        /* every keyboard gets the group's OWN keymap so the match in
         * wlr_keyboard_group_add_keyboard always succeeds (the old
         * per-device compile from empty rules DID match the group's —
         * until the group's keymap stayed NULL, which rejected every
         * device with "Device keymap does not match keyboard group's") */
        if (g_keymap)
            wlr_keyboard_set_keymap(kb, g_keymap);
        wlr_keyboard_group_add_keyboard(S.kbds, kb);
        break;
    }
    case WLR_INPUT_DEVICE_POINTER:
        wlr_cursor_attach_input_device(S.cursor, device);
        break;
    default:
        break;
    }
}

/* ================================================================== */
/* XWayland + tray + XSETTINGS                                         */
/* ================================================================== */

bool galaxy_xwayland_ready(void)
{
    return S.xwayland && S.xwayland->display_name && dpy;
}

const char *galaxy_xwayland_display(void)
{
    return S.xwayland && S.xwayland->display_name
        ? S.xwayland->display_name : "";
}

static void xwayland_ready_notify(struct wl_listener *l, void *data)
{
    (void)l; (void)data;
    /* connect the shell's X-side users: backend_xwayland_connect()
     * opens the Xlib Display (the XEmbed tray host owns it from here
     * on), publishes XSETTINGS on it for the GTK tray applets and
     * hands the connection to Applets/tray.c. */
    backend_xwayland_connect();
}

static void xwayland_new_surface_notify(struct wl_listener *l, void *data)
{
    (void)l;
    struct wlr_xwayland_surface *xs = data;
    xwayland_surface_created(xs);            /* Backend/wlr_clients.c */
}

/* ================================================================== */
/* Seat focus                                                          */
/* ================================================================== */

void galaxy_seat_focus_client(GalaxyClientGal *gal)
{
    if (!gal || !S.seat || s_keyboard_grab)
        return;
    struct wlr_surface *surface = nullptr;
    if (gal->kind == GALAXY_CLIENT_XDG && gal->xdg)
        surface = gal->xdg->base->surface;
    else if (gal->kind == GALAXY_CLIENT_XWAYLAND && gal->xwayland)
        surface = gal->xwayland->surface;
    if (!surface)
        return;
    struct wlr_keyboard *kb = &S.kbds->keyboard;
    wlr_seat_keyboard_notify_enter(S.seat, surface, kb->keycodes,
                                   kb->num_keycodes, &kb->modifiers);
}

void galaxy_seat_focus_clear(void)
{
    if (S.seat)
        wlr_seat_keyboard_notify_clear_focus(S.seat);
}

/* ================================================================== */
/* Readback (previews, screenshots)                                    */
/* ================================================================== */

/* Read a rectangle of the composited scene (delegates to the
 * excluding variant with nothing excluded). */
cairo_surface_t *galaxy_scene_readback(int x, int y, int width, int height)
{
    return galaxy_scene_readback_ex(x, y, width, height, nullptr, nullptr);
}

bool galaxy_screenshot_to_png(const char *path)
{
    cairo_surface_t *shot = galaxy_scene_readback(0, 0, sw, sh);
    if (!shot)
        return false;
    cairo_status_t st = cairo_surface_write_to_png(shot, path);
    cairo_surface_destroy(shot);
    return st == CAIRO_STATUS_SUCCESS;
}

/* ================================================================== */
/* Degraded-start fallback                                            */
/* ================================================================== */

/* reexec_headless() — replace this process with a pure-headless run.
 *
 * The degraded paths (no seat after the retry window, no output after
 * the wait window, a renderer/allocator that will not come up on the
 * real GPU) must NOT exit the session: an exit is what the DM reads
 * as "session over" and answers with the auto-logout.  wlroots 0.18
 * exposes no public API to attach a headless output to the running
 * multi-backend — the old code tried exactly that and crashed on the
 * backend-type assert — so the clean degraded path is a fresh process
 * on a pure headless backend: re-exec ourselves ONCE with
 * GALAXY_FORCE_HEADLESS=1.  GALAXY_NO_REEXEC=1 disables the re-exec
 * (keeps the old fail-and-exit behaviour while debugging); the env
 * flag itself is the loop guard — a forced run never re-execs.
 *
 * GALAXY_SESSION (set by Tools/galaxy-session on every real login)
 * DISABLES the re-exec too — with the SAME policy wl_connect() already
 * applies when the backend will not come up: a real session must fail
 * VISIBLY (nonzero exit, the DM shows the failure) instead of silently
 * re-execing into an invisible headless shell the user reads as a frozen
 * greeter.  Dev runs (no GALAXY_SESSION) keep the degrade-and-stay-up
 * path.
 *
 * Returns only when exec is impossible or re-exec is disabled; the
 * caller then fails the old way (main() logs it and exits). */
static void reexec_headless(void)
{
    if (getenv("GALAXY_NO_REEXEC") || getenv("GALAXY_FORCE_HEADLESS") ||
            getenv("GALAXY_SESSION"))
        return;               /* debug escape / loop guard / real login */
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0)
        return;
    self[n] = '\0';
    fprintf(stderr, GALAXY_NAME ": re-execing headless: %s\n", self);
    fflush(nullptr);
    setenv("GALAXY_FORCE_HEADLESS", "1", 1);
    execl(self, self, (char *)nullptr);
    fprintf(stderr, GALAXY_NAME ": re-exec failed: %s\n",
            strerror(errno));
}

static bool wl_connect(void)
{
    wlr_log_init(WLR_INFO, nullptr);

    S.display = wl_display_create();
    if (!S.display)
        return false;
    S.loop = wl_display_get_event_loop(S.display);

    /*
     * [6]/[7] fix — the login-time libseat failure.  On a real DM
     * session (GDM/SDDM/LightDM on Ubuntu), the greeter starts the
     * session process BEFORE logind finishes flipping the VT and
     * registering the new session's seat.  wlr_backend_autocreate
     * then tries libseat: the seatd socket does not exist (no seatd)
     * and the logind backend gets "Could not get primary session for
     * user: No data available" — libseat falls back to a private
     * seat which needs DRM master and usually dies.  When the backend
     * fails, main() returns 1 instantly; the DM sees the session exit
     * and returns to the greeter — the user reads it as "auto logout
     * a few seconds after login" (report [7]), and the libseat line
     * in the log is report [6].
     *
     * The fix: RETRY.  libseat's logind backend resolves the session
     * a moment later (once TakeControl has a session to take); waiting
     * up to ~2.5 s in 100 ms steps, dispatching the event loop so
     * udev/logind can settle, recovers every case observed.  Only
     * after the retries are exhausted do we give up — and then we try
     * once more with the headless backend so the session STAYS UP
     * (with a warning on stderr) instead of bouncing the user back to
     * the greeter: a degraded-but-alive desktop beats an auto-logout.
     */
    struct wlr_session *session = nullptr;
    S.backend = nullptr;
    if (getenv("GALAXY_FORCE_HEADLESS")) {
        /* a degraded re-exec: pure headless, no seat/DRM to acquire */
        fprintf(stderr, GALAXY_NAME
                ": GALAXY_FORCE_HEADLESS is set; using the headless "
                "backend (session stays up, degraded)\n");
        S.backend = wlr_headless_backend_create(S.loop);
        if (!S.backend)
            return false;
    } else {
        for (int attempt = 0; attempt < 25 && !S.backend; attempt++) {
            if (attempt) {
                fprintf(stderr, GALAXY_NAME
                        ": retrying backend/seat acquisition (%d/25)...\n",
                        attempt + 1);
                /* let udev + logind advance between attempts */
                wl_event_loop_dispatch(S.loop, 0);
                usleep(100 * 1000);
            }
            S.backend = wlr_backend_autocreate(S.loop, &session);
        }
        if (!S.backend && getenv("GALAXY_SESSION"))
            return false;   /* real login: fail back to the greeter */
        if (!S.backend) {
            /* last resort: keep the session alive on the headless
             * backend — degraded (no real output), but the session
             * does not exit and log the user out behind their back.
             *
             * THE REAL headless backend this time: the old code called
             * wlr_backend_autocreate again — rebuilding the very
             * DRM+seat stack that had just failed 25 times, so the
             * "fallback" failed too — and then handed that
             * multi-backend to wlr_headless_add_output(), which only
             * accepts an actual headless backend: an assert (or an
             * unchecked downcast) crashed the session seconds after
             * login, which the DM showed as an instant auto-logout.
             * (No output is added here: the new-output listeners are
             * not registered yet — the default-output block further
             * down adds one once they are.) */
            fprintf(stderr, GALAXY_NAME
                    ": no seat available; starting the headless "
                    "backend (session stays up, degraded)\n");
            wl_event_loop_dispatch(S.loop, 0);
            S.backend = wlr_headless_backend_create(S.loop);
            if (!S.backend)
                return false;
        }
    }

    s_session = session;
    S.renderer = wlr_renderer_autocreate(S.backend);
    if (!S.renderer) {
        /* a GPU whose EGL will not initialise used to be an instant
         * exit — an auto-logout; the surfaceless headless EGL still
         * works, so degrade instead of dying */
        fprintf(stderr, GALAXY_NAME
                ": no renderer on the real GPU; restarting headless "
                "(session stays up, degraded)\n");
        reexec_headless();
        return false;
    }
    wlr_renderer_init_wl_shm(S.renderer, S.display);

    if (wlr_renderer_get_texture_formats(S.renderer,
                WLR_BUFFER_CAP_DMABUF) != nullptr)
        wlr_linux_dmabuf_v1_create_with_renderer(S.display, 5,
                                                  S.renderer);

    S.allocator = wlr_allocator_autocreate(S.backend, S.renderer);
    if (!S.allocator) {
        /* same policy as the renderer: degrade, do not log out */
        fprintf(stderr, GALAXY_NAME
                ": no allocator on the real GPU; restarting headless "
                "(session stays up, degraded)\n");
        reexec_headless();
        return false;
    }

    S.compositor = wlr_compositor_create(S.display, 6, S.renderer);
    wlr_subcompositor_create(S.display);
    wlr_data_device_manager_create(S.display);
    wlr_presentation_create(S.display, S.backend);

    S.scene = wlr_scene_create();
    S.tree_wallpaper = wlr_scene_tree_create(&S.scene->tree);
    S.tree_clients = wlr_scene_tree_create(&S.scene->tree);
    S.tree_shell = wlr_scene_tree_create(&S.scene->tree);

    S.layout = wlr_output_layout_create(S.display);
    wlr_scene_attach_output_layout(S.scene, S.layout);

    /* wlr_clients_init(): wl_list_init(&s_watchers).  THE FIX for the
     * login-time SIGSEGV: the watcher list used to be a ZEROED static
     * wl_list (prev/next NULL), so the FIRST XWayland surface — the
     * XEmbed tray host's own window, created about a second after the
     * shell boots — dereferenced NULL in watcher_find() and killed the
     * compositor with signal 11, which the DM showed as "auto logout
     * a few seconds after login".  The headless smoke suite never
     * creates a client surface, so it could never catch this. */
    wlr_clients_init();

    wl_list_init(&S.outputs);

    S.seat = wlr_seat_create(S.display, "seat0");

    S.kbds = wlr_keyboard_group_create();

    /* The keyboard group needs its OWN keymap before any device can
     * join it: wlr_keyboard_group_create() leaves the group keyboard's
     * keymap NULL, and wlr_keyboard_group_add_keyboard() rejects every
     * device whose keymap does not match the group's — with a NULL
     * group keymap EVERY keyboard was rejected ("Device keymap does not
     * match keyboard group's" once per device) and the session ran
     * with no key input at all.  Compile the default keymap once and
     * set it on the group; new_input_notify() sets the SAME keymap on
     * each device so the match always succeeds. */
    {
        struct xkb_context *xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        struct xkb_rule_names rules = { 0 };
        if (xkb_ctx) {
            g_keymap = xkb_keymap_new_from_names(xkb_ctx, &rules,
                                                XKB_KEYMAP_COMPILE_NO_FLAGS);
            if (g_keymap) {
                wlr_keyboard_set_keymap(&S.kbds->keyboard, g_keymap);
                /* set_keymap took its own reference; keep ours for the
                 * devices (unref'd when the compositor shuts down) */
            } else {
                fprintf(stderr, GALAXY_NAME
                        ": could not compile the default keymap\n");
            }
            xkb_context_unref(xkb_ctx);
        }
    }

    wlr_keyboard_set_repeat_info(&S.kbds->keyboard, 25, 600);
    wlr_seat_set_keyboard(S.seat, &S.kbds->keyboard);
    S.on.kbds_key.notify = kbds_key_notify;
    wl_signal_add(&S.kbds->keyboard.events.key, &S.on.kbds_key);
    S.on.kbds_mods.notify = kbds_mods_notify;
    wl_signal_add(&S.kbds->keyboard.events.modifiers, &S.on.kbds_mods);

    S.cursor = wlr_cursor_create();
    wlr_cursor_attach_output_layout(S.cursor, S.layout);
    S.xcursors = wlr_xcursor_manager_create(nullptr, 24);
    wlr_xcursor_manager_load(S.xcursors, 1);
    wlr_cursor_set_xcursor(S.cursor, S.xcursors, "left_ptr");
    wlr_seat_set_capabilities(S.seat,
                              WL_SEAT_CAPABILITY_KEYBOARD |
                              WL_SEAT_CAPABILITY_POINTER);

    S.on.cursor_motion.notify = cursor_motion_notify;
    wl_signal_add(&S.cursor->events.motion, &S.on.cursor_motion);
    S.on.cursor_motion_absolute.notify = cursor_motion_abs_notify;
    wl_signal_add(&S.cursor->events.motion_absolute,
                  &S.on.cursor_motion_absolute);
    S.on.cursor_button.notify = cursor_button_notify;
    wl_signal_add(&S.cursor->events.button, &S.on.cursor_button);
    S.on.cursor_axis.notify = cursor_axis_notify;
    wl_signal_add(&S.cursor->events.axis, &S.on.cursor_axis);
    S.on.cursor_frame.notify = cursor_frame_notify;
    wl_signal_add(&S.cursor->events.frame, &S.on.cursor_frame);

    S.on.new_output.notify = new_output_notify;
    wl_signal_add(&S.backend->events.new_output, &S.on.new_output);
    S.on.new_input.notify = new_input_notify;
    wl_signal_add(&S.backend->events.new_input, &S.on.new_input);

    S.xdg_shell = wlr_xdg_shell_create(S.display, 6);
    S.on.xdg_new_toplevel.notify = xdg_new_toplevel_notify;
    wl_signal_add(&S.xdg_shell->events.new_toplevel, &S.on.xdg_new_toplevel);
    S.on.xdg_new_popup.notify = xdg_new_popup_notify;
    wl_signal_add(&S.xdg_shell->events.new_popup, &S.on.xdg_new_popup);

    wlr_viewporter_create(S.display);
    wlr_screencopy_manager_v1_create(S.display);
    wlr_export_dmabuf_manager_v1_create(S.display);
    wlr_gamma_control_manager_v1_create(S.display);
    S.output_manager = wlr_output_manager_v1_create(S.display);
    wlr_idle_inhibit_v1_create(S.display);
    S.idle_notifier = wlr_idle_notifier_v1_create(S.display);
    wlr_server_decoration_manager_set_default_mode(
        wlr_server_decoration_manager_create(S.display),
        WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
    S.on.xdg_new_decoration.notify = xdg_new_decoration_notify;
    wl_signal_add(&wlr_xdg_decoration_manager_v1_create(S.display)
                  ->events.new_toplevel_decoration, &S.on.xdg_new_decoration);
    wlr_virtual_keyboard_manager_v1_create(S.display);
    wlr_virtual_pointer_manager_v1_create(S.display);
    S.foreign_toplevel =
        wlr_foreign_toplevel_manager_v1_create(S.display);
    S.ext_foreign_toplevel_list =
        wlr_ext_foreign_toplevel_list_v1_create(S.display, 1);
    wlr_primary_selection_v1_device_manager_create(S.display);
    wlr_data_control_manager_v1_create(S.display);
    wlr_text_input_manager_v3_create(S.display);
    wlr_input_method_manager_v2_create(S.display);
    wlr_session_lock_manager_v1_create(S.display);
    wlr_xdg_output_manager_v1_create(S.display, S.layout);

    /* xdg-output: logical output geometry for external clients, kept
     * current through the layout's own change signal. */
    S.on.layout_change.notify = layout_change_notify;
    wl_signal_add(&S.layout->events.change, &S.on.layout_change);

    /* XWayland (the tray host + legacy apps).  lazy=false: tray.c
     * wants the connection up as the shell starts.  [xwayland]
     * enabled = false (a pure-Wayland session) skips creating the
     * server entirely: no XWayland process, and every X-side entry
     * point (Backend/xwayland.c, the tray host) stays a graceful
     * no-op the same way it does when XWayland fails to start. */
    if (cfg_bool("xwayland.enabled", DEFAULT_CONFIG_XWAYLAND_ENABLED)) {
        S.xwayland = wlr_xwayland_create(S.display, S.compositor, false);
        if (S.xwayland) {
            wlr_xwayland_set_seat(S.xwayland, S.seat);
            S.on.xwayland_ready.notify = xwayland_ready_notify;
            wl_signal_add(&S.xwayland->events.ready, &S.on.xwayland_ready);
            S.on.xwayland_new_surface.notify = xwayland_new_surface_notify;
            wl_signal_add(&S.xwayland->events.new_surface,
                          &S.on.xwayland_new_surface);
        }
    }

    /* the socket children connect to */
    const char *socket = wl_display_add_socket_auto(S.display);
    if (!socket)
        return false;
    setenv("WAYLAND_DISPLAY", socket, true);
    if (S.xwayland && S.xwayland->display_name)
        setenv("DISPLAY", S.xwayland->display_name, false);

    /* the headless smoke test (or a degraded fallback run) gets a
     * default output — now that the new-output listeners are up (the
     * sw/sh guard keeps the re-exec path from adding a second one) */
    if (wlr_backend_is_headless(S.backend) && sw <= 0)
        wlr_headless_add_output(S.backend, 1280, 720);

    /* start the backend and run one dispatch round so outputs are
     * up before the UI is built */
    wlr_backend_start(S.backend);
    wl_display_flush_clients(S.display);
    wl_event_loop_dispatch(S.loop, 0);
    /*
     * [7] fix — wait for an output instead of exiting.  On real
     * hardware the first output event can trail backend start by
     * hundreds of milliseconds (DPMS wake-up, MST topology, a slow
     * EDID read); the old single dispatch + fail gave those machines
     * a dead session the DM recycled into an auto-logout.  Bounded
     * 3 s of polling (15 rounds, 200 ms apart, loop dispatched every
     * round so the new_output signal can land) recovers every case;
     * after that the headless re-exec fallback keeps the session alive.
     */
    for (int wait = 0; wait < 15 && (sw <= 0 || sh <= 0); wait++) {
        wl_event_loop_dispatch(S.loop, 0);
        if (wait != 14)
            usleep(200 * 1000);
    }
    if ((sw <= 0 || sh <= 0) && !wlr_backend_is_headless(S.backend)) {
        /* No real output answered — and the backend here is the DRM
         * multi-backend from autocreate, NOT a headless one: the old
         * code called wlr_headless_add_output() on it, which only
         * accepts an actual headless backend — the assert (or the
         * unchecked downcast on NDEBUG builds) crashed the session,
         * and the user saw the crash as "auto logout a few seconds
         * after login".  wlroots 0.18 offers no public API to attach
         * a headless output to the running multi-backend, so the safe
         * degraded path is reexec_headless(): a fresh process on a
         * pure headless backend, loop-guarded by the env flag.
         * (Note the explicit parens: the old condition relied on
         * && binding tighter than || and mis-fired on headless.) */
        fprintf(stderr, GALAXY_NAME
                ": no output answered; restarting headless "
                "(session stays up, degraded)\n");
        reexec_headless();          /* execs, or falls through to fail */
    }
    if (sw <= 0 || sh <= 0) {           /* still nothing: last resort */
        fprintf(stderr, GALAXY_NAME ": no output available\n");
        return false;
    }

    /* the nested X11 backend's window must cover the whole host screen
     * (report [2]) — commit the custom mode now that the backend runs */
    galaxy_x11_fill_screens();

    g_composite = true;
    g_have_argb = true;
    return true;
}

static void wl_disconnect(void)
{
    if (dpy) {
        XCloseDisplay(dpy);
        dpy = nullptr;
    }
    if (g_keymap) {
        xkb_keymap_unref(g_keymap);
        g_keymap = nullptr;
    }
    if (S.xcursors)
        wlr_xcursor_manager_destroy(S.xcursors);
    if (S.display) {
        wl_display_terminate(S.display);
        S.display = nullptr;
    }
    memset(&S, 0, sizeof S);
}

static int wl_fd(void)
{
    return S.loop ? wl_event_loop_get_fd(S.loop) : -1;
}

static bool wl_pending(void)  { return eq_count > 0; }

static bool wl_next(void *native_event)
{
    if (!eq_count)
        return false;
    GalaxyEvent *out = native_event;
    *out = eq_ring[eq_head];
    eq_head = (eq_head + 1) % eq_cap;
    eq_count--;
    return true;
}

static bool wl_translate(const void *native_event, GalaxyEvent *out)
{
    const GalaxyEvent *ev = native_event;
    *out = *ev;
    return ev->type != GEV_NONE;
}

static int wl_window_count(void)
{
    int n = 0;
    for (Client *c = g_clients; c; c = c->next)
        n++;
    return n;
}

static GWindow wl_focused_window(void)
{
    return g_focused ? g_focused->win : 0;
}

static int wl_workspace_count(void)   { return ws_count; }
static int wl_workspace_current(void) { return ws_current; }

static bool wl_switch_workspace(int index)
{
    if (index < 0 || index >= ws_count)
        return false;
    wm_switch_ws(index, true);
    return true;
}


/* ================================================================== */
/* Foreign-toplevel export (wlr-foreign-toplevel-management + the     */
/* ext-foreign-toplevel-list twin)                                    */
/* ================================================================== */

/* One export record per managed client.  External bars and pagers
 * (waybar & friends) previously saw an EMPTY window list: the globals
 * existed but no handle was ever created. */
typedef struct ToplevelExport {
    Client *client;
    struct wlr_foreign_toplevel_handle_v1 *ft;
    struct wlr_ext_foreign_toplevel_handle_v1 *eft;
    struct wl_listener ft_close, ft_minimize, ft_activate, ft_maximize,
                       ft_fullscreen;
} ToplevelExport;

static void export_request_close(struct wl_listener *l, void *data)
{
    (void)data;
    ToplevelExport *x = wl_container_of(l, x, ft_close);
    wm_close(x->client);
}

static void export_request_minimize(struct wl_listener *l, void *data)
{
    (void)data;
    ToplevelExport *x = wl_container_of(l, x, ft_minimize);
    wm_minimize(x->client);
}

static void export_request_activate(struct wl_listener *l, void *data)
{
    (void)data;
    ToplevelExport *x = wl_container_of(l, x, ft_activate);
    if (x->client->ws != ws_current)
        wm_switch_ws(x->client->ws, true);
    if (x->client->minimized)
        wm_restore(x->client);
    else
        wm_focus(x->client);
}

static void export_request_maximize(struct wl_listener *l, void *data)
{
    (void)data;
    ToplevelExport *x = wl_container_of(l, x, ft_maximize);
    wm_set_maximized(x->client, !x->client->maximized);
}

static void export_request_fullscreen(struct wl_listener *l, void *data)
{
    (void)data;
    ToplevelExport *x = wl_container_of(l, x, ft_fullscreen);
    wm_set_fullscreen(x->client, !x->client->fullscreen);
}

void galaxy_toplevel_export_attach(Client *c)
{
    if (!S.foreign_toplevel && !S.ext_foreign_toplevel_list)
        return;
    ToplevelExport *x = xmalloc(sizeof *x);
    memset(x, 0, sizeof *x);
    x->client = c;
    if (S.foreign_toplevel) {
        x->ft = wlr_foreign_toplevel_handle_v1_create(S.foreign_toplevel);
        if (x->ft) {
            x->ft->data = x;
            x->ft_close.notify = export_request_close;
            x->ft_minimize.notify = export_request_minimize;
            x->ft_activate.notify = export_request_activate;
            x->ft_maximize.notify = export_request_maximize;
            x->ft_fullscreen.notify = export_request_fullscreen;
            wl_signal_add(&x->ft->events.request_close, &x->ft_close);
            wl_signal_add(&x->ft->events.request_minimize, &x->ft_minimize);
            wl_signal_add(&x->ft->events.request_activate, &x->ft_activate);
            wl_signal_add(&x->ft->events.request_maximize, &x->ft_maximize);
            wl_signal_add(&x->ft->events.request_fullscreen, &x->ft_fullscreen);
        }
    }
    if (S.ext_foreign_toplevel_list) {
        struct wlr_ext_foreign_toplevel_handle_v1_state st = {
            .title = c->name,
            .app_id = (char *)galaxy_client_app_id(c->gal),
        };
        x->eft = wlr_ext_foreign_toplevel_handle_v1_create(
            S.ext_foreign_toplevel_list, &st);
    }
    c->toplevel_export = x;
    galaxy_toplevel_export_sync(c);
}

void galaxy_toplevel_export_detach(Client *c)
{
    ToplevelExport *x = c ? c->toplevel_export : nullptr;
    if (!x)
        return;
    if (x->ft) {
        wl_list_remove(&x->ft_close.link);
        wl_list_remove(&x->ft_minimize.link);
        wl_list_remove(&x->ft_activate.link);
        wl_list_remove(&x->ft_maximize.link);
        wl_list_remove(&x->ft_fullscreen.link);
        wlr_foreign_toplevel_handle_v1_destroy(x->ft);
    }
    if (x->eft)
        wlr_ext_foreign_toplevel_handle_v1_destroy(x->eft);
    free(x);
    if (c)
        c->toplevel_export = nullptr;
}

void galaxy_toplevel_export_sync(Client *c)
{
    ToplevelExport *x = c ? c->toplevel_export : nullptr;
    if (!x)
        return;
    const char *app = galaxy_client_app_id(c->gal);
    if (!app || !*app)
        app = galaxy_client_class(c->gal);
    if (x->ft) {
        wlr_foreign_toplevel_handle_v1_set_title(x->ft, c->name);
        wlr_foreign_toplevel_handle_v1_set_app_id(x->ft,
                                                  app ? app : "");
        wlr_foreign_toplevel_handle_v1_set_maximized(x->ft, c->maximized);
        wlr_foreign_toplevel_handle_v1_set_minimized(x->ft, c->minimized);
        wlr_foreign_toplevel_handle_v1_set_activated(x->ft,
                                                     c == g_focused);
        wlr_foreign_toplevel_handle_v1_set_fullscreen(x->ft, c->fullscreen);
    }
    if (x->eft) {
        struct wlr_ext_foreign_toplevel_handle_v1_state st = {
            .title = c->name,
            .app_id = (char *)app,
        };
        wlr_ext_foreign_toplevel_handle_v1_update_state(x->eft, &st);
    }
}

static GalaxyBackend backend_wayland_vtable = {
    .name            = "wayland",
    .connect         = wl_connect,
    .disconnect      = wl_disconnect,
    .fd              = wl_fd,
    .pending         = wl_pending,
    .next            = wl_next,
    .translate       = wl_translate,
    .outputs         = outputs,
    .grab_key        = grab_key,
    .ungrab_key      = ungrab_key,
    .grab_keyboard   = grab_keyboard,
    .ungrab_keyboard = ungrab_keyboard,
    .grab_pointer    = grab_pointer,
    .ungrab_pointer  = ungrab_pointer,
    .grab_button     = grab_button,
    .window_count    = wl_window_count,
    .focused_window  = wl_focused_window,
    .workspace_count = wl_workspace_count,
    .workspace_current = wl_workspace_current,
    .switch_workspace  = wl_switch_workspace,
    .idle_seconds    = idle_seconds,
    .lock_screen     = nullptr,
};

GalaxyBackend *backend = &backend_wayland_vtable;

bool backend_wayland_init(void)
{
    return backend_wayland_vtable.connect();
}

/* The server display (workspace_proto and other hand-rolled protocol
 * owners create globals on it). */
struct wl_display *galaxy_display(void)
{
    return S.display;
}

/* The event-loop integration main.c drives: dispatch the wl event
 * loop (all wlroots callbacks) and flush client traffic. */
void backend_wayland_dispatch(int timeout_ms)
{
    if (!S.loop)
        return;
    wl_event_loop_dispatch(S.loop, timeout_ms);
    if (S.display)
        wl_display_flush_clients(S.display);
}
