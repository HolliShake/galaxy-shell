/*
 * frames.c — frame windows (Window/): Material chrome — rounded cards
 * with a tonal title strip, outline rings and full-round close
 * buttons — plus pointer-driven move/resize, double-click maximize.
 *
 * Every managed client is reparented into a frame window we own.  The
 * frame carries all decoration (title strip, aurora hairline, outline
 * ring, close button) and all pointer interaction (drag-move from the
 * title strip, edge/corner resize, Super+drag anywhere).  The corner
 * radius comes from galaxy.conf ([material] corner_radius).  When the
 * compositor is active the frames are 32-bit ARGB windows, which
 * gives them translucent glass and true rounded corners; otherwise
 * they render opaque and square.
 */
#include "galaxy/galaxy.h"

/* What an in-progress pointer drag is doing to a client. */
enum { DRAG_NONE, DRAG_MOVE, DRAG_RESIZE };
/* Which edges a resize drag pulls, as a bitmask (EDGE_T|EDGE_L etc.). */
enum { EDGE_T = 1, EDGE_B = 2, EDGE_L = 4, EDGE_R = 8 };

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
    int     ox, oy, ow, oh;     /* geometry at grab start                */
} drag;

/*
 * frame_dragging() — is a pointer drag in progress?  The WM suppresses
 * focus-follows-pointer and forces continuous repaints while true.
 */
bool frame_dragging(void)
{
    return drag.c != nullptr;
}

/*
 * frame_radius() — the configured window corner radius (galaxy.conf
 * [material] corner_radius, 0..24, default 12), read once.  Rounded
 * corners need the ARGB frame only the composited mode provides, so
 * the software fallback renders square windows.
 */
static int frame_radius(void)
{
    static int r = -1;
    if (r < 0) {
        r = cfg_int("material.corner_radius", 12, 0, 24);
        if (!(g_composite && g_have_argb))
            r = 0;                          /* no alpha: square corners */
    }
    return r;
}

/*
 * mix() — blend two opaque premultiplied colors (t = 0 → a, 1 → b).
 * Used to derive solid tonal band colors from palette roles without
 * alpha tricks (a translucent band would replace, not cover, the
 * card glass painted underneath).
 */
static XRenderColor mix(XRenderColor a, XRenderColor b, double t)
{
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return (XRenderColor){
        (unsigned short)(a.red   + (b.red   - a.red)   * t),
        (unsigned short)(a.green + (b.green - a.green) * t),
        (unsigned short)(a.blue  + (b.blue  - a.blue)  * t),
        0xffff,
    };
}

/* ------------------------------------------------------------------ */
/* Frame creation / destruction                                         */
/* ------------------------------------------------------------------ */

/*
 * frame_create() — build the frame around a new client.
 *
 * Computes the decoration extents (how much the frame adds around the
 * client: full title bar + borders for normal windows, borders only
 * for dialogs, nothing for docks), picks a sensible initial position
 * (the app's USPosition if it gave one, otherwise a small cascade so
 * successive windows don't stack exactly) and clamps it on screen and
 * below the panel.  Then creates the frame window — ARGB when the
 * compositor runs, parent-visual otherwise — and reparents the client
 * into it.
 */
void frame_create(Client *c, XWindowAttributes *wa)
{
    int R = frame_radius();      /* the Material corner radius        */

    /* Decoration extents per window kind: docks none; dialogs a modest
     * ring (border ≥ ring radius, so the client's square corners stay
     * inside the rounded frame); normal windows a title bar, 1-px
     * sides and a bottom band as tall as the corner radius (again
     * keeping the client clear of the bottom corner arcs). */
    if (c->dock) {
        c->decw = 0;  c->dech = 0;
        c->offx = 0;  c->offy = 0;
    } else if (c->no_decor) {
        int rnd = R < 4 ? R : 4;             /* dialogs: subtle radius  */
        int b = GALAXY_BORDER > rnd ? GALAXY_BORDER : rnd;
        c->decw = 2 * b;
        c->dech = 2 * b;
        c->offx = b;
        c->offy = b;
    } else {
        int bb = GALAXY_BORDER > R ? GALAXY_BORDER : R;   /* bottom band */
        c->decw = 2 * GALAXY_BORDER;
        c->dech = GALAXY_TITLE_H + bb;
        c->offx = GALAXY_BORDER;
        c->offy = GALAXY_TITLE_H;
    }

    c->w = wa->width  + c->decw;              /* frame = client + decor */
    c->h = wa->height + c->dech;

    int px = wa->x, py = wa->y;
    if (!(c->hint_flags & USPosition) || (px == 0 && py == 0)) {
        static int cascade = 0;               /* successive windows offset */
        px = 56 + (cascade % 8) * 38;
        py = GALAXY_PANEL_H + 28 + (cascade % 8) * 30;
        cascade++;
    }
    /* clamp: keep the frame on screen, clear of panel and taskbar */
    if (px + c->w > sw - 4) px = (c->w < sw - 8) ? 4 : 4;
    if (px < 4) px = 4;
    if (py < GALAXY_PANEL_H + 4) py = GALAXY_PANEL_H + 4;
    if (py + c->h > sh - taskbar_height() - 4) py = GALAXY_PANEL_H + 4;
    c->x = px;
    c->y = py;

    XSetWindowAttributes attrs;
    attrs.override_redirect = False;          /* a normal toplevel      */
    attrs.event_mask = ExposureMask | ButtonPressMask | StructureNotifyMask;
    attrs.background_pixmap = None;      /* we paint every pixel ourselves */
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    Window f;
    if (g_composite && g_have_argb) {
        /* composited: 32-bit ARGB glass window */
        f = XCreateWindow(dpy, root, px, py, (unsigned)c->w, (unsigned)c->h, 0,
                          32, InputOutput, g_argb_visual,
                          CWEventMask | CWBackPixmap | CWOverrideRedirect |
                          CWColormap | CWBorderPixel,
                          &attrs);
    } else {
        /* software: inherit the screen visual */
        f = XCreateWindow(dpy, root, px, py, (unsigned)c->w, (unsigned)c->h, 0,
                          CopyFromParent, InputOutput, CopyFromParent,
                          CWEventMask | CWBackPixmap | CWOverrideRedirect,
                          &attrs);
    }
    c->frame = f;

    XReparentWindow(dpy, c->win, f, c->offx, c->offy);
}

