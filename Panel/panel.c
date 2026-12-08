/*
 * panel.c — the top panel bar and its three-segment layout (Panel/).
 *
 * The panel is a full-width, panel_height() tall override-redirect
 * strip at the top of the screen.  This file owns the bar itself and
 * — the important part — the LAYOUT ENGINE:
 *
 *   1. Measure: every applet's width() hook reports its desired
 *      width (0 = hidden).
 *   2. Pack: the applets belong to three segments — left (logo,
 *      workspace pills), center (the focused-window title), right
 *      (the status group, tray, clock).  Each segment is packed into
 *      its own box and the three boxes are separated by SEG_GAP, so
 *      segments can never collide.
 *   3. Shed: when the three boxes do not fit the screen the title
 *      shrinks first (it truncates), then hides; after that the
 *      innermost applets of the wider side move into the overflow
 *      popover (Panel/popover.c) — a system-tray-style popup that
 *      slides out below the bar — until everything fits.  Pinned
 *      applets (the tray) never move.
 *   4. Glide: applet positions are animated toward their layout
 *      targets by panel_tick() (shared exp-approach easing), so when
 *      a tray icon docks, a pill widens or the title changes, the
 *      whole bar reshuffles smoothly instead of snapping.
 *
 * Content lives in Applets/ and is composed through the
 * g_panel_applets registry in Applets/applets.c.
 */
#include "galaxy/galaxy.h"
#include "galaxy/cairo_draw.h"

/* Layout constants — the geometry contract of the bar. */
#define PANEL_EDGE  14     /* outer margin from the screen edges       */
#define APPLET_GAP   8     /* gap between applets inside a segment     */
#define SEG_GAP     24     /* guaranteed gap between segment boxes     */
#define CHEVRON_W   26     /* the overflow chevron chip                */
#define TITLE_MIN   64     /* the center box's floor before it hides   */
#define MAX_APPLETS 16     /* registry capacity for layout state       */

/* Per-applet layout state, indexed like g_panel_applets. */
static bool  s_over[MAX_APPLETS];      /* lives in the popover?        */
static int   s_target[MAX_APPLETS];    /* layout-assigned panel x      */
static double s_cur[MAX_APPLETS];      /* animated x (exp-approach)    */
static bool  s_laid_out;               /* first layout done?           */

/* The center segment's box (the title applet centers inside it). */
static int s_center_x, s_center_w;

/* Overflow chevron per side segment: x position, -1 when absent.
 * Hit rectangles are refreshed by every paint. */
static int s_chev_x[2];                /* [0] = left, [1] = right      */
static int s_chev_hit_x[2], s_chev_hit_w[2];

/* Animation clock for the glide. */
static unsigned long s_last_tick;

/* ------------------------------------------------------------------ */
/* Layout                                                              */
/* ------------------------------------------------------------------ */

/* Does <seg> have any applet in the popover? */
static bool seg_has_overflow(PanelSegment seg, const int *want,
                             const bool *over)
{
    for (int i = 0; i < g_panel_applet_count; i++)
        if (g_panel_applets[i].segment == seg && want[i] && over[i])
            return true;
    return false;
}

/*
 * seg_content() — total on-bar width of one segment's visible
 * (non-hidden, non-overflowing) applets, including the gaps between
 * them and the segment's chevron when it has overflowed.
 */
static int seg_content(PanelSegment seg, const int *want, const bool *over)
{
    int w = 0, n = 0;
    bool overflowed = false;
    for (int i = 0; i < g_panel_applet_count; i++) {
        if (g_panel_applets[i].segment != seg || !want[i])
            continue;
        if (over[i]) {
            overflowed = true;
            continue;
        }
        w += want[i];
        n++;
    }
    if (n)
        w += APPLET_GAP * (n - 1);
    if (overflowed)
        w += CHEVRON_W + (n ? APPLET_GAP : 0);
    return w;
}

/*
 * pick_shed() — choose the next applet to move into the popover when
 * the bar does not fit: the innermost (closest to the center) visible
 * applet of the currently wider side.  Edge-anchored applets (logo at
 * the far left, clock at the far right) therefore stay on the bar the
 * longest, and pinned applets (the tray) never move at all.  Returns
 * the registry index, or -1 when there is nothing left to shed.
 */
