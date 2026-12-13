/*
 * frames.c — frame windows (Window/): Material chrome — rounded cards
 * with solid surface-colored decoration and Mac-style traffic-light
 * controls — plus pointer-driven move/resize, double-click maximize.
 *
 * Every managed client is reparented into a frame window we own.  The
 * frame carries all decoration (title strip, borders, controls)
 * and all pointer interaction (drag-move from the
 * title strip, edge/corner resize, Super+drag anywhere).  The corner
 * radius comes from galaxy.conf ([material] corner_radius).  When the
 * compositor is active the frames are 32-bit ARGB windows, allowing
 * transparent rounded corners around an opaque decoration surface;
 * otherwise they render opaque and square.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include "galaxy/cairo_draw.h"
#include <X11/extensions/shape.h>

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

static Cursor cursor_shape(int shape)
{
    enum {
        CURSOR_LEFT_PTR, CURSOR_FLEUR, CURSOR_TOP_LEFT, CURSOR_TOP_RIGHT,
        CURSOR_BOTTOM_LEFT, CURSOR_BOTTOM_RIGHT, CURSOR_TOP, CURSOR_BOTTOM,
        CURSOR_LEFT, CURSOR_RIGHT, CURSOR_COUNT
    };
    static const int shapes[CURSOR_COUNT] = {
        XC_left_ptr, XC_fleur, XC_top_left_corner, XC_top_right_corner,
        XC_bottom_left_corner, XC_bottom_right_corner, XC_top_side,
        XC_bottom_side, XC_left_side, XC_right_side
    };
    static const char *names[CURSOR_COUNT] = {
        "left_ptr", "fleur", "top_left_corner", "top_right_corner",
        "bottom_left_corner", "bottom_right_corner", "top_side",
        "bottom_side", "left_side", "right_side"
    };
    static Cursor cursors[CURSOR_COUNT];

    int index = -1;
    for (int i = 0; i < CURSOR_COUNT; i++) {
        if (shapes[i] == shape) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return None;
    if (cursors[index] == None)
        cursors[index] = galaxy_cursor(names[index], (unsigned)shape);
    return cursors[index];
}

static Cursor cursor_for(int edge);

/*
 * frame_dragging() — is a pointer drag in progress? The main loop forces
 * continuous repaints while true.
 */
bool frame_dragging(void)
{
    return drag.c != nullptr;
}

/*
 * frame_drag_client() — the client whose frame the active drag is
 * moving/resizing, or nullptr when no drag runs.  The main loop uses
 * this to suppress only the dragged frame's queued ConfigureNotifies
 * (they lag the geometry the drag path installs itself) — every other
 * frame's notifies must still reach the compositor, because a drag can
 * re-tile the rest of the desktop at its very start.
 */
Client *frame_drag_client(void)
{
    return drag.c;
}

/*
 * frame_radius() — the configured window corner radius (galaxy.conf
 * [material] corner_radius, 0..24, default 16), read once.  Rounded
 * corners need the ARGB frame only the composited mode provides, so
 * the software fallback renders square windows.
 */
static int frame_radius(void)
{
    static int r = -1;
    static unsigned gen = 0;
    if (r < 0 || gen != config_generation()) {
        r = cfg_int("material.corner_radius",
                    DEFAULT_CONFIG_MATERIAL_CORNER_RADIUS, 0, 24);
        if (!(g_composite && g_have_argb))
            r = 0;                          /* no alpha: square corners */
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
    /* Forced internal decoration: framed windows — including those
     * that carry a _GTK_FRAME_EXTENTS property — get the shell's
     * rounded corner, exactly like every other decorated window.
     * (Override-redirect popups are never framed and keep their own
     * alpha corners; the shell never clips those.) */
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
        /* Docks are adopted frameless — the shell's own policy, not a
         * client decision.  Every other toplevel keeps the full shell
         * Material chrome regardless of any client-side decoration
         * declaration (_GTK_FRAME_EXTENTS, MWM hints): the shell never
         * yields its decoration role to a client (unified desktop). */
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

static bool frame_shape_available(void)
{
    static int available = -1;
    if (available < 0) {
        int event_base, error_base;
        available = XShapeQueryExtension(dpy, &event_base, &error_base);
        if (!available)
            fprintf(stderr, GALAXY_NAME ": X Shape extension unavailable; "
                    "client corners cannot be clipped\n");
    }
    return available != 0;
}

static int rounded_corner_inset(int radius, int row)
{
    double dy = radius - row - 0.5;
    double inside = sqrt(radius * radius - dy * dy);
    int inset = (int)ceil(radius - inside - 0.5);
    return inset > 0 ? inset : 0;
}

int frame_shape_rectangles(int width, int height,
                           XRectangle *rects, int capacity)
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
        rects[count++] = (XRectangle){
            .x = (short)inset,
            .y = (short)row,
            .width = (unsigned short)(width - 2 * inset),
            .height = 1
        };
    }
    int middle_height = height - 2 * radius;
    if (middle_height > 0)
        rects[count++] = (XRectangle){ .x = 0, .y = (short)radius,
            .width = (unsigned short)width,
            .height = (unsigned short)middle_height };
    for (int row = 0; row < radius; row++) {
        int inset = rounded_corner_inset(radius, radius - 1 - row);
        rects[count++] = (XRectangle){
            .x = (short)inset,
            .y = (short)(height - radius + row),
            .width = (unsigned short)(width - 2 * inset),
            .height = 1
        };
    }
    return count;
}

