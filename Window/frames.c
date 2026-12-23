/*
 * frames.c — frame decoration (Window/): Material chrome — rounded
 * cards with solid surface-colored decoration and Mac-style
 * traffic-light controls — plus pointer-driven move/resize,
 * double-click maximize.
 *
 * The Wayland port: a frame is one scene tree per managed client.  The
 * tree holds a canvas-backed buffer node (the decoration, painted by
 * frame_draw exactly like before) with the client's own surface tree
 * placed above it at the content offset.  The canvas node carries the
 * CLIENT_DECO tag, the content tree the CLIENT_CONTENT tag, so the
 * backend's input router can tell a title-bar press from application
 * content.  Rounded corners are transparent canvas pixels; the input
 * shape (frame_shape_rectangles) is installed as the frame surface's
 * input region, exactly the XShape port.
 */
#include "galaxy/galaxy.h"
#include "galaxy/cairo_draw.h"
#include "galaxy/wayland_internal.h"

#include <wlr/types/wlr_scene.h>

/* What an in-progress pointer drag is doing to a client. */
enum { DRAG_NONE, DRAG_MOVE, DRAG_RESIZE };
/* Which edges a resize drag pulls, as a bitmask (EDGE_T|EDGE_L etc.). */
enum { EDGE_T = 1, EDGE_B = 2, EDGE_L = 4, EDGE_R = 8 };
enum { CONTROL_CLOSE_X = 18, CONTROL_MINIMIZE_X = 40,
       CONTROL_MAXIMIZE_X = 62, CONTROL_RADIUS = 7 };

/*
 * drag — state of the pointer drag currently in progress (at most one
 * pointer exists, so one global is enough).  Everything the motion
 * handler needs: the client, the mode, the edges, the pointer position
 * and the client geometry, all captured at grab time.
 */
static struct {
    Client *c;                     /* the dragged client (nullptr = none) */
    int     mode;                  /* DRAG_NONE / MOVE / RESIZE         */
    int     edge;                  /* resize: which edges move           */
    int     px, py;             /* pointer at grab start (root coords)  */
    int     lx, ly;             /* pointer's latest position (snapping) */
    int     ox, oy, ow, oh;     /* geometry at grab start                */
} drag;

static Client *last_click_client;
static unsigned last_click_time;

/* The resize cursor matching an edge bitmask (the XCursor name). */
static const char *cursor_name_for(int edge)
{
    switch (edge) {
    case EDGE_T | EDGE_L: return "top_left_corner";
    case EDGE_T | EDGE_R: return "top_right_corner";
    case EDGE_B | EDGE_L: return "bottom_left_corner";
    case EDGE_B | EDGE_R: return "bottom_right_corner";
    case EDGE_T:          return "top_side";
    case EDGE_B:          return "bottom_side";
    case EDGE_L:          return "left_side";
    case EDGE_R:          return "right_side";
    case 0:               return "fleur";
    default:              return "left_ptr";
    }
}

bool frame_dragging(void)
{
    return drag.c != nullptr;
}

Client *frame_drag_client(void)
{
    return drag.c;
}

/*
 * frame_radius() — the configured window corner radius (galaxy.conf
 * [material] corner_radius, 0..24, default 16), read once.  The canvas
 * is always ARGB on the wlroots backend, so rounded corners always
 * render.
 */
static int frame_radius(void)
{
    static int r = -1;
    static unsigned gen = 0;
    if (r < 0 || gen != config_generation()) {
        r = cfg_int("material.corner_radius",
                    DEFAULT_CONFIG_MATERIAL_CORNER_RADIUS, 0, 24);
        gen = config_generation();
    }
    return r;
}

int frame_corner_radius(void)
{
    return frame_radius();
}

int frame_client_corner_radius(const Client *c)
{
    return c && (c->fullscreen || c->dock) ? 0 : frame_radius();
}

static bool frame_title_left(void)
{
    const char *position = cfg_str("windows.titlebar_position", "top");
    return position && strcasecmp(position, "left") == 0;
}

static void frame_set_decoration(Client *c)
{
    if (c->dock) {
        /* Docks are adopted frameless — the shell's own policy. */
        c->decw = 0;
        c->dech = 0;
        c->offx = 0;
        c->offy = 0;
    } else if (frame_title_left()) {
        c->decw = GALAXY_TITLE_H + GALAXY_BORDER;
        c->dech = 2 * GALAXY_BORDER;
        c->offx = GALAXY_TITLE_H;
        c->offy = GALAXY_BORDER;
    } else {
        c->decw = 2 * GALAXY_BORDER;
        c->dech = GALAXY_TITLE_H + GALAXY_BORDER;
        c->offx = GALAXY_BORDER;
        c->offy = GALAXY_TITLE_H;
    }
}