/*
 * frame_destroy() — drop the frame window (used when the client itself
 * is already dead and nothing needs restoring).
 */
void frame_destroy(Client *c)
{
    if (c->frame)
        XDestroyWindow(dpy, c->frame);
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
    icccm_set_state(c, NormalState);      /* NormalState == 1 */
}

/*
 * frame_hide() — move a client out of sight (workspace switch).
 *
 * Beyond unmapping the frame, ICCCM requires telling the app it is no
 * longer viewable: a synthetic UnmapNotify to the client plus the
 * WM_STATE property flipped to IconicState.  (wm_dispatch ignores
 * that synthetic unmap on purpose — see its UnmapNotify case.)
 */
void frame_hide(Client *c)
{
    c->hidden = true;
    XUnmapWindow(dpy, c->frame);

    /* tell the client it is no longer viewable (ICCCM iconify semantics) */
    XEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = UnmapNotify;
    ev.xunmap.window = c->win;
    ev.xunmap.event = c->win;
    ev.xunmap.from_configure = False;
    XSendEvent(dpy, c->win, False, StructureNotifyMask, &ev);

    icccm_set_state(c, IconicState);     /* IconicState == 3 */
}

/* ------------------------------------------------------------------ */
/* Geometry                                                             */
/* ------------------------------------------------------------------ */

/*
 * frame_sync_client() — resize/move the client window so it exactly
 * fills the interior of its frame.  Fullscreen clients cover the whole
 * frame (no decoration insets).
 */
void frame_sync_client(Client *c)
{
    if (c->fullscreen) {
        XMoveResizeWindow(dpy, c->win, 0, 0, (unsigned)c->w, (unsigned)c->h);
        return;
    }
    XMoveResizeWindow(dpy, c->win, c->offx, c->offy,
                      (unsigned)(c->w - c->decw), (unsigned)(c->h - c->dech));
}

/*
 * frame_set_geometry() — the single funnel for frame geometry changes.
 *
 * Applies the client's ICCCM size hints first (minimum, maximum, and
 * width/height increment snapping measured from the base size), then
 * clamps the position: on screen, below the panel — unless fullscreen.
 * Skips the XMoveResizeWindow entirely when nothing changed, which
 * keeps callers free to call it defensively.  The client window is
 * re-synced into the resized frame.
 */