static void frame_apply_shape(Client *c)
{
    if (!frame_shape_available())
        return;
    XRectangle rects[49];
    int count = frame_client_corner_radius(c) > 0
        ? frame_shape_rectangles(c->w, c->h, rects, 49) : 0;
    if (count > 0) {
        /* Keep hit-testing rounded; the compositor applies antialiased pixels. */
        XShapeCombineRectangles(dpy, c->frame, ShapeInput, 0, 0,
                                rects, count, ShapeSet, YXBanded);
    } else {
        XShapeCombineMask(dpy, c->frame, ShapeInput, 0, 0,
                          None, ShapeSet);
    }
    if (c->fullscreen)
        XShapeCombineMask(dpy, c->frame, ShapeBounding, 0, 0,
                          None, ShapeSet);
}

/* ------------------------------------------------------------------ */
/* Frame creation / destruction                                         */
/* ------------------------------------------------------------------ */

/*
 * frame_create() — build the frame around a new client.
 *
 * Computes the decoration extents (title bar and borders for
 * non-docks; nothing for docks),
 * picks a sensible initial position
 * (the app's USPosition if it gave one, otherwise a small cascade so
 * successive windows don't stack exactly) and clamps it on screen and
 * below the panel. Then creates the frame window — ARGB when the
 * compositor runs, parent-visual otherwise — and reparents the client
 * into it.
 */
void frame_create(Client *c, XWindowAttributes *wa)
{
    /* All non-dock windows use shell-owned title bars and borders. */
    frame_set_decoration(c);
    c->hovered_control = -1;

    /* The mapped window is content + CSD shadow margins (when the
     * client publishes _GTK_FRAME_EXTENTS); the frame wraps the
     * CONTENT: interior = window - insets. */
    int l = 0, r = 0, t = 0, b = 0;
    frame_effective_extents(c, &l, &r, &t, &b);
    c->w = wa->width  - (l + r) + c->decw;    /* frame = content + decor */
    c->h = wa->height - (t + b) + c->dech;
    if (c->w < 1) c->w = 1;
    if (c->h < 1) c->h = 1;

    int px = wa->x, py = wa->y;
    if (!(c->hint_flags & USPosition) || (px == 0 && py == 0)) {
        static int cascade = 0;               /* successive windows offset */
        px = 56 + (cascade % 8) * 38;
        py = panel_height() + 28 + (cascade % 8) * 30;
        cascade++;
    }
    /* Keep windows on screen and below the panel.  Overlapping the dock
     * is allowed — the bar renders above any window (wm_restack_panel
     * + the compositor's chrome-last paint order), so a window may
     * extend under it the way it extends under the top panel. */
    if (px + c->w > sw - 4) px = (c->w < sw - 8) ? 4 : 4;
    if (px < 4) px = 4;
    if (py < panel_height() + 4) py = panel_height() + 4;
    if (py + c->h > sh - 4)
        py = panel_height() + 4;
    c->x = px;
    c->y = py;

    XSetWindowAttributes attrs;
    attrs.override_redirect = False;          /* a normal toplevel      */
    attrs.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask |
                       StructureNotifyMask | EnterWindowMask |
                       LeaveWindowMask | PointerMotionMask |
                       SubstructureRedirectMask;
    /* SubstructureRedirectMask on the FRAME, not just the root: the
     * reparented client is the frame's child now, so without it the
     * client's own ConfigureRequest / MapRequest would be applied by
     * the server directly (VS Code / Chromium resize themselves this
     * way) and the WM would only see the aftermath — a frame that no
     * longer contains the client.  With it, every client geometry
     * request reaches wm_dispatch() and is translated through the
     * frame model (title bar + borders + CSD insets). */
    attrs.background_pixmap = None;      /* we paint every pixel ourselves */
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    Window f;
    if (g_composite && g_have_argb) {
        /* composited: 32-bit ARGB glass window; the frame paints
         * every pixel of the Material chrome itself (frame_draw) */
        f = XCreateWindow(dpy, root, px, py, (unsigned)c->w, (unsigned)c->h, 0,
                          32, InputOutput, g_argb_visual,
                          CWEventMask | CWBackPixmap |
                          CWOverrideRedirect | CWColormap | CWBorderPixel,
                          &attrs);
    } else {
        /* software: inherit the screen visual */
        f = XCreateWindow(dpy, root, px, py, (unsigned)c->w, (unsigned)c->h, 0,
                          CopyFromParent, InputOutput, CopyFromParent,
                          CWEventMask | CWBackPixmap | CWOverrideRedirect,
                          &attrs);
    }
    c->frame = f;

    frame_apply_shape(c);
    XReparentWindow(dpy, c->win, f, c->offx, c->offy);
    frame_sync_client(c);
}