static int rounded_corner_inset(int radius, int row)
{
    double dy = radius - row - 0.5;
    double inside = sqrt(radius * radius - dy * dy);
    int inset = (int)ceil(radius - inside - 0.5);
    return inset > 0 ? inset : 0;
}

/* The rounded-corner input shape as plain rectangles (the XShape
 * input-region port: GalaxyRect now, not XRectangle). */
int frame_shape_rectangles(int width, int height,
                           GalaxyRect *rects, int capacity)
{
    int radius = frame_corner_radius();
    if (radius < 1 || width < 2 || height < 2)
        return 0;
    if (radius > width / 2)
        radius = width / 2;
    if (radius > height / 2)
        radius = height / 2;
    if (radius < 1 || capacity < 2 * radius + 1)
        return 0;

    int count = 0;
    for (int row = 0; row < radius; row++) {
        int inset = rounded_corner_inset(radius, row);
        rects[count++] = (GalaxyRect){
            .x = inset, .y = row,
            .width = width - 2 * inset, .height = 1,
        };
    }
    int middle_height = height - 2 * radius;
    if (middle_height > 0)
        rects[count++] = (GalaxyRect){ .x = 0, .y = radius,
            .width = width, .height = middle_height };
    for (int row = 0; row < radius; row++) {
        int inset = rounded_corner_inset(radius, radius - 1 - row);
        rects[count++] = (GalaxyRect){
            .x = inset, .y = height - radius + row,
            .width = width - 2 * inset, .height = 1,
        };
    }
    return count;
}

static void frame_apply_shape(Client *c)
{
    GalaxyRect rects[49];
    int count = frame_client_corner_radius(c) > 0
        ? frame_shape_rectangles(c->w, c->h, rects, 49) : 0;
    if (count > 0)
        backend_surface_input_region(c->frame, rects, count);
    else
        backend_surface_input_region(c->frame, nullptr, 0);
}

/* ------------------------------------------------------------------ */
/* Frame creation / destruction                                         */
/* ------------------------------------------------------------------ */

/*
 * frame_create() — build the frame around a new client.
 *
 * Computes the decoration extents, picks a sensible initial position
 * (a small cascade so successive windows don't stack exactly) and
 * clamps it on screen and below the panel.  Then creates the client's
 * scene tree: the decoration canvas at its base and the client's
 * surface tree above, at the content offset.
 */
void frame_create(Client *c)
{
    frame_set_decoration(c);
    c->hovered_control = -1;

    /* the client's current content size */
    int cw = 1, ch = 1;
    galaxy_client_content_size(c->gal, &cw, &ch);
    c->w = cw + c->decw;                    /* frame = content + decor */
    c->h = ch + c->dech;
    if (c->w < 1) c->w = 1;
    if (c->h < 1) c->h = 1;

    static int cascade = 0;                 /* successive windows offset */
    int px = 56 + (cascade % 8) * 38;
    int py = panel_height() + 28 + (cascade % 8) * 30;
    cascade++;
    /* Keep windows on screen and below the panel.  Overlapping the dock
     * is allowed — the bar renders above any window. */
    if (px + c->w > sw - 4) px = (c->w < sw - 8) ? 4 : 4;
    if (px < 4) px = 4;
    if (py < panel_height() + 4) py = panel_height() + 4;
    if (py + c->h > sh - 4)
        py = panel_height() + 4;
    c->x = px;
    c->y = py;

    /* the client's scene tree in the client layer */
    c->gal->tree = galaxy_clients_tree_at(c);
    wlr_scene_node_set_position(&c->gal->tree->node, c->x, c->y);

    /* the decoration canvas: one shell surface parented inside the
     * client tree, covering the whole frame */
    GalaxySurfaceDesc desc = surface_desc(
        0, 0, c->w, c->h,
        GEM_PRESS | GEM_RELEASE | GEM_MOTION | GEM_ENTER | GEM_LEAVE,
        true, true);
    c->frame = galaxy_surface_create_in(c->gal->tree, &desc);
    galaxy_surface_set_deco(c->frame, c);
    backend_surface_map(c->frame);            /* starts disabled */

    /* the client's own surface tree, above the decoration */
    c->gal->content_tree = galaxy_client_attach_content(c->gal,
                                                        c->gal->tree);
    if (c->gal->content_tree) {
        wlr_scene_node_set_position(&c->gal->content_tree->node,
                                     c->offx, c->offy);
        galaxy_node_tag(&c->gal->content_tree->node,
                        GALAXY_NODE_CLIENT_CONTENT, c);
        /* content sits above the decoration */
        wlr_scene_node_raise_to_top(&c->gal->content_tree->node);
    }

    frame_apply_shape(c);
    frame_sync_client(c);
}

