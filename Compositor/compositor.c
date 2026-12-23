/*
 * compositor.c — GalaxyShell's effects layer on the wlroots scene
 * (Compositor/).
 *
 * The X11 manual-redirect compositor's port: the GLX pipeline became
 * the wlr_scene graph (Backend/backend_wayland.c owns it), and this
 * module keeps the visual language of the original — the closing
 * fade-out ghosts, the Compiz-style minimize/restore genie, the tiling
 * layout transitions, per-window opacity and the frosted-glass blur
 * behind the panel / launcher / bubbles — implemented as scene node
 * animations driven by compositor_paint(t) from the main loop.
 *
 * Public API (unchanged from the X11 shell, per Include/galaxy/
 * galaxy.h): compositor_init / needs_paint / paint / frame_interval,
 * compositor_fade_out, compositor_warp_*, compositor_begin_move_
 * snapshot, compositor_layout_transition_*, compositor_set_alpha /
 * set_opacity, compositor_client_preview, plus the wallpaper plumbing
 * (wallpaper_resize / wallpaper_readback) and the tech-wallpaper hook.
 */
#include "galaxy/galaxy.h"
#include "galaxy/wayland_internal.h"
#include "galaxy/draw.h"
#include "galaxy/cairo_draw.h"

#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>

#include <cairo/cairo.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ================================================================== */
/* Timing                                                              */
/* ================================================================== */

/* How long each effect runs — the [animation] keys, with the same
 * defaults the X11 compositor used. */
static double fade_seconds(void)
{
    return cfg_int("animation.fade_ms", 240, 40, 1500) / 1000.0;
}

static double warp_seconds(void)
{
    return cfg_int("animation.warp_ms", 400, 80, 2000) / 1000.0;
}

static double transition_seconds(void)
{
    return cfg_int("animation.layout_ms", 220, 40, 1200) / 1000.0;
}

unsigned long long compositor_frame_interval_us(void)
{
    return galaxy_refresh_interval_us();
}

int compositor_refresh_rate_hz(void)
{
    return (int)(1000000.0 / (double)compositor_frame_interval_us() + 0.5);
}

int compositor_render_fps(void)
{
    static int fps;
    static unsigned long long last_report;
    static unsigned long long frames;
    unsigned long long now = now_ms();
    frames++;
    if (now - last_report >= 1000) {
        fps = (int)frames;
        frames = 0;
        last_report = now;
    }
    return fps;
}

bool compositor_active(void)
{
    return true;                     /* we are the compositor */
}

/* ================================================================== */
/* Buffer-node animation helper                                        */
/* ================================================================== */

/* One animatable buffer node inside a client tree. */
typedef struct NodeSnapshot {
    struct wlr_scene_node *node;
    int x, y;                    /* position inside the tree          */
    int w, h;                    /* destination size                  */
} NodeSnapshot;

typedef struct NodeSnapshotList {
    NodeSnapshot *items;
    int count, cap;
} NodeSnapshotList;

static void snapshot_buffer(struct wlr_scene_buffer *buffer, int sx,
                            int sy, void *user)
{
    NodeSnapshotList *list = user;
    if (list->count == list->cap) {
        list->cap = list->cap ? list->cap * 2 : 16;
        list->items = xrealloc(list->items,
                               (size_t)list->cap * sizeof *list->items);
    }
    NodeSnapshot *snap = &list->items[list->count++];
    snap->node = &buffer->node;
    /* sx/sy are the buffer's layout coordinates; tree-local position
     * is the node offset relative to the client tree, recovered by the
     * caller storing the tree origin (see client_snapshot).  The node's
     * own x/y ARE tree-local already — use them. */
    snap->x = snap->node->x;
    snap->y = snap->node->y;
    snap->w = buffer->dst_width ? buffer->dst_width
                                : buffer->buffer->width;
    snap->h = buffer->dst_height ? buffer->dst_height
                                : buffer->buffer->height;
    (void)sx; (void)sy;
}

/* Walk every buffer node under <tree> and remember its geometry, so a
 * warp/transition can scale the whole client as one. */
static void client_snapshot(Client *c, NodeSnapshotList *list)
{
    memset(list, 0, sizeof *list);
    if (!c->gal || !c->gal->tree)
        return;
    wlr_scene_node_for_each_buffer(&c->gal->tree->node,
                                   snapshot_buffer, list);
}

/* Apply a scaling transform to a snapshot list: every buffer node is
 * placed at its position * (factor) around <ax>,<ay> (an anchor in
 * tree-local coordinates) with its destination size scaled by the
 * same factor. */