/*
 * frame_destroy() — drop the frame window (used when the client itself
 * is already dead and nothing needs restoring).
 */
void frame_destroy(Client *c)
{
    if (c->frame) {
        galaxy_cairo_forget(c->frame);
        XDestroyWindow(dpy, c->frame);
    }
    c->frame = None;
}

/* ------------------------------------------------------------------ */
/* ICCCM show / hide (workspace switching)                              */
/* ------------------------------------------------------------------ */

/*
 * frame_show() — make a hidden client visible again: map the frame and
 * tell the app it is back to NormalState (ICCCM).
 */
void frame_show(Client *c)
{
    c->hidden = false;
    XMapWindow(dpy, c->frame);
    XMapWindow(dpy, c->win);
    icccm_set_state(c, NormalState);      /* NormalState == 1 */
}

/*
 * frame_hide() — move a client out of sight (workspace switch).
 *
 * Unmap both the frame and client so the client receives a real
 * UnmapNotify and a matching MapNotify when it is shown again.
 */
void frame_hide(Client *c)
{
    frame_cancel_drag(c);
    c->hidden = true;
    c->hovered_control = -1;
    XUnmapWindow(dpy, c->win);
    XUnmapWindow(dpy, c->frame);
    icccm_set_state(c, IconicState);     /* IconicState == 3 */
}

/*
 * frame_iconify() — minimize without unmapping the client child.
 *
 * Keeping the child mapped avoids a stale client UnmapNotify being
 * mistaken for an application withdrawal if the window is restored
 * before that event is dispatched.
 */
void frame_iconify(Client *c)
{
    frame_cancel_drag(c);
    c->hovered_control = -1;
    XUnmapWindow(dpy, c->frame);
    icccm_set_state(c, IconicState);
}

/* ------------------------------------------------------------------ */
/* Geometry                                                             */
/* ------------------------------------------------------------------ */

/*
 * frame_effective_extents() — the CSD insets this shell applies to a
 * client: its published _GTK_FRAME_EXTENTS when it qualifies, zeros
 * otherwise.  One helper, used by every geometry path (sync, frame
 * sizing, ConfigureRequest translation, synthetic ConfigureNotify),
 * so they can never disagree about where the content sits.
 */
void frame_effective_extents(const Client *c,
                             int *left, int *right,
                             int *top, int *bottom)
{
    if (frame_client_extents_supported(c)) {
        *left   = c->content_left;
        *right  = c->content_right;
        *top    = c->content_top;
        *bottom = c->content_bottom;
    } else {
        *left = *right = *top = *bottom = 0;
    }
}

/*
 * client_has_own_shape() — did the client install its own bounding
 * shape?  A shaped client (some terminals, video players, games)
 * manages its own outline; overlaying WM insets on top of that would
 * mangle it, so those clients fall back to plain framing.  A shape
 * we installed ourselves (shaped_by_wm) does not count.
 */
static bool client_has_own_shape(const Client *c)
{
    if (c->shaped_by_wm)
        return false;                       /* ours, not the app's */
    int bounding = 0, clip = 0;
    int bx, by, cx, cy;
    unsigned bw, bh, cw, ch;
    if (!XShapeQueryExtents(dpy, c->win, &bounding, &bx, &by, &bw, &bh,
                            &clip, &cx, &cy, &cw, &ch))
        return false;                      /* no shape at all */
    if (!bounding)
        return false;                      /* nothing set */
    /* "own shape" = a bounding rect smaller than the whole window */
    XWindowAttributes wa;
    if (!XGetWindowAttributes(dpy, c->win, &wa))
        return false;
    return bx != 0 || by != 0 ||
           bw < (unsigned)wa.width || bh < (unsigned)wa.height;
}