void frame_destroy(Client *c)
{
    if (!c)
        return;
    if (c->frame) {
        backend_surface_destroy(c->frame);
        c->frame = 0;
    }
    if (c->gal && c->gal->tree) {
        wlr_scene_node_destroy(&c->gal->tree->node);
        c->gal->tree = nullptr;
        c->gal->content_tree = nullptr;
    }
}

/* ------------------------------------------------------------------ */
/* Show / hide (workspace switching)                                    */
/* ------------------------------------------------------------------ */

void frame_show(Client *c)
{
    c->hidden = false;
    if (c->gal && c->gal->tree)
        wlr_scene_node_set_enabled(&c->gal->tree->node, true);
}

void frame_hide(Client *c)
{
    frame_cancel_drag(c);
    c->hidden = true;
    c->hovered_control = -1;
    if (c->gal && c->gal->tree)
        wlr_scene_node_set_enabled(&c->gal->tree->node, false);
}

void frame_iconify(Client *c)
{
    frame_cancel_drag(c);
    c->hovered_control = -1;
    if (c->gal && c->gal->tree)
        wlr_scene_node_set_enabled(&c->gal->tree->node, false);
}

/* ------------------------------------------------------------------ */
/* Geometry                                                             */
/* ------------------------------------------------------------------ */

void frame_effective_extents(const Client *c,
                             int *left, int *right,
                             int *top, int *bottom)
{
    /* CSD insets are a Wayland-internal matter: the client renders
     * its own margins inside its buffer.  Zero here, always. */
    (void)c;
    if (left) *left = 0;
    if (right) *right = 0;
    if (top) *top = 0;
    if (bottom) *bottom = 0;
}

bool frame_client_extents_supported(const Client *c)
{
    (void)c;
    return false;
}

/*
 * frame_sync_client() — fit the client's surface into the frame
 * interior: configure the toplevel to (c->w - decw) x (c->h - dech)
 * and place the content tree at the content offset.
 */
void frame_sync_client(Client *c)
{
    if (!c->gal)
        return;
    if (c->fullscreen) {
        galaxy_client_configure(c->gal, c->x, c->y, c->w, c->h);
        if (c->gal->content_tree)
            wlr_scene_node_set_position(&c->gal->content_tree->node,
                                        0, 0);
        return;
    }
    int width = c->w - c->decw;              /* the content area */
    int height = c->h - c->dech;
    galaxy_client_configure(c->gal, c->x, c->y, width, height);
    if (c->gal->content_tree)
        wlr_scene_node_set_position(&c->gal->content_tree->node,
                                    c->offx, c->offy);
}

/*
 * frame_send_configure() — tell the client its geometry (the xdg
 * configure / the XWayland configure).
 */
void frame_send_configure(Client *c)
{
    frame_sync_client(c);
}

static void frame_constrain_size(Client *c, int *width, int *height)
{
    int win_w = *width - c->decw;        /* the hinted window     */
    int win_h = *height - c->dech;

    win_w = (win_w < c->min_w) ? c->min_w : win_w;
    win_h = (win_h < c->min_h) ? c->min_h : win_h;
    if (c->max_w && win_w > c->max_w)
        win_w = c->max_w;
    if (c->max_h && win_h > c->max_h)
        win_h = c->max_h;
    /* Terminal-style resize increments are honored while the user
     * resizes, never on a maximized window. */
    if (!c->maximized && (c->inc_w > 1 || c->inc_h > 1)) {
        if (c->inc_w > 1) {
            int interior = win_w - c->base_w;
            if (interior < c->inc_w) interior = c->inc_w;
            win_w = c->base_w + (interior / c->inc_w) * c->inc_w;
        }
        if (c->inc_h > 1) {
            int interior = win_h - c->base_h;
            if (interior < c->inc_h) interior = c->inc_h;
            win_h = c->base_h + (interior / c->inc_h) * c->inc_h;
        }
    }
    *width = win_w + c->decw;
    *height = win_h + c->dech;
}

void frame_set_geometry(Client *c, int x, int y, int w, int h)
{
    if (!c->fullscreen)
        frame_constrain_size(c, &w, &h);
    if (!c->fullscreen) {                     /* fullscreen: no clamps */
        if (y < panel_height()) y = panel_height();
        if (x + w > sw && x > 4) x = (w < sw) ? sw - w : 0;
        if (x < 0) x = 0;
    }
    if (c->x == x && c->y == y && c->w == w && c->h == h) {
        frame_apply_shape(c);
        frame_sync_client(c);
        return;                                /* no change, no round trip */
    }
    c->x = x; c->y = y; c->w = w; c->h = h;
    if (c->gal && c->gal->tree)
        wlr_scene_node_set_position(&c->gal->tree->node, x, y);
    galaxy_surface_resize_canvas(c->frame, w, h);
    frame_apply_shape(c);
    frame_sync_client(c);
    frame_draw(c);   /* the resized canvas is blank until repainted */
}