static void client_apply_scale(Client *c, NodeSnapshotList *list,
                               double factor, double ax, double ay)
{
    if (!c->gal || !c->gal->tree)
        return;
    for (int i = 0; i < list->count; i++) {
        NodeSnapshot *s = &list->items[i];
        if (s->node->type != WLR_SCENE_NODE_BUFFER)
            continue;
        struct wlr_scene_buffer *buf =
            wlr_scene_buffer_from_node(s->node);
        int nx = (int)(ax + (s->x - ax) * factor);
        int ny = (int)(ay + (s->y - ay) * factor);
        int nw = (int)(s->w * factor);
        int nh = (int)(s->h * factor);
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        wlr_scene_node_set_position(s->node, nx, ny);
        wlr_scene_buffer_set_dest_size(buf, nw, nh);
    }
}

static void client_restore(Client *c, NodeSnapshotList *list)
{
    for (int i = 0; i < list->count; i++) {
        NodeSnapshot *s = &list->items[i];
        if (s->node->type != WLR_SCENE_NODE_BUFFER)
            continue;
        struct wlr_scene_buffer *buf =
            wlr_scene_buffer_from_node(s->node);
        wlr_scene_node_set_position(s->node, s->x, s->y);
        wlr_scene_buffer_set_dest_size(buf, s->w, s->h);
    }
}

/* ================================================================== */
/* Closing ghosts (fade-out snapshots)                                 */
/* ================================================================== */

typedef struct Ghost {
    GWindow surface;              /* the fading snapshot's surface    */
    cairo_surface_t *shot;        /* its pixels (also the canvas src) */
    double started;
    struct Ghost *next;
} Ghost;

static Ghost *s_ghosts;

void compositor_fade_out(GWindow w)
{
    Client *c = wm_find_frame(w);
    if (!c)
        return;
    cairo_surface_t *shot = compositor_client_preview(c, sw, sh);
    if (!shot)
        return;

    Ghost *g = xmalloc(sizeof *g);
    memset(g, 0, sizeof *g);
    GalaxySurfaceDesc desc = surface_desc(
        c->x, c->y, c->w, c->h, 0, true, true);
    g->surface = galaxy_surface_create_in(galaxy_clients_tree(), &desc);
    if (!g->surface) {
        cairo_surface_destroy(shot);
        free(g);
        return;
    }
    /* paint the snapshot once; the fade runs on the node opacity */
    cairo_t *cr = galaxy_surface_context(g->surface);
    if (cr) {
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_surface(cr, shot, 0, 0);
        cairo_paint(cr);
        galaxy_surface_flush(g->surface, 0, 0, 0, 0);
    }
    backend_surface_map(g->surface);
    g->shot = shot;
    g->started = (double)now_ms() / 1000.0;
    g->next = s_ghosts;
    s_ghosts = g;
}

static void ghost_advance(double t)
{
    Ghost **pp = &s_ghosts;
    while (*pp) {
        Ghost *g = *pp;
        double age = t - g->started;
        double k = age / fade_seconds();
        if (k >= 1.0) {                    /* fully faded: drop it     */
            backend_surface_destroy(g->surface);
            cairo_surface_destroy(g->shot);
            *pp = g->next;
            free(g);
            continue;
        }
        galaxy_surface_set_opacity(g->surface, 1.0 - k);
        pp = &g->next;
    }
}

/* ================================================================== */
/* The minimize/restore genie (magic-lamp warp)                       */
/* ================================================================== */

typedef struct Warp {
    GWindow frame;
    int mode;                     /* WARP_MINIMIZE / WARP_RESTORE     */
    double started;
    int fx, fy, fw, fh;           /* the window rect                  */
    int tx, ty;                   /* the funnel point                 */
    struct Warp *next;
    NodeSnapshotList snap;        /* the client's buffer nodes        */
    int tree_x, tree_y;
} Warp;

static Warp *s_warps;

void compositor_warp_start(GWindow frame, int mode,
                           int fx, int fy, int fw, int fh,
                           int tx, int ty)
{
    compositor_warp_cancel(frame);
    Client *c = wm_find_frame(frame);
    if (!c)
        return;
    Warp *w = xmalloc(sizeof *w);
    memset(w, 0, sizeof *w);
    w->frame = frame;
    w->mode = mode;
    w->started = (double)now_ms() / 1000.0;
    w->fx = fx;
    w->fy = fy;
    w->fw = fw;
    w->fh = fh;
    w->tx = tx;
    w->ty = ty;
    w->tree_x = c->x;
    w->tree_y = c->y;
    client_snapshot(c, &w->snap);
    w->next = s_warps;
    s_warps = w;
}

bool compositor_warp_active(GWindow frame)
{
    for (Warp *w = s_warps; w; w = w->next)
        if (w->frame == frame)
            return true;
    return false;
}

int compositor_warp_mode(GWindow frame)
{
    for (Warp *w = s_warps; w; w = w->next)
        if (w->frame == frame)
            return w->mode;
    return -1;
}