/*
 * frame_client_extents_supported() — may the client's _GTK_FRAME_EXTENTS
 * insets be applied?  Only for real CSD toplevels we frame (never
 * docks, never fullscreen — both are covered edge to edge), and only
 * when the read property passed validation.  The decoration policy is
 * unchanged: the insets are a GEOMETRY contract (where the content
 * sits inside the client window), never a decoration request.
 */
bool frame_client_extents_supported(const Client *c)
{
    return c->extents_valid && !c->dock && !c->fullscreen &&
           !client_has_own_shape(c);
}

/*
 * frame_reset_client_shape() — undo the bounding shape the shell put
 * on a client window (leaving its own shape, if it had one, alone).
 */
static void frame_reset_client_shape(Client *c)
{
    if (!c->shaped_by_wm)
        return;
    if (frame_shape_available())
        XShapeCombineMask(dpy, c->win, ShapeBounding, 0, 0, None, ShapeSet);
    c->shaped_by_wm = false;
}

/*
 * frame_sync_client() — fit the client window into the frame interior.
 *
 * The interior is the visible CONTENT area: exactly (c->w - decw) x
 * (c->h - dech).  A plain SSD client fills it directly.  A CSD client
 * (valid _GTK_FRAME_EXTENTS) is placed so its content fills the
 * interior: the window sits at (offx - left, offy - top) and is sized
 * interior + insets, its shadow margins overhanging the frame's
 * chrome.  Those overhang pixels are transparent by CSD design, but
 * a child composites into the frame's redirected pixmap with Src
 * semantics — unclipped they would erase the title bar and borders —
 * so the window gets a Bounding shape of exactly the interior.
 * ShapeBounding (not ShapeClip): it constrains both drawing AND
 * input, so the invisible margins cannot steal clicks from the
 * shell's controls either.  Fullscreen clients cover the whole frame
 * with no insets.
 */
void frame_sync_client(Client *c)
{
    if (c->fullscreen) {
        XMoveResizeWindow(dpy, c->win, 0, 0, (unsigned)c->w, (unsigned)c->h);
        frame_reset_client_shape(c);
        return;
    }
    int width = c->w - c->decw;              /* the content area */
    int height = c->h - c->dech;
    int l, r, t, b;
    frame_effective_extents(c, &l, &r, &t, &b);
    if (l | r | t | b) {
        XMoveResizeWindow(dpy, c->win,
                          c->offx - l, c->offy - t,
                          (unsigned)(width + l + r),
                          (unsigned)(height + t + b));
        if (frame_shape_available()) {
            XRectangle content;
            content.x = (short)l;
            content.y = (short)t;
            content.width = (short)width;
            content.height = (short)height;
            XShapeCombineRectangles(dpy, c->win, ShapeBounding,
                                    0, 0, &content, 1, ShapeSet, Unsorted);
            c->shaped_by_wm = true;
        }
    } else {
        XMoveResizeWindow(dpy, c->win, c->offx, c->offy,
                          (unsigned)width, (unsigned)height);
        frame_reset_client_shape(c);
    }
}

/*
 * frame_send_configure() — ICCCM 4.1.5: a reparented client never sees
 * the WM's ConfigureNotifies, so the WM must send a synthetic one
 * after every geometry change that matters to the client — the frame
 * moved (menus must open at the right place), a request was refused,
 * or the window was re-synced inside the frame.  The geometry is what
 * the client window really occupies: content + its own CSD insets.
 */
void frame_send_configure(Client *c)
{
    XConfigureEvent ev = { 0 };
    ev.type = ConfigureNotify;
    ev.display = dpy;
    ev.event = ev.window = c->win;
    if (c->fullscreen) {
        ev.x = c->x;
        ev.y = c->y;
        ev.width = c->w;
        ev.height = c->h;
    } else {
        int l, r, t, b;
        frame_effective_extents(c, &l, &r, &t, &b);
        ev.x = c->x + c->offx - l;
        ev.y = c->y + c->offy - t;
        ev.width = c->w - c->decw + l + r;
        ev.height = c->h - c->dech + t + b;
    }
    xtrap_push();
    XSendEvent(dpy, c->win, False, StructureNotifyMask, (XEvent *)&ev);
    xtrap_pop();
}