static int pick_shed(const int *want, const bool *over, bool *from_left)
{
    int lw = seg_content(SEG_LEFT, want, over);
    int rw = seg_content(SEG_RIGHT, want, over);
    *from_left = lw > rw;

    int best = -1;
    for (int i = 0; i < g_panel_applet_count; i++) {
        const PanelApplet *a = &g_panel_applets[i];
        if (!want[i] || over[i] || a->pinned)
            continue;
        if (*from_left ? a->segment == SEG_LEFT : a->segment == SEG_RIGHT) {
            if (*from_left)
                best = i;              /* left: last registry match wins */
            else if (best < 0)
                best = i;              /* right: first registry match wins */
        }
    }
    return best;
}

/*
 * layout() — measure every applet, pack the three segments into
 * non-overlapping boxes, decide what overflows, and assign each
 * visible applet its target x.  Runs on every panel_update(); cheap
 * (the applets' measurements are time-gated snapshots).
 */
static void layout(void)
{
    const PanelApplet *A = g_panel_applets;
    const int n = g_panel_applet_count;
    int want[MAX_APPLETS] = { 0 };
    bool over[MAX_APPLETS] = { false };

    for (int i = 0; i < n && i < MAX_APPLETS; i++)
        want[i] = A[i].width ? A[i].width() : 0;

    /* the center segment is the (single) title; its box is flexible */
    int cw = 0;
    for (int i = 0; i < n; i++)
        if (A[i].segment == SEG_CENTER)
            cw += want[i];

    /*
     * Shed loop.  Order of last resort: shrink the title to TITLE_MIN,
     * hide it entirely, then move the innermost applets of the wider
     * side into the popover until the three boxes fit.
     */
    for (;;) {
        int lw = seg_content(SEG_LEFT, want, over);
        int rw = seg_content(SEG_RIGHT, want, over);
        int avail = sw - 2 * PANEL_EDGE - 2 * SEG_GAP;
        if (lw + cw + rw <= avail)
            break;                          /* everything fits */

        if (cw > TITLE_MIN) {
            cw = TITLE_MIN;                 /* 1st: truncate the title */
            continue;
        }
        if (cw > 0) {
            cw = 0;                         /* 2nd: hide the title    */
            continue;
        }
        bool from_left;
        int i = pick_shed(want, over, &from_left);
        if (i < 0)
            break;      /* pathological (tiny screen): nothing left   */
        over[i] = true;                     /* 3rd: into the popover  */
    }

    /* Side boxes: left grows from the left edge, right from the right. */
    int lw = seg_content(SEG_LEFT, want, over);
    int rw = seg_content(SEG_RIGHT, want, over);

    /* Center box: centered, then clamped away from the side boxes.
     * By construction of the shed loop these clamps are no-ops for
     * any sane screen; they keep the segments from colliding even on
     * pathological ones. */
    s_center_w = cw;
    s_center_x = sw / 2 - cw / 2;
    int left_end = PANEL_EDGE + lw + SEG_GAP;
    int right_start = sw - PANEL_EDGE - rw - SEG_GAP;
    if (s_center_x < left_end)
        s_center_x = left_end;
    if (s_center_x + s_center_w > right_start) {
        s_center_w = right_start - s_center_x;
        if (s_center_w < 0)
            s_center_w = 0;
    }

    /* Assign target positions. */
    s_chev_x[0] = s_chev_x[1] = -1;

    int cursor = PANEL_EDGE;                /* left segment           */
    for (int i = 0; i < n; i++) {
        if (A[i].segment != SEG_LEFT || !want[i] || over[i])
            continue;
        s_target[i] = cursor;
        cursor += want[i] + APPLET_GAP;
    }
    if (seg_has_overflow(SEG_LEFT, want, over))
        s_chev_x[0] = cursor - APPLET_GAP;

    cursor = sw - PANEL_EDGE - rw;          /* right segment          */
    if (seg_has_overflow(SEG_RIGHT, want, over)) {
        s_chev_x[1] = cursor;
        cursor += CHEVRON_W + APPLET_GAP;
    }
    for (int i = 0; i < n; i++) {
        if (A[i].segment != SEG_RIGHT || !want[i] || over[i])
            continue;
        s_target[i] = cursor;
        cursor += want[i] + APPLET_GAP;
    }

    /* Commit: remember which applets overflow and seed animation. */
    for (int i = 0; i < n && i < MAX_APPLETS; i++) {
        s_over[i] = over[i];
        if (!s_laid_out)
            s_cur[i] = s_target[i];         /* first layout: no glide */
    }
    s_laid_out = true;
}