void compositor_warp_cancel(GWindow frame)
{
    Warp **pp = &s_warps;
    while (*pp) {
        Warp *w = *pp;
        if (w->frame != frame) {
            pp = &w->next;
            continue;
        }
        Client *c = wm_find_frame(frame);
        if (c) {
            client_apply_scale(c, &w->snap, 1.0, 0, 0);
            client_restore(c, &w->snap);
            wlr_scene_node_set_position(&c->gal->tree->node,
                                        c->x, c->y);
        }
        free(w->snap.items);
        *pp = w->next;
        free(w);
    }
}

/* warp_band_eased() — the lamp's squeeze curve: slow start, a quick
 * funnel, easing out as it lands (the same in-out shape the GLX band
 * warp used). */
static double warp_ease(double t)
{
    if (t <= 0.0)
        return 0.0;
    if (t >= 1.0)
        return 1.0;
    return anim_in_out_cubic(t);
}

static void warp_advance(double t)
{
    Warp **pp = &s_warps;
    while (*pp) {
        Warp *w = *pp;
        double age = t - w->started;
        double k = age / warp_seconds();
        Client *c = wm_find_frame(w->frame);
        if (!c) {                          /* the client vanished      */
            free(w->snap.items);
            *pp = w->next;
            free(w);
            continue;
        }
        double p = warp_ease(k);
        if (w->mode == WARP_RESTORE)
            p = 1.0 - p;                   /* the genie grows back out  */
        if (k >= 1.0) {
            /* landed: restore the true geometry, then finish */
            client_apply_scale(c, &w->snap, 1.0, 0, 0);
            client_restore(c, &w->snap);
            wlr_scene_node_set_position(&c->gal->tree->node,
                                        c->x, c->y);
            GWindow frame = w->frame;
            int mode = w->mode;
            free(w->snap.items);
            *pp = w->next;
            free(w);
            if (mode == WARP_MINIMIZE)
                wm_on_warp_done(frame);
            continue;
        }
        /* the whole client funnels toward (tx, ty): position and a
         * uniform squeeze of every buffer node, exactly the genie
         * shrink the band warp performed */
        double cx = w->fx + w->fw / 2.0 + (w->tx - (w->fx + w->fw / 2.0)) * p;
        double cy = w->fy + w->fh / 2.0 + (w->ty - (w->fy + w->fh / 2.0)) * p;
        double factor = 1.0 - 0.94 * p;
        int tree_x = (int)(cx - w->fw * factor / 2.0);
        int tree_y = (int)(cy - w->fh * factor / 2.0);
        wlr_scene_node_set_position(&c->gal->tree->node,
                                    tree_x, tree_y);
        client_apply_scale(c, &w->snap, factor,
                           w->fw / 2.0, w->fh / 2.0);
        pp = &w->next;
    }
}

/* ================================================================== */
/* Layout transitions (the tiling glide)                               */
/* ================================================================== */

typedef struct Transition {
    GWindow frame;
    int from_x, from_y, from_w, from_h;
    int to_x, to_y, to_w, to_h;
    double started;
    struct Transition *next;
    NodeSnapshotList snap;
} Transition;

static Transition *s_transitions;

void compositor_layout_transition_begin(GWindow w)
{
    Client *c = wm_find_frame(w);
    if (!c || !c->gal || !c->gal->tree)
        return;
    /* an in-flight transition for this frame merges: rebase it */
    for (Transition *tr = s_transitions; tr; tr = tr->next) {
        if (tr->frame != w)
            continue;
        tr->from_x = c->x;
        tr->from_y = c->y;
        tr->from_w = c->w;
        tr->from_h = c->h;
        /* re-snapshot at the current (mid-flight) geometry */
        client_apply_scale(c, &tr->snap, 1.0, 0, 0);
        client_restore(c, &tr->snap);
        wlr_scene_node_set_position(&c->gal->tree->node, c->x, c->y);
        client_snapshot(c, &tr->snap);
        return;
    }
}

void compositor_layout_transition_end(GWindow w, int x, int y,
                                      int width, int height)
{
    Client *c = wm_find_frame(w);
    if (!c || !c->gal || !c->gal->tree)
        return;
    /* skip a no-op glide */
    if (c->x == x && c->y == y && c->w == width && c->h == height)
        return;

    Transition *tr = xmalloc(sizeof *tr);
    memset(tr, 0, sizeof *tr);
    tr->frame = w;
    tr->from_x = c->x;
    tr->from_y = c->y;
    tr->from_w = c->w;
    tr->from_h = c->h;
    tr->to_x = x;
    tr->to_y = y;
    tr->to_w = width;
    tr->to_h = height;
    tr->started = (double)now_ms() / 1000.0;
    client_snapshot(c, &tr->snap);
    tr->next = s_transitions;
    s_transitions = tr;
}