void frame_reconfigure_all(void)
{
    for (Client *c = g_clients; c; c = c->next)
        if (!c->dock)
            frame_update_decoration(c);
    wm_arrange();
}

void frame_update_decoration(Client *c)
{
    int client_w = c->w - c->decw, client_h = c->h - c->dech;
    int old_decw = c->decw, old_dech = c->dech;
    frame_set_decoration(c);
    if (c->fullscreen || c->maximized) {
        c->save_w += c->decw - old_decw;
        c->save_h += c->dech - old_dech;
    }
    if (c->fullscreen || c->maximized)
        frame_set_geometry(c, c->x, c->y, c->w, c->h);
    else
        frame_set_geometry(c, c->x, c->y,
                           client_w + c->decw, client_h + c->dech);
    frame_draw(c);
}

/* ------------------------------------------------------------------ */
/* Decoration                                                           */
/* ------------------------------------------------------------------ */

/*
 * draw_text_clipped() — helper: draw a title truncated (from the
 * right) with no ellipsis when it exceeds <maxw> pixels.
 */
static void draw_text_clipped(GWindow w, GFont *f, int x, int y,
                              const char *s, int maxw, XRenderColor col)
{
    if (!f || text_width(f, s) <= maxw) {      /* fits as-is */
        draw_text(w, f, x, y, s, col);
        return;
    }
    char buf[160];
    size_t n = strlen(s);
    if (n >= sizeof buf) n = sizeof buf - 1;
    memcpy(buf, s, n);
    buf[n] = '\0';
    while (n > 1 && text_width(f, buf) > maxw)
        buf[--n] = '\0';                      /* chop until it fits */
    draw_text(w, f, x, y, buf, col);
}

/*
 * frame_draw() — repaint the frame's solid-surface chrome.
 *
 * The decorated frame is one rounded "card" (corner radius from
 * galaxy.conf [material] corner_radius), using one solid surface color
 * for both its background and edge, with Mac-style controls and a
 * centered clipped title.  Fullscreen clients and docks draw no
 * decoration.
 */