/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

/*
 * draw_chevron() — the overflow chip: a solid primary (orange)
 * rounded button with a guillemet pointing toward where the
 * segment's hidden applets went.  The accent color is deliberate —
 * it is the one solid chip of that color on the bar, a clear
 * "click me" affordance (and what the smoke test looks for).
 */
static void draw_chevron(Window w, int x, bool point_left)
{
    int H = panel_height();
    int ph = 22, py = (H - ph) / 2;
    XftFont *f = font_get(FONT_PANEL_BOLD);
    const char *g = point_left ? "\u00ab" : "\u00bb";

    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, w)) {
        galaxy_cairo_fill_rounded(canvas.context, pal(PAL_PRIMARY),
                                  x, py, CHEVRON_W, ph, ph / 2);
        galaxy_cairo_end(&canvas);
    }
    draw_text(w, f, x + CHEVRON_W / 2 - text_width(f, g) / 2,
              py + ph / 2 + 4, g, pal(PAL_BG));
}

/*
 * paint() — repaint the whole panel at the CURRENT (animated)
 * positions: opaque background, every visible applet at its cursor,
 * and the chevrons for segments with overflow.  Hit rectangles are
 * refreshed by the applets' draw hooks, so clicks always match what
 * is on screen, even mid-glide.
 */
static void paint(void)
{
    if (!g_panel_win)
        return;
    Window w = g_panel_win;
    int H = panel_height();

    /* solid surface prevents content behind the panel showing through */
    win_fill(w, pal(PAL_PANEL), 0, 0, sw, H);

    /* applets at their animated positions */
    for (int i = 0; i < g_panel_applet_count; i++) {
        if (s_over[i])
            continue;                       /* lives in the popover   */
        int x = (int)(s_cur[i] + 0.5);
        g_panel_applets[i].draw(w, x);
    }

    /* the overflow chevrons */
    if (s_chev_x[0] >= 0) {
        draw_chevron(w, s_chev_x[0], false);        /* left: points right */
        s_chev_hit_x[0] = s_chev_x[0] - 4;
        s_chev_hit_w[0] = CHEVRON_W + 8;
    } else {
        s_chev_hit_w[0] = 0;
    }
    if (s_chev_x[1] >= 0) {
        draw_chevron(w, s_chev_x[1], true);         /* right: points left */
        s_chev_hit_x[1] = s_chev_x[1] - 4;
        s_chev_hit_w[1] = CHEVRON_W + 8;
    } else {
        s_chev_hit_w[1] = 0;
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

/*
 * panel_init() — create and map the panel window.
 *
 * The window is override-redirect (no WM manages it — we position and
 * restack it ourselves) and painted entirely by us (background_pixmap
 * None).  When the compositor runs and a 32-bit visual exists it is an
 * ARGB window in composited mode; the panel surface itself stays opaque.
 * Otherwise it inherits the parent visual and also renders opaque.
 */
void panel_init(void)
{
    XSetWindowAttributes attrs;
    attrs.override_redirect = True;          /* unmanaged strip           */
    attrs.event_mask = ExposureMask | ButtonPressMask;   /* redraw + clicks */
    attrs.background_pixmap = None;          /* we paint every pixel ourselves */
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    if (g_composite && g_have_argb) {
        /* composited path: ARGB visual, painted with an opaque surface */
        g_panel_win = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, panel_height(), 0,
                                    32, InputOutput, g_argb_visual,
                                    CWEventMask | CWBackPixmap | CWOverrideRedirect |
                                    CWColormap | CWBorderPixel, &attrs);
    } else {
        /* software path: inherit the screen visual */
        g_panel_win = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, panel_height(), 0,
                                    CopyFromParent, InputOutput, CopyFromParent,
                                    CWEventMask | CWBackPixmap | CWOverrideRedirect,
                                    &attrs);
    }
    XMapWindow(dpy, g_panel_win);
    panel_update();                          /* first layout + paint */
}

/*
 * panel_resize() — apply a new [panel] height live: move/resize the
 * strip to the new extent, re-align the tray host and relayout.
 */