/*
 * frame_set_geometry() — the single funnel for frame geometry changes.
 *
 * Applies the client's ICCCM size hints first (minimum, maximum, and
 * width/height increment snapping measured from the base size), then
 * clamps the position to the screen and below the panel.
 * Skips the XMoveResizeWindow entirely when nothing changed, which
 * keeps callers free to call it defensively.  The client window is
 * re-synced into the resized frame.
 */
static void frame_constrain_size(Client *c, int *width, int *height)
{
    /* ICCCM size hints are in CLIENT-WINDOW units — for a CSD client
     * that window is content + shadow insets, so every constraint is
     * translated through the insets before it lands on the frame.
     * (Plain SSD clients have zero insets and get the classic math.) */
    int l, r, t, b;
    frame_effective_extents(c, &l, &r, &t, &b);
    int win_w = *width  - c->decw + l + r;   /* the hinted window     */
    int win_h = *height - c->dech + t + b;

    win_w = (win_w < c->min_w) ? c->min_w : win_w;
    win_h = (win_h < c->min_h) ? c->min_h : win_h;
    if (c->max_w && win_w > c->max_w)
        win_w = c->max_w;
    if (c->max_h && win_h > c->max_h)
        win_h = c->max_h;
    /* Terminal-style resize increments are honored while the user
     * resizes, never on a maximized window: snapping a maximized size
     * to the grid leaves a gap to the work-area edge. */
    if (!c->maximized && (c->hint_flags & PResizeInc) &&
            (c->inc_w > 1 || c->inc_h > 1)) {
        /* snap the client window to base + n*increment */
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
    *width  = win_w - (l + r) + c->decw;
    *height = win_h - (t + b) + c->dech;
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
        frame_sync_client(c);           /* offsets may have changed live */
        frame_send_configure(c);
        ewmh_set_frame_extents(c);
        return;                                /* no change, no round trip */
    }
    c->x = x; c->y = y; c->w = w; c->h = h;
    XMoveResizeWindow(dpy, c->frame, x, y, (unsigned)w, (unsigned)h);
    frame_apply_shape(c);
    frame_sync_client(c);
    frame_send_configure(c);
    ewmh_set_frame_extents(c);
}

void frame_reconfigure_all(void)
{
    for (Client *c = g_clients; c; c = c->next)
        if (!c->dock)
            frame_update_decoration(c);
    wm_arrange();
}

/*
 * frame_update_decoration() — re-derive a single client's frame insets
 * after a configuration change (titlebar position switched between
 * top and left at runtime).  Keeps the client's interior size stable
 * while the frame grows or shrinks around it, then reapplies shape and
 * chrome.  Safe to call at any time; fullscreen/maximized windows
 * keep their full-geometry sizes.
 */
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
 * right) with no ellipsis when it exceeds <maxw> pixels.  Shortens
 * the buffer one glyph per iteration until it fits.
 */
static void draw_text_clipped(Window w, XftFont *f, int x, int y,
                              const char *s, int maxw, XRenderColor col)
{
    if (!f || text_width(f, s) <= maxw) {      /* fits as-is */
        draw_text(w, f, x, y, s, col);
        return;
    }
    char buf[160];
    size_t n = strlen(s);
    if (n >= sizeof buf) n = sizeof buf - 1;   /* bound the copy */
    memcpy(buf, s, n);
    buf[n] = '\0';
    while (n > 1 && text_width(f, buf) > maxw)
        buf[--n] = '\0';                      /* chop until it fits */
    draw_text(w, f, x, y, buf, col);
}

/*
 * draw_titlebar_icon() — the titlebar's app icon.  Resolution order:
 * the window's OWN icon (_NET_WM_ICON), else its matching desktop
 * entry's themed icon through the SAME lookup the launcher rows and
 * dock buttons use (WM_CLASS / StartupWMClass matching, generation-
 * aware cache), else the generic letter tile.  Both sources refresh
 * on their own triggers: a new _NET_WM_ICON drops the cached window
 * surface, an icon-theme change bumps icon_theme_generation() and the
 * entry re-resolves.
 */