void frame_draw(Client *c)
{
    if (!c->frame || c->dock)
        return;
    GWindow f = c->frame;
    int W = c->w, H = c->h;
    c->frame_draw_w = W;
    c->frame_draw_h = H;
    galaxy_cairo_resize(f, W, H);
    bool active = (g_focused == c);            /* primary tones = focus */
    int R = frame_client_corner_radius(c);

    /* start from transparent (rounded corners leave uncovered pixels) */
    win_fill(f, rc8(0, 0, 0, 0), 0, 0, W, H);

    if (c->fullscreen) {
        c->hovered_control = -1;
        galaxy_surface_flush(f, 0, 0, 0, 0);   /* push the clear out */
        return;                          /* client covers everything */
    }

    int T = GALAXY_TITLE_H;                    /* title strip thickness */

    /* A matching edge keeps the entire decoration one solid surface color. */
    XRenderColor surface = pal(PAL_PANEL);
    win_rounded(f, surface, surface, 0, 0, W, H, R);

    bool left = frame_title_left();
    /* Mac-style close, minimize and maximize controls. */
    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, f)) {
        int center_x[3] = { CONTROL_CLOSE_X, CONTROL_MINIMIZE_X,
                            CONTROL_MAXIMIZE_X };
        int center_y[3] = { T / 2, T / 2, T / 2 };
        if (left) {
            for (int i = 0; i < 3; i++) {
                center_x[i] = T / 2;
                center_y[i] = CONTROL_CLOSE_X + i * 22;
            }
        }
        galaxy_cairo_fill_rounded(canvas.context, rc8(0xfb, 0x49, 0x34, 255),
                                  center_x[0] - CONTROL_RADIUS,
                                  center_y[0] - CONTROL_RADIUS,
                                  CONTROL_RADIUS * 2, CONTROL_RADIUS * 2,
                                  CONTROL_RADIUS);
        galaxy_cairo_fill_rounded(canvas.context, rc8(0xfa, 0xbd, 0x2f, 255),
                                  center_x[1] - CONTROL_RADIUS,
                                  center_y[1] - CONTROL_RADIUS,
                                  CONTROL_RADIUS * 2, CONTROL_RADIUS * 2,
                                  CONTROL_RADIUS);
        galaxy_cairo_fill_rounded(canvas.context, rc8(0xb8, 0xbb, 0x26, 255),
                                  center_x[2] - CONTROL_RADIUS,
                                  center_y[2] - CONTROL_RADIUS,
                                  CONTROL_RADIUS * 2, CONTROL_RADIUS * 2,
                                  CONTROL_RADIUS);
        if (c->hovered_control >= 0 && c->hovered_control < 3) {
            cairo_t *cr = canvas.context;
            double x = center_x[c->hovered_control];
            double y = center_y[c->hovered_control];
            galaxy_cairo_source(cr, rc8(60, 56, 54, 255));
            cairo_set_line_width(cr, 1.4);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            if (c->hovered_control == 0) {
                cairo_move_to(cr, x - 2.5, y - 2.5);
                cairo_line_to(cr, x + 2.5, y + 2.5);
                cairo_move_to(cr, x + 2.5, y - 2.5);
                cairo_line_to(cr, x - 2.5, y + 2.5);
            } else if (c->hovered_control == 1) {
                cairo_move_to(cr, x - 3, y);
                cairo_line_to(cr, x + 3, y);
            } else {
                cairo_rectangle(cr, x - 3, y - 3, 6, 6);
            }
            cairo_stroke(cr);
        }
        galaxy_cairo_end(&canvas);
    }

    GFont *title_font = font_get(FONT_TITLE);
    if (left) {
        int icon_size = 16;
        int icon_x = (T - icon_size) / 2;
        int icon_y = H - icon_size - 12;
        taskbar_icon_draw(f, c, icon_x, icon_y, icon_size);
        if (galaxy_cairo_begin(&canvas, f)) {
            const char *family = cfg_str("fonts.family",
                                         DEFAULT_CONFIG_FONTS_FAMILY);
            int size = cfg_int("fonts.size", DEFAULT_CONFIG_FONTS_SIZE, 8, 24) + 1;
            cairo_text_extents_t ext;
            cairo_select_font_face(canvas.context, family,
                                   CAIRO_FONT_SLANT_NORMAL,
                                   CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(canvas.context, size);
            cairo_text_extents(canvas.context, c->name, &ext);
            cairo_save(canvas.context);
            cairo_rectangle(canvas.context, 0, 80, T, fmax(0, H - 120));
            cairo_clip(canvas.context);
            cairo_translate(canvas.context, T / 2,
                            88 + (H - 88 - 40) / 2);
            cairo_rotate(canvas.context, -M_PI / 2);
            XRenderColor text_color =
                active ? pal(PAL_TEXT) : pal(PAL_TEXT_DIM);
            cairo_set_source_rgba(canvas.context,
                                  text_color.red / 65535.0,
                                  text_color.green / 65535.0,
                                  text_color.blue / 65535.0,
                                  text_color.alpha / 65535.0);
            cairo_move_to(canvas.context, -ext.width / 2, 4);
            cairo_show_text(canvas.context, c->name);
            cairo_restore(canvas.context);
            galaxy_cairo_end(&canvas);
        }
        return;
    }

    int title_w = text_width(title_font, c->name);
    int icon_size = 16;
    int title_x = (W - title_w) / 2;
    int controls_end = CONTROL_MAXIMIZE_X + CONTROL_RADIUS + 12;
    if (title_x < controls_end)
        title_x = controls_end;
    int icon_x = W - icon_size - 12;
    int icon_y = (T - icon_size) / 2;
    if (!taskbar_icon_draw(f, c, icon_x, icon_y, icon_size)) {
        GalaxyCairo icon_canvas;
        if (galaxy_cairo_begin(&icon_canvas, f)) {
            galaxy_cairo_fill_rounded(
                icon_canvas.context, pal_icon_fallback((unsigned)c->win),
                icon_x, icon_y, icon_size, icon_size, icon_size / 4);
            galaxy_cairo_stroke_rounded(
                icon_canvas.context, rc8(0, 0, 0, 0x30),
                icon_x, icon_y, icon_size, icon_size, icon_size / 4, 1);
            galaxy_cairo_end(&icon_canvas);
        }
        const char *p = c->name;
        while (*p == ' ')
            p++;
        unsigned char initial = (unsigned char)(*p ? *p : '?');
        if (initial >= 'a' && initial <= 'z')
            initial = (unsigned char)(initial - 'a' + 'A');
        char label[] = { initial < 0x80 ? (char)initial : '?', '\0' };
        int ix = icon_x + (icon_size - text_width(title_font, label)) / 2;
        int iy = icon_y + (icon_size - font_height(title_font)) / 2 +
                 font_ascent(title_font);
        draw_text(f, title_font, ix, iy, label, pal(PAL_BG));
    }
    int title_max_w = icon_x - 8 - title_x;
    if (title_max_w < 1)
        title_max_w = 1;
    draw_text_clipped(f, title_font, title_x, T / 2 + 4, c->name,
                      title_max_w, active ? pal(PAL_TEXT) : pal(PAL_TEXT_DIM));

    /* the title (and fallback initial) are drawn after the last
     * galaxy_cairo_end, so push the frame's canvas out here */
    galaxy_surface_flush(f, 0, 0, 0, 0);
}

/*
 * frame_pointer_hover() — repaint when the pointer enters or leaves one
 * of the three titlebar controls, and update the resize cursor.
 */