void panel_resize(void)
{
    if (!g_panel_win)
        return;
    XMoveResizeWindow(dpy, g_panel_win, 0, 0, (unsigned)sw,
                      (unsigned)panel_height());
    galaxy_cairo_resize(g_panel_win, sw, panel_height());
    tray_panel_update();                 /* the tray host follows suit */
    panel_update();
}

/*
 * panel_update() — relayout and repaint.  Called whenever anything
 * changes (focus, clock tick, workspace switch, tray icon docking) —
 * the layout is recomputed from scratch, so the bar always reflects
 * the applets' current widths, and open popovers follow the new
 * layout.
 */
void panel_update(void)
{
    if (!g_panel_win)
        return;                              /* not created yet */
    layout();
    paint();
    popover_panel_changed();
}

/*
 * panel_tick() — the animation driver, called every main-loop pass:
 * glides every applet toward its layout target with the shared
 * exponential-approach easing (frame-rate independent), repainting
 * whenever something moved, and advances the popover slide.
 */
void panel_tick(void)
{
    if (!g_panel_win)
        return;

    unsigned long now = now_ms();
    unsigned long elapsed = s_last_tick ? now - s_last_tick : 16;
    s_last_tick = now;
    if (elapsed > 100)
        elapsed = 100;

    bool moved = false;
    for (int i = 0; i < g_panel_applet_count; i++) {
        if (s_over[i])
            continue;
        double delta = s_target[i] - s_cur[i];
        if (fabs(delta) < 0.5) {
            s_cur[i] = s_target[i];
            continue;
        }
        s_cur[i] = anim_exp_approach(s_cur[i], s_target[i], 110.0,
                                     (double)elapsed);
        moved = true;
    }
    if (moved)
        paint();

    popover_tick();
}

/* The center segment's current box (panel-local x + width). */
void panel_center_box(int *x, int *w)
{
    *x = s_center_x;
    *w = s_center_w;
}

/* Is applet <i> currently living in the overflow popover? */
bool panel_applet_overflows(int i)
{
    return i >= 0 && i < g_panel_applet_count && s_over[i];
}

/*
 * panel_overflow_anchor() — the screen x under which the popover
 * should appear: the chevron of whichever side segment overflowed.
 * Returns the leftmost chevron, or -1 when nothing overflows.
 */
int panel_overflow_anchor(void)
{
    if (s_chev_x[1] >= 0)
        return s_chev_x[1];
    if (s_chev_x[0] >= 0)
        return s_chev_x[0];
    return -1;
}

/*
 * panel_click() — route a button press on the panel.
 *
 * Only the left button is interactive (plus the wheel: buttons 4/5 go
 * to the hovered applet's wheel hook).  The chevrons are checked
 * first, then the applet registry: the first applet whose hit()
 * claims the x coordinate gets its click() run.  Applets that
 * overflowed are skipped — they are not on the bar.
 */
void panel_click(XButtonEvent *ev)
{
    int x = ev->x;                           /* panel-local x coordinate  */
    (void)ev->y;                             /* y is irrelevant on a strip */

    /* wheel scrolls: routed to the hovered applet's wheel hook */
    if (ev->button == 4 || ev->button == 5) {
        for (int i = 0; i < g_panel_applet_count; i++) {
            const PanelApplet *a = &g_panel_applets[i];
            if (s_over[i] || !a->hit || !a->wheel)
                continue;
            if (a->hit(x)) {
                a->wheel(ev->button == 4 ? 1 : -1);
                return;
            }
        }
        return;
    }
    if (ev->button != 1)                     /* only the left button acts */
        return;

    /* the overflow chevrons open the popover */
    for (int side = 0; side < 2; side++) {
        if (s_chev_hit_w[side] &&
                x >= s_chev_hit_x[side] && x < s_chev_hit_x[side] + s_chev_hit_w[side]) {
            popover_toggle(side == 0 ? SEG_LEFT : SEG_RIGHT);
            return;
        }
    }

    for (int i = 0; i < g_panel_applet_count; i++) {
        const PanelApplet *a = &g_panel_applets[i];
        if (s_over[i] || !a->hit)
            continue;
        if (a->hit(x)) {
            a->click();                      /* run the applet's action */
            return;
        }
    }
}