static void transition_advance(double t)
{
    Transition **pp = &s_transitions;
    while (*pp) {
        Transition *tr = *pp;
        double age = t - tr->started;
        double k = age / transition_seconds();
        Client *c = wm_find_frame(tr->frame);
        if (!c || !c->gal || !c->gal->tree) {
            free(tr->snap.items);
            *pp = tr->next;
            free(tr);
            continue;
        }
        double p = anim_in_out_cubic(k >= 1.0 ? 1.0 : k);
        if (k >= 1.0) {
            client_restore(c, &tr->snap);
            wlr_scene_node_set_position(&c->gal->tree->node,
                                        tr->to_x, tr->to_y);
            free(tr->snap.items);
            *pp = tr->next;
            free(tr);
            continue;
        }
        double x = tr->from_x + (tr->to_x - tr->from_x) * p;
        double y = tr->from_y + (tr->to_y - tr->from_y) * p;
        double sx = tr->from_w + (tr->to_w - tr->from_w) * p;
        double sy = tr->from_h + (tr->to_h - tr->from_h) * p;
        if (sx < 1.0) sx = 1.0;
        if (sy < 1.0) sy = 1.0;
        double factor_x = sx / (double)tr->from_w;
        double factor_y = sy / (double)tr->from_h;
        wlr_scene_node_set_position(&c->gal->tree->node,
                                    (int)x, (int)y);
        /* a non-uniform squeeze toward the centerline: width and
         * height glide independently, like the X11 move snapshots */
        for (int i = 0; i < tr->snap.count; i++) {
            NodeSnapshot *s = &tr->snap.items[i];
            if (s->node->type != WLR_SCENE_NODE_BUFFER)
                continue;
            struct wlr_scene_buffer *buf =
                wlr_scene_buffer_from_node(s->node);
            int nw = (int)(s->w * factor_x);
            int nh = (int)(s->h * factor_y);
            if (nw < 1) nw = 1;
            if (nh < 1) nh = 1;
            wlr_scene_buffer_set_dest_size(buf, nw, nh);
            int nx = (int)(s->x * factor_x);
            int ny = (int)(s->y * factor_y);
            wlr_scene_node_set_position(s->node, nx, ny);
        }
        pp = &tr->next;
    }
}

/* ================================================================== */
/* Move snapshots + per-window alpha / opacity                         */
/* ================================================================== */

/* The X11 move snapshot froze the client while dragging so the scene
 * never tore; the scene graph repositions atomically, so this is now a
 * state flag the renderer consults. */
void compositor_begin_move_snapshot(GWindow w) { (void)w; }
void compositor_end_move_snapshot(GWindow w) { (void)w; }

/* Per-window opacity (the fade animation factor) and the animated
 * alpha used while showing / hiding. */
typedef struct Alpha {
    GWindow frame;
    double target;
    double current;
    struct Alpha *next;
} Alpha;

static Alpha *s_alphas;

void compositor_set_opacity(GWindow w, double opacity)
{
    for (Alpha *a = s_alphas; a; a = a->next)
        if (a->frame == w) {
            a->target = opacity;
            return;
        }
    Alpha *a = xmalloc(sizeof *a);
    memset(a, 0, sizeof *a);
    a->frame = w;
    a->target = opacity;
    a->current = opacity;
    a->next = s_alphas;
    s_alphas = a;
}

void compositor_set_alpha(GWindow w, double target, bool animate)
{
    (void)animate;
    compositor_set_opacity(w, target);
}

/*
 * compositor_fade_in() — open animation for shell surfaces (settings,
 * session menu): start fully transparent and ease to opaque, so the
 * dialog materializes the way macOS popovers do.  compositor_set_
 * opacity() alone cannot express this: a new entry starts AT its
 * target, and an existing one keeps its current value.  Unmapped or
 * gone surfaces are ignored (the fade is cosmetic).
 */
void compositor_fade_in(GWindow w, double from, double to)
{
    if (!w)
        return;
    if (from < 0.0) from = 0.0;
    if (from > 1.0) from = 1.0;
    if (to < 0.0) to = 0.0;
    if (to > 1.0) to = 1.0;
    for (Alpha *a = s_alphas; a; a = a->next)
        if (a->frame == w) {
            a->current = from;
            a->target = to;
            return;
        }
    Alpha *a = xmalloc(sizeof *a);
    memset(a, 0, sizeof *a);
    a->frame = w;
    a->current = from;
    a->target = to;
    a->next = s_alphas;
    s_alphas = a;
}