void frame_pointer_hover(Client *c, int x, int y)
{
    if (!c)
        return;
    if (c->fullscreen || c->maximized || c->dock) {
        galaxy_set_cursor("left_ptr", XC_left_ptr);
        return;
    }

    int edge = 0;
    if (x >= 0 && y >= 0) {
        if (x < GALAXY_RESIZE_EDGE)          edge |= EDGE_L;
        else if (x >= c->w - GALAXY_RESIZE_EDGE) edge |= EDGE_R;
        if (y >= c->h - GALAXY_RESIZE_EDGE) edge |= EDGE_B;
        else if (y < GALAXY_RESIZE_EDGE && edge) edge |= EDGE_T;
    }
    galaxy_set_cursor(cursor_name_for(edge), 0);

    int hovered = -1;
    const int centers[] = {
        CONTROL_CLOSE_X, CONTROL_MINIMIZE_X, CONTROL_MAXIMIZE_X
    };
    if (frame_title_left() &&
            x >= GALAXY_TITLE_H / 2 - 8 && x < GALAXY_TITLE_H / 2 + 8) {
        for (int i = 0; i < 3; i++) {
            if (y >= centers[i] - 8 && y < centers[i] + 8) {
                hovered = i;
                break;
            }
        }
    } else if (!frame_title_left() &&
               y >= GALAXY_TITLE_H / 2 - 8 &&
               y < GALAXY_TITLE_H / 2 + 8) {
        for (int i = 0; i < 3; i++) {
            if (x >= centers[i] - 8 && x < centers[i] + 8) {
                hovered = i;
                break;
            }
        }
    }
    if (c->hovered_control != hovered) {
        c->hovered_control = hovered;
        frame_draw(c);
    }
}

/* ------------------------------------------------------------------ */
/* Pointer operations                                                   */
/* ------------------------------------------------------------------ */

/*
 * drag_begin() — arm one pointer drag: record the client, mode, edges
 * and both the pointer position and the geometry at grab time, then
 * take the compositor's frame-drag grab (every motion until release
 * goes to frames.c).  The grab cursor hints at the operation.
 */
static void drag_begin(Client *c, int mode, int edge, int px, int py)
{
    if (ws_tiling[c->ws] && !c->floating && !c->transient && !c->dock) {
        c->floating = true;
        wm_arrange();
    }
    galaxy_begin_frame_drag();
    galaxy_set_cursor(cursor_name_for(mode == DRAG_MOVE ? 0 : edge), 0);
    drag.c = c;
    drag.mode = mode;
    drag.edge = edge;
    drag.px = px;
    drag.py = py;
    drag.lx = px;
    drag.ly = py;
    drag.ox = c->x; drag.oy = c->y;
    drag.ow = c->w; drag.oh = c->h;
    if (mode == DRAG_MOVE)
        compositor_begin_move_snapshot(c->frame);
}

/*
 * frame_pointer_press() — a button press landed on a frame.
 *
 * Priority order: focus the client; titlebar controls win; double
 * click on the title toggles maximize (400 ms window, same client);
 * then, unless fullscreen/maximized: dragging a tiled window pops it
 * out of the layout, button 1 on the title bar starts a move, button
 * 3 anywhere starts a corner resize; finally plain presses near an
 * edge start an edge resize.
 */