static void draw_titlebar_icon(Window f, Client *c, int x, int y, int size)
{
    cairo_surface_t *icon = launcher_client_icon_surface(c, size);
    GalaxyCairo icon_canvas;
    if (icon && galaxy_cairo_begin(&icon_canvas, f)) {
        int iw = cairo_image_surface_get_width(icon);
        int ih = cairo_image_surface_get_height(icon);
        if (iw > 0 && ih > 0) {
            double fit = fmin((double)size / iw, (double)size / ih);
            double dw = iw * fit, dh = ih * fit;
            cairo_save(icon_canvas.context);
            galaxy_cairo_rounded_path(icon_canvas.context, x, y,
                                      size, size, size / 7.0);
            cairo_clip(icon_canvas.context);
            cairo_translate(icon_canvas.context,
                            x + (size - dw) / 2.0,
                            y + (size - dh) / 2.0);
            cairo_scale(icon_canvas.context, fit, fit);
            cairo_set_source_surface(icon_canvas.context, icon, 0, 0);
            cairo_pattern_set_filter(
                cairo_get_source(icon_canvas.context), CAIRO_FILTER_BEST);
            cairo_paint(icon_canvas.context);
            cairo_restore(icon_canvas.context);
        }
        galaxy_cairo_end(&icon_canvas);
        cairo_surface_destroy(icon);
        return;
    }
    if (icon)
        cairo_surface_destroy(icon);

    /* generic fallback: the initial-letter tile */
    if (galaxy_cairo_begin(&icon_canvas, f)) {
        galaxy_cairo_fill_rounded(
            icon_canvas.context, pal_icon_fallback((unsigned)c->win),
            x, y, size, size, size / 4);
        galaxy_cairo_stroke_rounded(
            icon_canvas.context, rc8(0, 0, 0, 0x30),
            x, y, size, size, size / 4, 1);
        galaxy_cairo_end(&icon_canvas);
    }
    const char *p = c->name;
    while (*p == ' ')
        p++;
    unsigned char initial = (unsigned char)(*p ? *p : '?');
    if (initial >= 'a' && initial <= 'z')
        initial = (unsigned char)(initial - 'a' + 'A');
    char label[] = { initial < 0x80 ? (char)initial : '?', '\0' };
    XftFont *title_font = font_get(FONT_TITLE);
    if (title_font) {
        int ix = x + (size - text_width(title_font, label)) / 2;
        int iy = y + (size - title_font->height) / 2 + title_font->ascent;
        draw_text(f, title_font, ix, iy, label, pal(PAL_BG));
    }
}

/*
 * frame_draw() — repaint the frame's solid-surface chrome.
 *
 * The decorated frame is one rounded "card" (corner radius from
 * galaxy.conf [material] corner_radius), using one solid surface color
 * for both its background and edge, with Mac-style controls and a
 * centered clipped title. Fullscreen clients, docks and client-side
 * decorated windows draw no decoration.
 */