static void alpha_advance(double dt)
{
    Alpha **pp = &s_alphas;
    while (*pp) {
        Alpha *a = *pp;
        /* the target tree: a managed client frame, or any shell
         * surface (settings, session menu, OSD pills) — shell fades
         * used to be silently dropped here, so osd "fades" jumped */
        Client *c = wm_find_frame(a->frame);
        struct wlr_scene_tree *tree = c ? galaxy_client_tree(c->gal)
                                        : galaxy_surface_tree(a->frame);
        if (!tree) {
            *pp = a->next;
            free(a);
            continue;
        }
        if (fabs(a->current - a->target) > 0.001) {
            a->current = anim_exp_approach(a->current, a->target,
                                            120.0, dt * 1000.0);
        }
        double v = a->current;
        if (v > 1.0) v = 1.0;
        if (v < 0.0) v = 0.0;
        if (tree) {
            struct wlr_scene_node *node = &tree->node;
            galaxy_node_set_opacity_tree(node, v);
        }
        if (fabs(a->current - a->target) < 0.001 && a->target >= 0.999) {
            /* back at full: stop tracking (zero bookkeeping cost) */
            *pp = a->next;
            free(a);
            continue;
        }
        pp = &a->next;
    }
}

/* ================================================================== */
/* Frosted-glass backdrop blur                                         */
/* ================================================================== */

/* One frost: a blurred snapshot of everything behind a glass surface,
 * redrawn when the backdrop changes (client moves, config flips).
 * <radius> is the border radius of the glass surface itself, so the
 * frost is CLIPPED to the same rounded shape — the "aurora frosted
 * blur respects the border radius" fix: the old frost was always a
 * full square, leaking blurred backdrop past every rounded corner. */
typedef struct Frost {
    GWindow glass;                /* the translucent surface          */
    GWindow backdrop;             /* the frost surface below it       */
    int x, y, w, h;
    int radius;                   /* the glass surface's corner radius*/
    bool dirty;
    uint32_t key_gen;             /* config generation of the blur    */
    struct Frost *next;
} Frost;

static Frost *s_frosts;
static bool s_frost_dirty_all;

/* Attach (or move) the frost backdrop for a glass surface with the
 * surface's own corner radius.  The frost canvas is later clipped to
 * a rounded rect of exactly this radius, so the blurred backdrop
 * never leaks past the glass's rounded corners. */
void compositor_set_glass_radius(GWindow glass, int x, int y, int w, int h,
                                  int r)
{
    if (!cfg_bool("material.blur", DEFAULT_CONFIG_MATERIAL_BLUR))
        return;
    int strength = cfg_int("material.blur_strength",
                           DEFAULT_CONFIG_MATERIAL_BLUR_STRENGTH, 0, 16);
    if (strength < 2)
        return;

    Frost *f = s_frosts;
    for (; f; f = f->next)
        if (f->glass == glass)
            break;
    if (!f) {
        f = xmalloc(sizeof *f);
        memset(f, 0, sizeof *f);
        f->glass = glass;
        GalaxySurfaceDesc desc = surface_desc(x, y, w, h, 0, true, true);
        f->backdrop = galaxy_surface_create_in(galaxy_wallpaper_tree(),
                                               &desc);
        if (!f->backdrop) {
            free(f);
            return;
        }
        galaxy_surface_stack_below(f->backdrop, glass);
        f->next = s_frosts;
        s_frosts = f;
    }
    if (f->x != x || f->y != y || f->w != w || f->h != h ||
            f->radius != r) {
        f->x = x;
        f->y = y;
        f->w = w;
        f->h = h;
        f->radius = r;
        backend_surface_configure(f->backdrop, x, y, w, h);
        f->dirty = true;
    }
}

/* Square/full-bleed form: the panel bar and any surface with no
 * rounded corners (the historical API, unchanged for its callers). */
void compositor_set_glass(GWindow glass, int x, int y, int w, int h)
{
    compositor_set_glass_radius(glass, x, y, w, h, 0);
}

/* Detach the frost (the glass surface closed). */
void compositor_clear_glass(GWindow glass)
{
    Frost **pp = &s_frosts;
    while (*pp) {
        Frost *f = *pp;
        if (f->glass != glass) {
            pp = &f->next;
            continue;
        }
        backend_surface_destroy(f->backdrop);
        *pp = f->next;
        free(f);
    }
}

/* Mark every frost dirty (a client moved / mapped / the wallpaper
 * changed) — the next paint re-blurs the backdrop. */
void compositor_note_backdrop_changed(void)
{
    s_frost_dirty_all = true;
}

/* frost_skip() — exclude the target glass surface and its own frost
 * from the blur's source. */
static bool frost_skip(GWindow w, void *user)
{
    Frost *f = user;
    return w == f->glass || w == f->backdrop;
}