void frame_pointer_press(Client *c, unsigned button, unsigned mods,
                         int x, int y, int root_x, int root_y)
{
    (void)mods;
    wm_focus(c);
    unsigned time_ms = (unsigned)(now_ms() & 0xffffffff);
    if (button != 1 && button != 3) {
        last_click_client = nullptr;
        last_click_time = 0;
        return;                                /* only left/right buttons */
    }

    int W = c->w, H = c->h;
    bool left = frame_title_left();
    bool on_title = !c->fullscreen &&
        (left ? x < GALAXY_TITLE_H : y < GALAXY_TITLE_H);

    /* traffic-light controls: close, minimize, maximize */
    if (on_title && button == 1) {
        int cx = left ? GALAXY_TITLE_H / 2 : CONTROL_CLOSE_X;
        int cy = left ? CONTROL_CLOSE_X : GALAXY_TITLE_H / 2;
        if (x >= cx - 8 && x < cx + 8 && y >= cy - 8 && y < cy + 8) {
            last_click_client = nullptr;
            last_click_time = 0;
            wm_close(c);
            return;
        }
        cx = left ? GALAXY_TITLE_H / 2 : CONTROL_MINIMIZE_X;
        cy = left ? CONTROL_MINIMIZE_X : GALAXY_TITLE_H / 2;
        if (x >= cx - 8 && x < cx + 8 && y >= cy - 8 && y < cy + 8) {
            last_click_client = nullptr;
            last_click_time = 0;
            wm_minimize(c);
            return;
        }
        cx = left ? GALAXY_TITLE_H / 2 : CONTROL_MAXIMIZE_X;
        cy = left ? CONTROL_MAXIMIZE_X : GALAXY_TITLE_H / 2;
        if (x >= cx - 8 && x < cx + 8 && y >= cy - 8 && y < cy + 8) {
            last_click_client = nullptr;
            last_click_time = 0;
            wm_set_maximized(c, !c->maximized);
            return;
        }
    }

    /* double click on the title bar toggles maximize */
    if (on_title && button == 1) {
        if (time_ms - last_click_time < 400 &&
                last_click_client == c && last_click_time) {
            wm_set_maximized(c, !c->maximized);
            last_click_time = 0;              /* swallow the triple-click too */
            last_click_client = nullptr;
            return;
        }
        last_click_time = time_ms;           /* remember this click */
        last_click_client = c;
    } else {
        last_click_time = 0;
        last_click_client = nullptr;
    }

    if (c->fullscreen || c->maximized)
        return;                                /* no drags while pinned */

    if (button == 3) {
        /* resize from the nearest corner */
        int edge = 0;
        if (x < c->w / 2)  edge |= EDGE_L; else edge |= EDGE_R;
        if (y < c->h / 2)  edge |= EDGE_T; else edge |= EDGE_B;
        drag_begin(c, DRAG_RESIZE, edge, root_x, root_y);
        return;
    }

    /* edge resize: which border is the press closest to? */
    int edge = 0;
    if (x < GALAXY_RESIZE_EDGE)                       edge |= EDGE_L;
    else if (x >= W - GALAXY_RESIZE_EDGE)             edge |= EDGE_R;
    if (y >= H - GALAXY_RESIZE_EDGE)                  edge |= EDGE_B;
    else if (y < GALAXY_RESIZE_EDGE && edge)          edge |= EDGE_T;
    if (!edge) {
        if (on_title && button == 1)               /* title drag */
            drag_begin(c, DRAG_MOVE, 0, root_x, root_y);
        return;
    }
    drag_begin(c, DRAG_RESIZE, edge, root_x, root_y);
}

/*
 * frame_begin_super_drag() — Super+button anywhere on a window: focus,
 * pop out of the tile, button 3 resizes from the nearest corner,
 * button 1 moves.
 */
void frame_begin_super_drag(Client *c, unsigned button, int x_root, int y_root)
{
    wm_focus(c);
    if (c->fullscreen || c->maximized)
        return;                                /* pinned: no drags */
    if (button == 3) {
        int edge = 0;
        if (x_root < c->x + c->w / 2) edge |= EDGE_L; else edge |= EDGE_R;
        if (y_root < c->y + c->h / 2) edge |= EDGE_T; else edge |= EDGE_B;
        drag_begin(c, DRAG_RESIZE, edge, x_root, y_root);
    } else {
        drag_begin(c, DRAG_MOVE, 0, x_root, y_root);
    }
}

/*
 * frame_begin_external_drag() — begin an interactive move/resize the
 * client requested (xdg toplevel request_move/resize and the XWayland
 * _NET_WM_MOVERESIZE messages).  <direction> is the EWMH direction
 * code (8 = move, 0..7 = resize edges, 10 = move).  The app owns the
 * initiating button press; the WM owns everything from here on.
 */
void frame_begin_external_drag(Client *c, int direction,
                               int root_x, int root_y)
{
    if (!c || c->fullscreen || c->maximized)
        return;
    int mode, edge = 0;
    switch (direction) {
    case 8:
    case 10:
        mode = DRAG_MOVE;
        break;
    case 0: mode = DRAG_RESIZE; edge = EDGE_T | EDGE_L; break;
    case 1: mode = DRAG_RESIZE; edge = EDGE_T; break;
    case 2: mode = DRAG_RESIZE; edge = EDGE_T | EDGE_R; break;
    case 3: mode = DRAG_RESIZE; edge = EDGE_R; break;
    case 4: mode = DRAG_RESIZE; edge = EDGE_B | EDGE_R; break;
    case 5: mode = DRAG_RESIZE; edge = EDGE_B; break;
    case 6: mode = DRAG_RESIZE; edge = EDGE_B | EDGE_L; break;
    case 7: mode = DRAG_RESIZE; edge = EDGE_L; break;
    case 9:
        return;                         /* keyboard resize not implemented */
    case 11:
        frame_cancel_drag(c);
        return;
    default:
        return;
    }
    wm_focus(c);
    drag_begin(c, mode, edge, root_x, root_y);
}