void frame_set_geometry(Client *c, int x, int y, int w, int h)
{
    /* honor ICCCM size hints */
    w = (w < c->min_w + c->decw) ? c->min_w + c->decw : w;
    h = (h < c->min_h + c->dech) ? c->min_h + c->dech : h;
    if (c->max_w) w = (w > c->max_w + c->decw) ? c->max_w + c->decw : w;
    if (c->max_h) h = (h > c->max_h + c->dech) ? c->max_h + c->dech : h;
    if ((c->hint_flags & PResizeInc) && (c->inc_w > 1 || c->inc_h > 1)) {
        /* snap the interior to base + n*increment */
        if (c->inc_w > 1) {
            int interior = w - c->decw - c->base_w;
            if (interior < c->inc_w) interior = c->inc_w;
            w = c->decw + c->base_w + (interior / c->inc_w) * c->inc_w;
        }
        if (c->inc_h > 1) {
            int interior = h - c->dech - c->base_h;
            if (interior < c->inc_h) interior = c->inc_h;
            h = c->dech + c->base_h + (interior / c->inc_h) * c->inc_h;
        }
    }
    if (!c->fullscreen) {                     /* fullscreen: no clamps */
        if (y < 0) y = 0;
        if (y < GALAXY_PANEL_H && h < sh - GALAXY_PANEL_H) y = GALAXY_PANEL_H;
        if (x + w > sw && x > 4) x = (w < sw) ? sw - w : 0;
        if (x < 0) x = 0;
    }
    if (c->x == x && c->y == y && c->w == w && c->h == h)
        return;                                /* no change, no round trip */
    c->x = x; c->y = y; c->w = w; c->h = h;
    XMoveResizeWindow(dpy, c->frame, x, y, (unsigned)w, (unsigned)h);
    frame_sync_client(c);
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
 * frame_draw() — repaint the frame's Material chrome.
 *
 * The decorated frame is one rounded "card" (corner radius from
 * galaxy.conf [material] corner_radius): a 1-px outline ring (primary
 * when active, outlineVariant when not) around a surfaceContainerHigh
 * glass fill, an elevated tonal title strip across the top, the aurora
 * hairline under it (primary→secondary when active), the star glyph +
 * clipped title, and a full-round close button.  The client window
 * covers everything between the title strip and the bottom band.
 * Fullscreen clients draw nothing; docks draw nothing; no-decor
 * windows get a minimal rounded outline.
 */
void frame_draw(Client *c)
{
    if (!c->frame || c->dock)
        return;
    Window f = c->frame;
    int W = c->w, H = c->h;
    bool active = (g_focused == c);            /* primary tones = focus */
    int R = frame_radius();                    /* Material corner radius */

    /* start from transparent (rounded corners leave uncovered pixels) */
    win_fill(f, rc8(0, 0, 0, 0), 0, 0, W, H);

    if (c->fullscreen)
        return;                          /* client covers everything */

    if (c->no_decor) {
        /* minimal rounded outline for dialogs / no-decor-hint windows */
        int rnd = R < 4 ? R : 4;
        XRenderColor b = active ? pal_alpha(PAL_CYAN, 0xa0) : pal(PAL_FRAME);
        win_rounded(f, b, b, 0, 0, W, H, rnd);
        return;
    }

    int T = GALAXY_TITLE_H;                    /* title strip height */

    /* the Material card: 1-px outline ring + glass surface fill */
    win_rounded(f,
                active ? pal_alpha(PAL_FRAME_BG, 0xf0) : pal_alpha(PAL_PANEL, 0xd8),
                active ? pal_alpha(PAL_CYAN, 0xa0) : pal(PAL_FRAME),
                0, 0, W, H, R);

    /* elevated title strip: a solid tonal band (primary-tinted when
     * active), rounded top corners matching the card, bottom edge
     * tucked under the client window */
    if (R > 1) {
        XRenderColor band = active
            ? mix(pal(PAL_FRAME_BG), pal(PAL_PRIMARY_CONTAINER), 0.30)
            : mix(pal(PAL_FRAME_BG), pal(PAL_BG), 0.35);
        win_rounded(f, band, rc8(0, 0, 0, 0), 1, 1, W - 2, T + R - 1, R - 1);
    }

    /* aurora hairline at the bottom edge of the title strip.  Drawn
     * above the client (client starts at y = T): a line at y = T would
     * be clipped away by the child window, so it sits at T-2. */
    win_grad(f, 0, T - 2, W, 2,
             active ? pal(PAL_CYAN) : pal_alpha(PAL_FRAME, 0xc0),
             active ? pal(PAL_VIOLET) : pal_alpha(PAL_FRAME, 0xc0),
             true);

    /* star glyph + title (onSurface / onSurfaceVariant) */
    win_diamond(f, 16, T / 2 + 1, 5,
                active ? pal(PAL_CYAN) : pal(PAL_TEXT_DIM));
    draw_text_clipped(f, font_get(FONT_TITLE), 28, T / 2 + 4, c->name,
                      W - 100, active ? pal(PAL_TEXT) : pal(PAL_TEXT_DIM));

    /* close button: Material full-round shape, error-tinted */
    int bw = 18, bh = T - 10, bx = W - GALAXY_BORDER - 6 - bw, by = 5;
    win_rounded(f,
                mix(pal(PAL_FRAME_BG), pal(PAL_DANGER), 0.30),
                active ? pal_alpha(PAL_DANGER, 0xb0) : pal_alpha(PAL_FRAME, 0xa0),
                bx, by, bw, bh, bh / 2);
    XftFont *fnt = font_get(FONT_TITLE);
    draw_text(f, fnt, bx + bw / 2 - text_width(fnt, "\xc3\x97") / 2,
              by + bh / 2 + 4, "\xc3\x97", pal(PAL_DANGER));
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
    return XCreateFontCursor(dpy, shape);
}

/*
 * drag_begin() — arm one pointer drag: record the client, mode, edges
 * and both the pointer position and the geometry at grab time, then
 * XGrabPointer so every motion event is ours until release.  The grab
 * cursor hints at the operation (move cursor vs. edge cursor).
 */
static void drag_begin(Client *c, int mode, int edge, int px, int py)
{
    drag.c = c;
    drag.mode = mode;
    drag.edge = edge;
    drag.px = px;
    drag.py = py;
    drag.ox = c->x; drag.oy = c->y;
    drag.ow = c->w; drag.oh = c->h;
    XGrabPointer(dpy, root, False,
                 ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                 GrabModeAsync, GrabModeAsync, None,
                 mode == DRAG_MOVE ? XCreateFontCursor(dpy, XC_fleur)
                                    : cursor_for(edge),
                 CurrentTime);
}

/*
 * frame_pointer_press() — a button press landed on a frame.
 *
 * Priority order: focus the client; the close button wins; double
 * click on the title toggles maximize (400 ms window, same client);
 * then, unless fullscreen/maximized: dragging a tiled window pops it
 * out of the layout, button 1 on the title bar starts a move, button
 * 3 anywhere starts a corner resize; finally plain presses near an
 * edge start an edge resize (only top edges for decor-less windows).
 */
void frame_pointer_press(Client *c, XButtonEvent *ev)
{
    if (ev->button != 1 && ev->button != 3)
        return;                                /* only left/right buttons */
    wm_focus(c);

    int x = ev->x, y = ev->y, W = c->w, H = c->h;
    bool on_title = !c->no_decor && !c->fullscreen && y < GALAXY_TITLE_H;

    /* close button */
    if (on_title && ev->button == 1 && x >= W - GALAXY_BORDER - 24 && x <= W - 6) {
        wm_close(c);
        return;
    }

    /* double click on the title bar toggles maximize */
    static unsigned last_time = 0;            /* of the previous click  */
    static Client *last_c = nullptr;          /* on the previous client */
    if (on_title && ev->button == 1) {
        if (ev->time - last_time < 400 && last_c == c && last_time) {
            wm_set_maximized(c, !c->maximized);
            last_time = 0;                     /* swallow the triple-click too */
            return;
        }
        last_time = ev->time;                   /* remember this click */
        last_c = c;
    }

    if (c->fullscreen || c->maximized)
        return;                                /* no drags while pinned */

    /* dragging a tiled window pops it out of the layout */
    if (ws_tiling[c->ws] && !c->floating && !c->transient && !c->dock) {
        c->floating = true;
        wm_arrange();
    }

    if (on_title && ev->button == 1) {
        drag_begin(c, DRAG_MOVE, 0, ev->x_root, ev->y_root);
        return;
    }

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
    else if (y < GALAXY_RESIZE_EDGE && (c->no_decor || c->fullscreen))
        edge |= EDGE_T;
    if (!edge) {
        if (on_title)                                 /* fallback: move  */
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
    if (c->fullscreen)
        return;                                /* pinned: no drags */
    if (ws_tiling[c->ws] && !c->floating && !c->transient && !c->dock) {
        c->floating = true;
        wm_arrange();
    }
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
    Client *c = drag.c;

    if (drag.mode == DRAG_MOVE) {
        c->x = drag.ox + dx;
        c->y = drag.oy + dy;
        XMoveWindow(dpy, c->frame, c->x, c->y);
        return;
    }

    /* resize: start from the grab geometry, then pull the armed edges */
    int nx = drag.ox, ny = drag.oy, nw = drag.ow, nh = drag.oh;
    if (drag.edge & EDGE_L) { nx = drag.ox + dx; nw = drag.ow - dx; }
    if (drag.edge & EDGE_R) { nw = drag.ow + dx; }
    if (drag.edge & EDGE_T) { ny = drag.oy + dy; nh = drag.oh - dy; }
    if (drag.edge & EDGE_B) { nh = drag.oh + dy; }
    if (nw < c->min_w + c->decw) nw = c->min_w + c->decw;   /* size floor */
    if (nh < c->min_h + c->dech) nh = c->min_h + c->dech;
    c->x = nx; c->y = ny; c->w = nw; c->h = nh;
    XMoveResizeWindow(dpy, c->frame, nx, ny, (unsigned)nw, (unsigned)nh);
    frame_sync_client(c);
}

/*
 * frame_pointer_release() — the drag ends: release the pointer grab
 * and clear the drag state.
 */
void frame_pointer_release(void)
{
    if (!drag.c)
        return;
    XUngrabPointer(dpy, CurrentTime);
    drag.c = nullptr;
    drag.mode = DRAG_NONE;
}