void frame_draw(Client *c)
{
    if (!c->frame || c->dock)
        return;
    Window f = c->frame;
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

    XftFont *title_font = font_get(FONT_TITLE);
    if (left) {
        int icon_size = 16;
        int icon_x = (T - icon_size) / 2;
        int icon_y = H - icon_size - 12;
        draw_titlebar_icon(f, c, icon_x, icon_y, icon_size);
        if (galaxy_cairo_begin(&canvas, f)) {
            const char *family = cfg_str("fonts.family",
                                         DEFAULT_CONFIG_FONTS_FAMILY);
            int size = cfg_int("fonts.size", DEFAULT_CONFIG_FONTS_SIZE, 8, 24) + 1;
            cairo_text_extents_t ext;
            cairo_select_font_face(canvas.context, family, CAIRO_FONT_SLANT_NORMAL,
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
    draw_titlebar_icon(f, c, icon_x, icon_y, icon_size);
    int title_max_w = icon_x - 8 - title_x;
    if (title_max_w < 1)
        title_max_w = 1;
    draw_text_clipped(f, title_font, title_x, T / 2 + 4, c->name,
                      title_max_w, active ? pal(PAL_TEXT) : pal(PAL_TEXT_DIM));
}

/*
 * frame_pointer_hover() — repaint when the pointer enters or leaves one
 * of the three titlebar controls.
 */
void frame_pointer_hover(Client *c, int x, int y)
{
    if (!c)
        return;
    if (c->fullscreen || c->maximized || c->dock) {
        XDefineCursor(dpy, c->frame, cursor_shape(XC_left_ptr));
        return;
    }

    int edge = 0;
    if (x >= 0 && y >= 0) {
        if (x < GALAXY_RESIZE_EDGE)          edge |= EDGE_L;
        else if (x >= c->w - GALAXY_RESIZE_EDGE) edge |= EDGE_R;
        if (y >= c->h - GALAXY_RESIZE_EDGE) edge |= EDGE_B;
        else if (y < GALAXY_RESIZE_EDGE && edge) edge |= EDGE_T;
    }
    XDefineCursor(dpy, c->frame, cursor_for(edge));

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
 * cursor_for() — the resize cursor matching a drag's edge bitmask
 * (e.g. EDGE_T|EDGE_L → top-left-corner cursor).  Defaults to the
 * plain move cursor (fleur).
 */
static Cursor cursor_for(int edge)
{
    int shape = XC_fleur;
    if (edge == (EDGE_T | EDGE_L))           shape = XC_top_left_corner;
    else if (edge == (EDGE_T | EDGE_R))       shape = XC_top_right_corner;
    else if (edge == (EDGE_B | EDGE_L))      shape = XC_bottom_left_corner;
    else if (edge == (EDGE_B | EDGE_R))       shape = XC_bottom_right_corner;
    else if (edge == EDGE_T)                 shape = XC_top_side;
    else if (edge == EDGE_B)                 shape = XC_bottom_side;
    else if (edge == EDGE_L)                 shape = XC_left_side;
    else if (edge == EDGE_R)                 shape = XC_right_side;
    else if (edge == 0)                      shape = XC_left_ptr;
    return cursor_shape(shape);
}

/*
 * drag_begin() — arm one pointer drag: record the client, mode, edges
 * and both the pointer position and the geometry at grab time, then
 * XGrabPointer so every motion event is ours until release.  The grab
 * cursor hints at the operation (move cursor vs. edge cursor).
 */
static void drag_begin(Client *c, int mode, int edge, int px, int py)
{
    if (ws_tiling[c->ws] && !c->floating && !c->transient && !c->dock) {
        c->floating = true;
        wm_arrange();
    }
    int status = XGrabPointer(dpy, root, False,
                              ButtonPressMask | ButtonReleaseMask |
                              PointerMotionMask,
                              GrabModeAsync, GrabModeAsync, None,
                              mode == DRAG_MOVE ? cursor_shape(XC_fleur)
                                                : cursor_for(edge),
                              CurrentTime);
    if (status != GrabSuccess) {
        fprintf(stderr, GALAXY_NAME ": pointer grab for window drag failed "
                "(status %d)\n", status);
        return;
    }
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
 * edge start an edge resize (only top edges for decor-less windows).
 */
void frame_pointer_press(Client *c, XButtonEvent *ev)
{
    wm_focus(c);
    if (ev->button != 1 && ev->button != 3) {
        last_click_client = nullptr;
        last_click_time = 0;
        return;                                /* only left/right buttons */
    }

    int x = ev->x, y = ev->y, W = c->w, H = c->h;
    bool left = frame_title_left();
    bool on_title = !c->fullscreen &&
        (left ? x < GALAXY_TITLE_H : y < GALAXY_TITLE_H);

    /* traffic-light controls: close, minimize, maximize */
    if (on_title && ev->button == 1) {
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
    if (on_title && ev->button == 1) {
        if (ev->time - last_click_time < 400 &&
                last_click_client == c && last_click_time) {
            wm_set_maximized(c, !c->maximized);
            last_click_time = 0;              /* swallow the triple-click too */
            last_click_client = nullptr;
            return;
        }
        last_click_time = ev->time;           /* remember this click */
        last_click_client = c;
    } else {
        last_click_time = 0;
        last_click_client = nullptr;
    }

    if (c->fullscreen || c->maximized)
        return;                                /* no drags while pinned */

    if (ev->button == 3) {
        /* resize from the nearest corner */
        int edge = 0;
        if (x < c->w / 2)  edge |= EDGE_L; else edge |= EDGE_R;
        if (y < c->h / 2)  edge |= EDGE_T; else edge |= EDGE_B;
        drag_begin(c, DRAG_RESIZE, edge, ev->x_root, ev->y_root);
        return;
    }

    /* edge resize: which border is the press closest to? */
    int edge = 0;
    if (x < GALAXY_RESIZE_EDGE)                       edge |= EDGE_L;
    else if (x >= W - GALAXY_RESIZE_EDGE)             edge |= EDGE_R;
    if (y >= H - GALAXY_RESIZE_EDGE)                  edge |= EDGE_B;
    else if (y < GALAXY_RESIZE_EDGE && edge)          edge |= EDGE_T;
    if (!edge) {
        if (on_title && ev->button == 1)               /* title drag */
            drag_begin(c, DRAG_MOVE, 0, ev->x_root, ev->y_root);
        return;
    }
    drag_begin(c, DRAG_RESIZE, edge, ev->x_root, ev->y_root);
}

/*
 * frame_begin_super_drag() — Super+button on a window's body (the
 * grab lives on the root, so this arrives from wm_dispatch).  Same
 * semantics as a frame press: focus; pop out of the tile; button 3
 * resizes from the nearest corner, button 1 moves.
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
 * frame_begin_external_drag() — begin an EWMH move/resize requested by
 * a client-side decorated application (notably GTK CSD).  The app owns
 * the initiating button press; the WM owns the pointer grab and geometry
 * from this point on, preventing the client from independently moving or
 * repainting its content while the frame follows the pointer.
 */
void frame_begin_external_drag(Client *c, int direction, int root_x,
                               int root_y)
{
    if (!c || c->fullscreen || c->maximized)
        return;
    int mode, edge = 0;
    switch (direction) {
    case 8:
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
    case 10:
        mode = DRAG_MOVE;
        break;
    case 11:
        frame_cancel_drag(c);
        return;
    default:
        return;
    }
    wm_focus(c);
    drag_begin(c, mode, edge, root_x, root_y);
}

/*
 * frame_pointer_motion() — apply the active drag to the client.
 * MOVE: shift the frame by the pointer delta.  RESIZE: only the edges
 * in drag.edge move; the opposite sides stay put, so the window
 * grows/shrinks in the pulled direction (floored at the size hints'
 * minimum).  The client window is re-synced into the resized frame.
 */
void frame_pointer_motion(XMotionEvent *m)
{
    if (!drag.c)
        return;                                /* no drag in progress */
    int dx = m->x_root - drag.px;             /* pointer delta since grab */
    int dy = m->y_root - drag.py;
    drag.lx = m->x_root;                       /* edge-tiling wants the   */
    drag.ly = m->y_root;                       /* release position        */
    Client *c = drag.c;

    if (drag.mode == DRAG_MOVE) {
        c->x = drag.ox + dx;
        c->y = drag.oy + dy;
        /* macOS-style rule: a window's top never crosses the top panel
         * (the bar is chrome, always above — see wm_restack_panel).  The
         * bottom may still extend under the dock: geometry only stops at
         * the panel, so a dragged window can slide beneath the bar's
         * strip exactly as far as the panel's own height allows. */
        if (c->y < panel_height())
            c->y = panel_height();
        XMoveWindow(dpy, c->frame, c->x, c->y);
        compositor_track_configure(c->frame, c->x, c->y, c->w, c->h);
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
    /* the panel rule on a top-edge resize: the top edge never rises past
     * the panel's bottom; the frame stops growing there and the bottom
     * stays where it was (macOS top-bar behavior) */
    if ((drag.edge & EDGE_T) && ny < panel_height()) {
        ny = panel_height();
        nh = drag.oy + drag.oh - ny;
        if (nh < 1)
            nh = 1;
    }
    frame_set_geometry(c, nx, ny, nw, nh);
    frame_draw(c);
    compositor_track_configure(c->frame, c->x, c->y, c->w, c->h);
}

/*
 * frame_pointer_release() — the drag ends: release the pointer grab
 * and clear the drag state.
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
    XUngrabPointer(dpy, CurrentTime);
    drag.c = nullptr;
    drag.mode = DRAG_NONE;
    drag.edge = 0;

    /* ICCCM: the dragged frame moved; the client's own geometry never
     * changed (its offset inside the frame is constant), so it got no
     * ConfigureNotify of its own — its idea of its screen position
     * would go stale, and menus would open at the wrong place.  Only
     * for a client that survives (c == dragged means it is leaving). */
    if (dragged && dragged != c && dragged->win)
        frame_send_configure(dragged);

    /* Dragging a tiled client pops it out of the layout and re-tiles
     * every other window right at drag_begin() — while the drag runs,
     * the main loop suppresses the dragged frame's queued
     * ConfigureNotifies (they lag the geometry the drag path installs
     * itself).  Belt and braces: now that the drag has ended, re-assert
     * every frame's geometry straight from the WM's own bookkeeping so
     * no stale compositor state can outlive the drag, whatever notify
     * was lost or suppressed on the way.  track_configure() is
     * idempotent: a resize it learns about releases the buffers, a
     * match is a no-op.  Without this, a dropped notify left its window
     * drawn at an old tile until some later retile touched it. */
    for (Client *cc = g_clients; cc; cc = cc->next)
        if (cc->frame)
            compositor_track_configure(cc->frame, cc->x, cc->y,
                                       cc->w, cc->h);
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