/* xdg / wlr edge bitmasks (WLR_EDGE_TOP etc.) → the EWMH direction. */
void frame_begin_edge_drag(Client *c, int edges, int root_x, int root_y)
{
    if (!c)
        return;
    if (!edges) {
        frame_begin_external_drag(c, 8, root_x, root_y);
        return;
    }
    /* translate a T/B/L/R bitmask to the EWMH direction code */
    static const struct { int mask; int dir; } map[] = {
        { 1 | 4, 0 }, { 1, 1 }, { 1 | 8, 2 }, { 8, 3 },
        { 2 | 8, 4 }, { 2, 5 }, { 2 | 4, 6 }, { 4, 7 },
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (map[i].mask == edges) {
            frame_begin_external_drag(c, map[i].dir, root_x, root_y);
            return;
        }
}

/*
 * frame_pointer_motion() — apply the active drag to the client.
 * MOVE: shift the frame by the pointer delta.  RESIZE: only the edges
 * in drag.edge move; the opposite sides stay put.
 */
void frame_pointer_motion(int root_x, int root_y)
{
    if (!drag.c)
        return;                                /* no drag in progress */
    int dx = root_x - drag.px;                 /* pointer delta since grab */
    int dy = root_y - drag.py;
    drag.lx = root_x;                          /* edge-tiling wants the   */
    drag.ly = root_y;                          /* release position        */
    Client *c = drag.c;

    if (drag.mode == DRAG_MOVE) {
        c->x = drag.ox + dx;
        c->y = drag.oy + dy;
        /* macOS-style rule: a window's top never crosses the top panel. */
        if (c->y < panel_height())
            c->y = panel_height();
        if (c->gal && c->gal->tree)
            wlr_scene_node_set_position(&c->gal->tree->node, c->x, c->y);
        return;
    }

    /* resize: start from the grab geometry, then pull the armed edges */
    int nx = drag.ox, ny = drag.oy, nw = drag.ow, nh = drag.oh;
    if (drag.edge & EDGE_L) { nx = drag.ox + dx; nw = drag.ow - dx; }
    if (drag.edge & EDGE_R) { nw = drag.ow + dx; }
    if (drag.edge & EDGE_T) { ny = drag.oy + dy; nh = drag.oh - dy; }
    if (drag.edge & EDGE_B) { nh = drag.oh + dy; }
    frame_constrain_size(c, &nw, &nh);
    if (drag.edge & EDGE_L)
        nx = drag.ox + drag.ow - nw;       /* keep the opposite edge fixed */
    if (drag.edge & EDGE_T)
        ny = drag.oy + drag.oh - nh;
    if ((drag.edge & EDGE_T) && ny < panel_height()) {
        ny = panel_height();
        nh = drag.oy + drag.oh - ny;
        if (nh < 1)
            nh = 1;
    }
    frame_set_geometry(c, nx, ny, nw, nh);
    frame_draw(c);
}

/*
 * frame_cancel_drag() — drop the drag state and release the
 * compositor-side frame-drag grab.
 */
void frame_cancel_drag(Client *c)
{
    if (c && last_click_client == c) {
        last_click_client = nullptr;
        last_click_time = 0;
    }
    if (!drag.c || (c && drag.c != c))
        return;
    Client *dragged = drag.c;                  /* remember across reset */
    if (drag.mode == DRAG_MOVE)
        compositor_end_move_snapshot(drag.c->frame);
    galaxy_end_frame_drag();
    galaxy_set_cursor("left_ptr", XC_left_ptr);
    drag.c = nullptr;
    drag.mode = DRAG_NONE;
    drag.edge = 0;

    if (dragged && dragged != c)
        frame_send_configure(dragged);
}

/*
 * frame_pointer_release() — the drag ends.  For move drags this is
 * where edge tiling (section 7) applies: releasing a drag with the
 * pointer near a screen edge snaps the window to that half, near a
 * corner to that quarter — the classic Aero Snap gesture, gated by
 * [windows] edge_snapping.  Resizes just end.
 */
void frame_pointer_release(void)
{
    Client *c = drag.c;
    bool move = drag.mode == DRAG_MOVE;
    int px = drag.lx, py = drag.ly;
    frame_cancel_drag(nullptr);
    if (!c || !move || !cfg_bool("windows.edge_snapping", true))
        return;
    if (c->fullscreen || c->dock)
        return;

    const int edge = 24;                       /* snap proximity, px      */
    const int corner = 48;
    bool left = px <= edge, right = px >= sw - edge;
    bool top = py <= edge, bottom = py >= sh - edge;

    if (px <= corner && py <= corner)
        wm_snap(c, SNAP_TL);                   /* screen corners: quarter */
    else if (px >= sw - corner && py <= corner)
        wm_snap(c, SNAP_TR);
    else if (px <= corner && py >= sh - corner)
        wm_snap(c, SNAP_BL);
    else if (px >= sw - corner && py >= sh - corner)
        wm_snap(c, SNAP_BR);
    else if (left)
        wm_snap(c, SNAP_L);                    /* plain edges: halves    */
    else if (right)
        wm_snap(c, SNAP_R);
    else if (top)
        wm_snap(c, SNAP_T);
    else if (bottom)
        wm_snap(c, SNAP_B);
}