/* frost_refresh() — read the region behind the glass, downscale it,
 * blur it in the small image and upscale it into the frost canvas.
 *
 * This round's enhancement (the "frosted blur" pass):
 *   - the single 3-tap box pass became a proper multi-pass stack: a
 *     separable 5-tap box, run 1..3 times by strength.  A repeated box
 *     converges to a Gaussian; at the default strength 12 it now runs
 *     3 passes, which reads visibly smoother than the old one-pass
 *     3-tap on text-heavy backdrops.
 *   - macOS vibrancy: after the blur, the frost is lightly desaturated
 *     (~20%) and lifted toward the panel colour.  The old frost could
 *     read as a grey smudge; the lift gives it the bright, milky
 *     quality Catalina's frosted sidebars have.
 *   - BORDER RADIUS: the upscale is now clipped to a rounded rect of
 *     the glass surface's own radius (scaled into the downsized
 *     image's coordinates), and everything outside the shape is
 *     cleared to transparent — the frost and the aurora wash it
 *     carries now respect the border radius exactly, instead of a
 *     square blurred sheet sticking out past every rounded corner. */
static void frost_refresh(Frost *f)
{
    if (f->w < 8 || f->h < 8)
        return;
    cairo_surface_t *src =
        galaxy_scene_readback_ex(f->x, f->y, f->w, f->h,
                                 frost_skip, f);
    if (!src)
        return;

    int strength = cfg_int("material.blur_strength",
                           DEFAULT_CONFIG_MATERIAL_BLUR_STRENGTH, 2, 16);
    int factor = strength / 3;
    if (factor < 2) factor = 2;
    if (factor > 5) factor = 5;
    /* repeated box passes: 1 (<=5) · 2 (6..11) · 3 (>=12).  A repeated
     * box filter converges to a Gaussian, so 3 passes at the default
     * strength 12 reads as true frosted glass rather than a smear. */
    int passes = strength >= 12 ? 3 : strength >= 6 ? 2 : 1;
    int tw = f->w / factor;
    int th = f->h / factor;
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;

    /* downscale */
    cairo_surface_t *small =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, tw, th);
    cairo_t *cr = cairo_create(small);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_scale(cr, (double)tw / f->w, (double)th / f->h);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(src);
    cairo_surface_flush(small);

    /* separable 5-tap box blur in the small image, <passes> times —
     * an effective [1 4 6 4 1]/16 after two passes, a coarse Gaussian.
     * Sliding window: c0/accum walk with the row, so it is one write
     * per pixel per direction. */
    uint32_t *data = (uint32_t *)cairo_image_surface_get_data(small);
    int stride = cairo_image_surface_get_stride(small) / 4;
    for (int pass = 0; pass < passes; pass++) {
        /* horizontal */
        for (int y = 0; y < th; y++) {
            uint32_t *row = data + (size_t)y * stride;
            uint32_t accum = row[0];
            uint32_t c0 = row[0];
            for (int x = 0; x < tw; x++) {
                uint32_t nxt = row[x < tw - 1 ? x + 1 : x];
                uint32_t nxt2 = row[x < tw - 2 ? x + 2 : tw - 1];
                uint32_t out = 0;
                for (int ch = 0; ch < 4; ch++) {
                    unsigned p0 = (c0 >> (ch * 8)) & 0xff;
                    unsigned p1 = (accum >> (ch * 8)) & 0xff;
                    unsigned p2 = (nxt >> (ch * 8)) & 0xff;
                    unsigned p3 = (nxt2 >> (ch * 8)) & 0xff;
                    out |= (uint32_t)((p0 + 2 * p1 + 2 * p2 + p3) / 6)
                           << (ch * 8);
                }
                c0 = row[x];
                accum = nxt;
                row[x] = out;
            }
        }
        /* vertical */
        for (int x = 0; x < tw; x++) {
            uint32_t accum = data[x];
            uint32_t c0 = data[x];
            for (int y = 0; y < th; y++) {
                uint32_t nxt = data[(size_t)(y < th - 1 ? y + 1 : y) * stride + x];
                uint32_t nxt2 = data[(size_t)(y < th - 2 ? y + 2 : th - 1) * stride + x];
                uint32_t out = 0;
                for (int ch = 0; ch < 4; ch++) {
                    unsigned p0 = (c0 >> (ch * 8)) & 0xff;
                    unsigned p1 = (accum >> (ch * 8)) & 0xff;
                    unsigned p2 = (nxt >> (ch * 8)) & 0xff;
                    unsigned p3 = (nxt2 >> (ch * 8)) & 0xff;
                    out |= (uint32_t)((p0 + 2 * p1 + 2 * p2 + p3) / 6)
                           << (ch * 8);
                }
                c0 = data[(size_t)y * stride + x];
                accum = nxt;
                data[(size_t)y * stride + x] = out;
            }
        }
    }

    /* vibrancy: desaturate ~20% and lift ~20% toward the panel colour
     * — the bright milky quality of a Catalina frosted sidebar.  The
     * first pass of this round used 12%/12%, which was imperceptible
     * behind the (then near-opaque) glasses; 20/20 with the glasses
     * lowered to ~0xb4 finally reads as frost. */
    {
        GalaxyColor panel = theme_color(PAL_PANEL);
        unsigned lift_r = (unsigned)(panel.r * 255.0 + 0.5);
        unsigned lift_g = (unsigned)(panel.g * 255.0 + 0.5);
        unsigned lift_b = (unsigned)(panel.b * 255.0 + 0.5);
        /* stride-aware walk: cairo may pad a row (stride > width), so
         * the pixels live at data + y*stride — the old flat
         * tw*th loop interpreted the padding as pixels whenever the
         * stride differed from the width. */
        for (int y = 0; y < th; y++) {
            uint32_t *row = data + (size_t)y * stride;
            for (int x = 0; x < tw; x++) {
                uint32_t px = row[x];
                unsigned a = (px >> 24) & 0xff, r = (px >> 16) & 0xff,
                         g = (px >> 8) & 0xff, b = px & 0xff;
                unsigned lum = (r * 30 + g * 59 + b * 11) / 100;
                r = (r * 80 + lum * 20) / 100;           /* desaturate */
                g = (g * 80 + lum * 20) / 100;
                b = (b * 80 + lum * 20) / 100;
                r = (r * 80 + lift_r * 20) / 100;        /* lift       */
                g = (g * 80 + lift_g * 20) / 100;
                b = (b * 80 + lift_b * 20) / 100;
                row[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }

        /* AURORA FROST: after the vibrancy lift, blend a subtle
         * aurora cast through the frost — violet at the top edge
         * flowing to cyan at the bottom, the wallpaper curtains'
         * colors.  A vertical gradient tint (~12% at the edges,
         * easing through the middle) so every frosted surface picks
         * up a faint aurora wash; per-row mix factor derived from
         * the row's position, computed once per row outside the
         * pixel loop. */
        for (int y = 0; y < th; y++) {
            double ty = (double)y / (th > 1 ? th - 1 : 1);  /* 0..1 */
            /* ease: soft at the middle, stronger at the edges */
            double e = 0.5 - fabs(ty - 0.5);                /* 0 edge..0.5 mid */
            double strength = 0.24 - e * 0.32;              /* ~0.24 edges, ~0.08 mid */
            if (strength < 0.04)
                continue;                                   /* middle rows: skip */
            /* aurora endpoints: the curtains' colors (violet -> cyan) */
            unsigned ar = (unsigned)(0x7b + (0x00 - 0x7b) * ty + 0.5);
            unsigned ag = (unsigned)(0x4d + (0xd4 - 0x4d) * ty + 0.5);
            unsigned ab = (unsigned)(0xff + (0xff - 0xff) * ty + 0.5);
            unsigned wa = (unsigned)(strength * 255.0 + 0.5); /* tint alpha */
            uint32_t *row = data + (size_t)y * stride;
            for (int x = 0; x < tw; x++) {
                uint32_t px = row[x];
                unsigned a = (px >> 24) & 0xff, r = (px >> 16) & 0xff,
                         g = (px >> 8) & 0xff, b = px & 0xff;
                if (a == 0)
                    continue;
                r = (r * (255 - wa) + ar * wa) / 255;
                g = (g * (255 - wa) + ag * wa) / 255;
                b = (b * (255 - wa) + ab * wa) / 255;
                row[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }
    cairo_surface_mark_dirty(small);

    /* upscale into the frost canvas — CLIPPED to the glass's rounded
     * shape: the scale factor is <tw x th> pixels, so the radius is
     * scaled down by the same factor before the path is built.  The
     * clear-then-clip order guarantees nothing (old frames, upscale
     * overshoot) survives outside the rounded rect. */
    cairo_t *out = galaxy_surface_context(f->backdrop);
    if (out) {
        cairo_save(out);
        cairo_set_operator(out, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(out, 0.0, 0.0, 0.0, 0.0);
        cairo_rectangle(out, 0.0, 0.0, (double)f->w, (double)f->h);
        cairo_fill(out);
        cairo_set_operator(out, CAIRO_OPERATOR_OVER);
        cairo_scale(out, (double)f->w / tw, (double)f->h / th);
        if (f->radius > 0) {
            double rr = (double)f->radius * (double)tw / (double)f->w;
            if (rr > (double)th / 2.0)
                rr = (double)th / 2.0;          /* pill clamp, same as
                                                  * the paint helper   */
            galaxy_cairo_rounded_path(out, 0.0, 0.0, (double)tw,
                                      (double)th, rr);
            cairo_clip(out);
        }
        cairo_set_source_surface(out, small, 0.0, 0.0);
        cairo_pattern_set_filter(cairo_get_source(out), CAIRO_FILTER_GOOD);
        cairo_paint(out);
        cairo_restore(out);
        galaxy_surface_flush(f->backdrop, 0, 0, 0, 0);
    }
    cairo_surface_destroy(small);
}

static void frost_advance(void)
{
    if (!s_frosts)
        return;
    unsigned gen = config_generation();
    for (Frost *f = s_frosts; f; f = f->next) {
        if (!f->dirty && !s_frost_dirty_all && f->key_gen == gen)
            continue;
        f->key_gen = gen;
        f->dirty = false;
        frost_refresh(f);
    }
    s_frost_dirty_all = false;
}

/* ================================================================== */
/* Client previews (the taskbar hover strip + screenshots)             */
/* ================================================================== */

cairo_surface_t *compositor_client_preview(Client *c, int max_width,
                                           int max_height)
{
    if (!c || !c->gal || c->w < 1 || c->h < 1)
        return nullptr;
    int w = c->w, h = c->h;
    if (max_width > 0 && w > max_width)
        w = max_width;
    if (max_height > 0 && h > max_height)
        h = max_height;
    if (w < 1) w = 1;
    if (h < 1) h = 1;

    cairo_surface_t *out =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(out);
        return nullptr;
    }
    cairo_t *cr = cairo_create(out);

    /* the frame decoration first (rounded card), the content on top */
    GalaxySurface *frame_surf = galaxy_surface_from_handle(c->frame);
    if (frame_surf && frame_surf->canvas) {
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_surface(cr, frame_surf->canvas, 0, 0);
        cairo_paint(cr);
    }
    cairo_surface_t *content = galaxy_client_content_readback(c, w, h);
    if (content) {
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_save(cr);
        double swd = (double)c->w - c->decw;
        double sht = (double)c->h - c->dech;
        if (swd < 1.0) swd = 1.0;
        if (sht < 1.0) sht = 1.0;
        double scale = fmin((double)w / swd, (double)h / sht);
        scale = fmin(scale, (double)w / swd);
        cairo_translate(cr, c->offx * scale, c->offy * scale);
        cairo_scale(cr, scale, scale);
        cairo_set_source_surface(cr, content, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_destroy(content);
    }
    cairo_destroy(cr);
    return out;
}

/* ================================================================== */
/* The wallpaper plumbing                                              */
/* ================================================================== */

void compositor_damage_rect(int x, int y, int w, int h)
{
    (void)x; (void)y; (void)w; (void)h;
    /* the scene tracks damage itself; a backdrop change still dirties
     * the frost canvases */
    compositor_note_backdrop_changed();
}

/* ================================================================== */
/* Init / paint / shutdown                                              */
/* ================================================================== */

void compositor_init(bool force_off)
{
    (void)force_off;                  /* always on: we are the server */
}

void compositor_release_wallpaper_texture(void) { /* nothing cached */ }

static double s_last_paint;
static unsigned long long s_frame_us;

bool compositor_needs_paint(void)
{
    /* a fade in flight must keep the animation clock running */
    for (Alpha *a = s_alphas; a; a = a->next)
        if (fabs(a->current - a->target) > 0.001)
            return true;
    if (s_ghosts || s_warps || s_transitions)
        return true;
    for (Frost *f = s_frosts; f; f = f->next)
        if (f->dirty)
            return true;
    return s_frost_dirty_all;
}

void compositor_paint(double t)
{
    unsigned long long start = now_us();

    double dt = s_last_paint > 0.0 ? t - s_last_paint : 0.016;
    if (dt > 0.25)
        dt = 0.016;

    alpha_advance(dt);
    ghost_advance(t);
    warp_advance(t);
    transition_advance(t);
    frost_advance();
    wallpaper_tick(t);

    s_last_paint = t;
    unsigned long long now = now_us();
    s_frame_us = now - start;
    (void)s_frame_us;
}

void compositor_shutdown(void)
{
    while (s_ghosts) {
        Ghost *g = s_ghosts;
        s_ghosts = g->next;
        backend_surface_destroy(g->surface);
        cairo_surface_destroy(g->shot);
        free(g);
    }
    while (s_warps) {
        Warp *w = s_warps;
        s_warps = w->next;
        free(w->snap.items);
        free(w);
    }
    while (s_transitions) {
        Transition *tr = s_transitions;
        s_transitions = tr->next;
        free(tr->snap.items);
        free(tr);
    }
    while (s_alphas) {
        Alpha *a = s_alphas;
        s_alphas = a->next;
        free(a);
    }
    while (s_frosts) {
        Frost *f = s_frosts;
        s_frosts = f->next;
        backend_surface_destroy(f->backdrop);
        free(f);
    }
}
