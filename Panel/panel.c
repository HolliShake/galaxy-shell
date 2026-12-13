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
 *
 * Drawing goes through the Cairo canvas (Common/draw.c): every pixel
 * is painted into the bar's off-screen double buffer and blitted once
 * per frame; hover glow and press feedback repaint only the dirty
 * rectangles of the applets they belong to.  Input routes through the
 * shared hit-region table (panel_region_begin/add, polybar-style
 * action blocks): the applets' draw hooks register clickable
 * rectangles, and ButtonPress, ButtonRelease, wheel and MotionNotify
 * all look the region under the pointer up in that one list.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"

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
static bool  s_laid_out;               /* first layout done?          */
static bool  s_shown[MAX_APPLETS];     /* visible on the bar last layout */
static int   s_want[MAX_APPLETS];      /* last measured applet width   */

/*
 * Dirty-region state (section 0): the last-painted span of every
 * applet, the center box and the chevrons, plus the content marks
 * applets raise when their text changes in place (same width).
 * panel_update() diffs these against the fresh layout and repaints
 * only the changed rectangles — a full-bar repaint now happens only
 * for structural changes (first paint, resize, theme/config flips).
 */
static int   s_paint_x0[MAX_APPLETS]; /* last painted span start     */
static int   s_paint_x1[MAX_APPLETS];  /* last painted span end        */
static bool  s_content[MAX_APPLETS];   /* content changed in place     */
static int   s_center_paint_x, s_center_paint_w;   /* center box painted */
static int   s_chev_paint_x[2];        /* painted chevron x, -1 none  */
static unsigned s_paint_gen;          /* config generation at paint   */

/*
 * napplets() — the registry size, clamped to the capacity of the
 * per-applet state arrays above so a larger registry cannot index past
 * them (applets beyond MAX_APPLETS are simply not laid out).
 */
static int napplets(void)
{
    return g_panel_applet_count < MAX_APPLETS
        ? g_panel_applet_count : MAX_APPLETS;
}

/* The center segment's box (the title applet centers inside it). */
static int s_center_x, s_center_w;

/* Overflow chevron per side segment: x position, -1 when absent. */
static int s_chev_x[2];

/* ------------------------------------------------------------------ */
/* Hit regions — the one click-routing table                           */
/* ------------------------------------------------------------------ */

/* A registered clickable rectangle.  Registered during paint by the
 * applets' draw hooks (and by the chevrons) and looked up by
 * ButtonPress / wheel / MotionNotify.  applet < 0 marks a chevron:
 * action is then the PanelSegment it opens the popover for. */
typedef struct {
    Window window;                     /* bar or popover               */
    int x, y, w, h;                   /* window-local rect             */
    int applet;                        /* registry index, or -1 chevron */
    int action;                        /* applet-specific action id     */
    unsigned button;                   /* which button triggers it      */
} HitRegion;

#define MAX_REGIONS 48                 /* pills + applets + chevrons   */

static HitRegion s_regions[MAX_REGIONS];
static int       s_region_count;
static int       s_last_action;        /* action of the routed region  */

/* The current registration context: which window is being painted and
 * which applet's draw hook is running.  paint() and popover_paint()
 * set these around every applet draw call. */
static Window g_region_window;
static int    s_region_applet;

/* Animation clock for the glide and the hover easing. */
static unsigned long s_last_tick;
static int s_displayed_fps = -1;

/* Per-applet interactive state (hover glow / press feedback), eased by
 * panel_tick and repainted only over the applet's dirty rectangle. */
static double s_hover[MAX_APPLETS];    /* eased glow intensity 0..1     */
static double s_hover_target[MAX_APPLETS];
static bool   s_pressed[MAX_APPLETS];

/* The on-bar bounding rectangle of each applet's regions — where its
 * hover glow paints.  Refreshed by every region registration. */
static int s_rect_x0[MAX_APPLETS], s_rect_x1[MAX_APPLETS];

/*
 * panel_region_begin() — start a paint on window <w>: forget the
 * regions that window's previous paint registered and make it the
 * registration target.  Applet hover rectangles reset with them.
 */
void panel_region_begin(Window w)
{
    int kept = 0;
    for (int i = 0; i < s_region_count; i++)
        if (s_regions[i].window != w)
            s_regions[kept++] = s_regions[i];
    s_region_count = kept;
    g_region_window = w;
    if (w == g_panel_win)
        for (int i = 0; i < napplets(); i++)
            s_rect_x0[i] = s_rect_x1[i] = 0;
}

/*
 * panel_region_add() — register a clickable rectangle at the current
 * context (window + applet).  x .. x+wd, full strip height; <action>
 * is the id click() reads back through panel_hit_action().  The first
 * region for an applet also (re)seeds its hover rectangle.
 */
void panel_region_add(int x, int wd, int action)
{
    int applet = s_region_applet;
    if (wd < 1)
        return;
    int idx = -1;
    for (int i = 0; i < s_region_count; i++)
        if (s_regions[i].window == g_region_window &&
                s_regions[i].applet == applet && s_regions[i].action == action)
            idx = i;                    /* same part repainted: reuse   */
    if (idx < 0) {
        if (s_region_count >= MAX_REGIONS)
            return;                     /* table full: not clickable    */
        idx = s_region_count++;
        s_regions[idx] = (HitRegion){ .window = g_region_window,
                                      .applet = applet, .action = action,
                                      .button = Button1 };
    }
    int H = panel_height();
    s_regions[idx].x = x - 3;                  /* fit inside 6+ px gaps */
    s_regions[idx].y = 0;
    s_regions[idx].w = wd + 6;
    s_regions[idx].h = H;

    if (applet >= 0 && applet < MAX_APPLETS && g_region_window == g_panel_win) {
        /* Only the bar's paints feed the hover rectangles: a paint on
         * the popover window registers popover-local x positions, and
         * those must never leak into the bar's hover glow (the glow
         * would draw at the popover's x — a visibly misaligned chip). */
        if (s_rect_x0[applet] >= s_rect_x1[applet] ||
                x - 2 < s_rect_x0[applet])
            s_rect_x0[applet] = x - 2;
        if (x + wd + 2 > s_rect_x1[applet])
            s_rect_x1[applet] = x + wd + 2;
    }
}

/* Set which applet's draw hook is running (registration context). */
void panel_region_applet(int index)
{
    s_region_applet = index;
}

/*
 * region_find() — the region under (x, y) on window <w>, or null.
 */
static const HitRegion *region_find(Window w, int x, int y)
{
    for (int i = 0; i < s_region_count; i++) {
        const HitRegion *r = &s_regions[i];
        if (r->window != w)
            continue;
        if (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h)
            return r;
    }
    return nullptr;
}

int panel_hit_action(void)
{
    return s_last_action;
}

/*
 * panel_region_lookup() — which applet's rectangle on window <w>
 * contains (x, y)?  Shared by the bar's own routing and by the
 * overflow popover (the applets register regions for both windows
 * through the same table).  Returns false when nothing matches;
 * on a match *applet is the registry index (>= 0) and *action the
 * region's action id.
 */
bool panel_region_lookup(Window w, int x, int y, int *applet, int *action)
{
    const HitRegion *r = region_find(w, x, y);
    if (!r)
        return false;
    /* the matched action becomes readable to click() through
     * panel_hit_action() — the routing contract of the table */
    s_last_action = r->action;
    if (applet)
        *applet = r->applet;
    if (action)
        *action = r->action;
    return true;
}

/* ------------------------------------------------------------------ */
/* Layout                                                              */
/* ------------------------------------------------------------------ */

/* Does <seg> have any applet in the popover? */
static bool seg_has_overflow(PanelSegment seg, const int *want,
                             const bool *over)
{
    for (int i = 0; i < napplets(); i++)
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
    for (int i = 0; i < napplets(); i++) {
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
static int shed_candidate(bool left, const int *want, const bool *over)
{
    int best = -1;
    for (int i = 0; i < napplets(); i++) {
        const PanelApplet *a = &g_panel_applets[i];
        if (!want[i] || over[i] || a->pinned)
            continue;
        if (a->segment != (left ? SEG_LEFT : SEG_RIGHT))
            continue;
        if (left)
            best = i;                  /* left: last registry match wins */
        else if (best < 0)
            best = i;                  /* right: first registry match wins */
    }
    return best;
}

static int pick_shed(const int *want, const bool *over, bool *from_left)
{
    int lw = seg_content(SEG_LEFT, want, over);
    int rw = seg_content(SEG_RIGHT, want, over);
    *from_left = lw > rw;

    int best = shed_candidate(*from_left, want, over);
    if (best < 0) {
        /* The wider side has nothing sheddable left (e.g. only pinned
         * applets remain): fall back to the other side instead of
         * giving up while the bar still overflows. */
        best = shed_candidate(!*from_left, want, over);
        if (best >= 0)
            *from_left = !*from_left;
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
    const int n = napplets();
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
        s_chev_x[0] = cursor;       /* seg_content() reserves a gap before it */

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
        s_want[i] = want[i];
        s_rect_x0[i] = 0;                   /* reseeded by regions     */
        s_rect_x1[i] = 0;
        bool shown = want[i] && !over[i];
        if (!s_laid_out || (shown && !s_shown[i]))
            s_cur[i] = s_target[i];         /* first layout / newly shown:
                                             * appear in place, no glide
                                             * from a stale position */
        s_shown[i] = shown;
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
    GFont *f = gfont_get(FONT_PANEL_BOLD);
    const char *g = point_left ? "\u00ab" : "\u00bb";

    gdraw_round_rect(w, theme_color(PAL_PRIMARY), (GalaxyColor){0},
                     x, py, CHEVRON_W, ph, ph / 2);
    if (f)
        gdraw_text(w, f, x + CHEVRON_W / 2 - gfont_text_width(f, g) / 2,
                   py + ph / 2 + 4, g, theme_color(PAL_BG));

    /* the chevron registers its own region: action = the segment */
    s_region_applet = -1;
    panel_region_add(x - 2, CHEVRON_W + 4,
                     point_left ? SEG_LEFT : SEG_RIGHT);
}

/*
 * draw_glass() — the bar's frosted-glass background: a vertical Cairo
 * gradient with alpha, replacing the former flat opaque fill.  With
 * the optional compositor blur running, the strip reads as ground
 * glass over the content scrolling beneath; with blur off — or no
 * compositor at all, where the canvas flattens alpha — the same
 * gradient stays a near-opaque surface, so the bar remains readable
 * in every mode.  Called from paint() only, inside the active clip.
 */
static void draw_glass(Window w)
{
    int H = panel_height();
    bool blur = g_composite &&
        cfg_bool("material.blur", DEFAULT_CONFIG_MATERIAL_BLUR);
    int a_top = blur ? 0xd8 : 0xf2;        /* 85 % frosted · 95 % plain */
    int a_bot = blur ? 0xe8 : 0xfa;
    /* the panel surface eases toward the raised frame surface toward
     * the lower edge: a quiet vertical shade that gives the bar depth
     * without disturbing the text contrast */
    GalaxyColor top = theme_color_alpha(PAL_PANEL, a_top);
    GalaxyColor low = theme_color_alpha(PAL_FRAME_BG, a_bot);
    gdraw_gradient(w, 0, 0, sw, H, top, low, false);
}

/*
 * paint() — repaint the bar at the CURRENT (animated) positions into
 * its Cairo double buffer and blit once.  <dirty> is null for a full
 * repaint; otherwise the buffer is cleared and repainted through a
 * clip of exactly the dirty rectangles (cairo_rectangle +
 * cairo_clip), so everything outside them keeps the previous frame's
 * pixels.  Translucent areas are always cleared before the glass is
 * painted, so alpha never accumulates from stale pixels.  <record>
 * updates the last-painted spans used by the next dirty diff.
 *
 * Every applet's draw hook runs on every paint (even clipped ones):
 * that is what keeps the shared hit-region table and the hover
 * rectangles in sync with the layout; only the pixels are clipped.
 */
static void paint(const GalaxyDirty *dirty, bool record)
{
    if (!g_panel_win)
        return;
    Window w = g_panel_win;
    int H = panel_height();

    bool clipped = dirty && !dirty->full && dirty->count > 0;
    if (dirty && dirty->full)
        dirty = nullptr;                    /* full: paint unclipped */
    if (dirty && !clipped)
        return;                             /* empty damage: no repaint */

    if (clipped)
        gdraw_clip_dirty(w, dirty);
    /* erase what this pass owns (the whole bar, or just the dirty
     * region) so the translucent glass starts from clean pixels
     * instead of compositing over the previous frame */
    gdraw_clear(w);
    draw_glass(w);

    /* GALAXY_DIRTY_DEBUG=1: report how much of the bar this pass
     * repainted (the smoke suite greps this to prove general updates
     * clip to the damaged rectangles). */
    static int dbg = -1;
    if (dbg < 0)
        dbg = getenv("GALAXY_DIRTY_DEBUG") != nullptr;
    if (dbg) {
        if (!clipped)
            fprintf(stderr, "panel: full repaint %dx%d\n", sw, H);
        else {
            long area = 0;
            for (int i = 0; i < dirty->count; i++)
                area += (long)dirty->rects[i].width *
                        dirty->rects[i].height;
            fprintf(stderr, "panel: clipped repaint %ld px of %d (%d rect%s)\n",
                    area, sw * H, dirty->count,
                    dirty->count == 1 ? "" : "s");
        }
    }

    /* applets at their animated positions; each draw hook registers
     * its clickable rectangles into the shared hit-region table */
    panel_region_begin(w);
    for (int i = 0; i < napplets(); i++) {
        if (s_over[i])
            continue;                       /* lives in the popover   */
        int x = (int)(s_cur[i] + 0.5);
        panel_region_applet(i);
        g_panel_applets[i].draw(w, x);
    }

    /* hover glow and press feedback over the applets' rectangles */
    for (int i = 0; i < napplets(); i++) {
        double glow = s_hover[i];
        if (s_pressed[i])
            glow = 1.0;                     /* full while pressed       */
        if (glow <= 0.02 || s_rect_x1[i] <= s_rect_x0[i])
            continue;
        GalaxyColor tint = s_pressed[i]
            ? gcolor(0, 0, 0, (int)(0x50 * glow))
            : gcolor(255, 255, 255, (int)(0x20 * glow));
        gdraw_round_rect(w, tint, (GalaxyColor){0},
                         s_rect_x0[i], 2, s_rect_x1[i] - s_rect_x0[i],
                         H - 4, 6);
    }

    /* the overflow chevrons (regions carry their segment as action) */
    panel_region_applet(-1);
    if (s_chev_x[0] >= 0)
        draw_chevron(w, s_chev_x[0], false);       /* left: points right */
    if (s_chev_x[1] >= 0)
        draw_chevron(w, s_chev_x[1], true);        /* right: points left */

    if (clipped)
        gdraw_clip_pop(w);
    gdraw_flush(w);

    if (record) {
        for (int i = 0; i < napplets(); i++) {
            if (s_over[i] || s_want[i] <= 0) {
                s_paint_x0[i] = s_paint_x1[i] = 0;
                continue;
            }
            int x = (int)(s_cur[i] + 0.5);
            s_paint_x0[i] = x - 2;
            s_paint_x1[i] = x + s_want[i] + 2;
        }
        s_center_paint_x = s_center_x;
        s_center_paint_w = s_center_w;
        s_chev_paint_x[0] = s_chev_x[0];
        s_chev_paint_x[1] = s_chev_x[1];
    }
}

/* ------------------------------------------------------------------ */
/* Dirty-region diffing                                                 */
/* ------------------------------------------------------------------ */

/*
 * span_current() — the span applet <i> is about to occupy at its
 * animated position, or the empty span when it is not on the bar.
 * The title (center segment) paints centered inside its box rather
 * than at the layout cursor, so its damage is the center box.
 */
static void span_current(int i, int *x0, int *x1)
{
    if (s_over[i] || s_want[i] <= 0) {
        *x0 = *x1 = 0;
        return;
    }
    if (g_panel_applets[i].segment == SEG_CENTER) {
        *x0 = s_center_x;
        *x1 = s_center_x + s_center_w;
        return;
    }
    int x = (int)(s_cur[i] + 0.5);
    *x0 = x - 2;
    *x1 = x + s_want[i] + 2;
}

/*
 * collect_damage() — build the dirty-rectangle set for one repaint:
 * every applet whose position, width or overflow state changed since
 * the last paint, every applet with a content mark, the center box
 * when it moved, and the chevrons when they shifted.  Returns true
 * when at least one rectangle is damaged (or the set degraded to a
 * full repaint); false means nothing on the bar changed at all.
 */
static bool collect_damage(GalaxyDirty *dirty)
{
    bool any = false;
    dirty_reset(dirty, false);
    for (int i = 0; i < napplets(); i++) {
        int nx0, nx1;
        span_current(i, &nx0, &nx1);
        bool changed = s_content[i] ||
                nx0 != s_paint_x0[i] || nx1 != s_paint_x1[i];
        if (!changed)
            continue;
        dirty_add(dirty, s_paint_x0[i], 0, s_paint_x1[i] - s_paint_x0[i],
                  panel_height());           /* the old span          */
        dirty_add(dirty, nx0, 0, nx1 - nx0,
                 panel_height());            /* ...and the new one    */
        any = true;
    }
    /* the center box may move (side segments widened) without the
     * title's own span diff catching it, because the title paints
     * inside the box it is handed */
    if (s_center_x != s_center_paint_x ||
            s_center_w != s_center_paint_w) {
        dirty_add(dirty, s_center_paint_x, 0, s_center_paint_w,
                  panel_height());
        dirty_add(dirty, s_center_x, 0, s_center_w, panel_height());
        any = true;
    }
    for (int c = 0; c < 2; c++) {            /* shifted chevrons       */
        if (s_chev_x[c] != s_chev_paint_x[c]) {
            if (s_chev_paint_x[c] >= 0)
                dirty_add(dirty, s_chev_paint_x[c], 0, CHEVRON_W,
                          panel_height());
            if (s_chev_x[c] >= 0)
                dirty_add(dirty, s_chev_x[c], 0, CHEVRON_W, panel_height());
            any = true;
        }
    }
    return any || dirty_is_full(dirty);
}

/*
 * paint_dirty() — repaint only the union of the given applets' (and
 * optionally the pointer's) rectangles: clip the canvas, run the
 * normal paint (the persistent buffer keeps every other pixel), blit.
 * This is what hover transitions and press feedback use so the rest
 * of the bar is never repainted.
 */
static void paint_dirty(int a, int b)
{
    if (!g_panel_win)
        return;
    int x0 = sw, x1 = 0;
    int idx[2] = { a, b };
    for (int k = 0; k < 2; k++) {
        int i = idx[k];
        if (i < 0 || i >= napplets() || s_over[i])
            continue;
        if (s_rect_x1[i] <= s_rect_x0[i])
            continue;
        if (s_rect_x0[i] < x0)
            x0 = s_rect_x0[i];
        if (s_rect_x1[i] > x1)
            x1 = s_rect_x1[i];
    }
    if (x1 <= x0)
        return;
    GalaxyDirty dirty;
    dirty_reset(&dirty, false);
    dirty_add(&dirty, x0, 0, x1 - x0, panel_height());
    paint(&dirty, false);
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

/*
 * panel_init() — create and map the panel window.
 *
 * The surface is created through the backend interface: an
 * override-redirect (unmanaged — we position and restack it
 * ourselves) glass surface we paint every pixel of.  When the
 * compositor runs and a 32-bit visual exists it is an ARGB window;
 * the panel surface itself stays opaque.  Otherwise it inherits the
 * parent visual and also renders opaque.
 */
void panel_init(void)
{
    if (g_panel_win)
        return;
    GalaxySurfaceDesc desc = surface_desc(
        0, 0, sw, panel_height(),
        GEM_EXPOSE | GEM_PRESS | GEM_RELEASE | GEM_MOTION | GEM_LEAVE,
        true, true);
    g_panel_win = backend_surface_create(&desc);
    if (!g_panel_win)
        return;
    backend_surface_map(g_panel_win);
    wm_restack_panel();
    panel_update();                          /* first layout + paint */
}

/*
 * panel_resize() — apply a new [panel] height live: move/resize the
 * strip to the new extent, resize the Cairo double buffer, re-align
 * the tray host and relayout.
 */
void panel_resize(void)
{
    if (!g_panel_win)
        return;
    backend_surface_configure(g_panel_win, 0, 0, (unsigned)sw,
                      (unsigned)panel_height());
    gdraw_resize(g_panel_win, sw, panel_height());
    tray_panel_update();                 /* the tray host follows suit */
    s_paint_gen = 0;                     /* buffer realloc: full repaint */
    panel_update();
}

/*
 * panel_update() — relayout and repaint.  Called whenever anything
 * changes (focus, clock tick, workspace switch, tray icon docking).
 * The layout is recomputed from scratch every time; the PAINT is not:
 * the damage since the last painted frame is diffed (applet spans,
 * center box, chevrons, content marks) and only the changed
 * rectangles are cleared and repainted.  Structural changes — first
 * paint, a config/theme flip, a resize — repaint the full bar, and
 * open popovers follow the new layout either way.
 */
void panel_update(void)
{
    if (!g_panel_win)
        return;                              /* not created yet */
    layout();
    GalaxyDirty dirty;
    if (s_paint_gen != config_generation()) {
        /* theme/config changed: the whole surface is damage */
        dirty_reset(&dirty, true);
        s_paint_gen = config_generation();
    } else if (!collect_damage(&dirty)) {
        /* nothing on the bar changed: keep the previous frame */
        popover_panel_changed();
        return;
    }
    paint(dirty_is_full(&dirty) ? nullptr : &dirty, true);
    for (int i = 0; i < napplets(); i++)
        s_content[i] = false;                 /* marks consumed */
    popover_panel_changed();
}

/*
 * panel_applet_touch() — mark one applet's content as changed.  The
 * dirty diff cannot see content that changed without moving or
 * resizing (the minute rollover inside a same-width clock, a
 * same-width title, the bright pill of another workspace), so the
 * applet's owner raises this mark and the next panel_update()
 * repaints its rectangle.
 */
void panel_applet_touch(const char *name)
{
    if (!name)
        return;
    for (int i = 0; i < napplets(); i++)
        if (strcmp(g_panel_applets[i].name, name) == 0) {
            s_content[i] = true;
            return;
        }
}

/*
 * panel_expose() — repaint a freshly exposed piece of the bar.  The
 * paint is clipped to the exposed rectangle; the rest of the buffer
 * is still valid, and the recorded spans are not touched because
 * nothing moved — only the window's pixels were lost.
 */
void panel_expose(int x, int y, int w, int h)
{
    if (!g_panel_win || w < 1 || h < 1)
        return;
    GalaxyDirty dirty;
    dirty_reset(&dirty, false);
    dirty_add(&dirty, x, y, w, h);
    paint(&dirty, false);
}

void panel_refresh_fps(void)
{
    int fps = compositor_render_fps();
    if (fps == s_displayed_fps)
        return;
    s_displayed_fps = fps;
    for (int i = 0; i < napplets(); i++) {
        if (strcmp(g_panel_applets[i].name, "fps") != 0)
            continue;
        paint_dirty(i, -1);
        return;
    }
}

/*
 * panel_tick() — the animation driver, called every main-loop pass:
 * glides every applet toward its layout target with the shared
 * exponential-approach easing (frame-rate independent), repainting
 * whenever something moved, advances the hover glow easing with a
 * dirty-rectangle repaint per applet, and slides the popover.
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
    for (int i = 0; i < napplets(); i++) {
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
    if (moved) {
        /* Repaint only the rectangles the glide crossed: each moving
         * applet contributes its last-painted span and the span it
         * occupies now.  The buffer keeps everything else. */
        GalaxyDirty dirty;
        if (collect_damage(&dirty))
            paint(dirty_is_full(&dirty) ? nullptr : &dirty, true);
        popover_tick();
        return;                             /* clipped paint covers hover */
    }

    /* hover glow easing — repaint only the applets whose glow moved */
    bool glowed = false;
    for (int i = 0; i < napplets(); i++) {
        if (fabs(s_hover[i] - s_hover_target[i]) < 0.01) {
            s_hover[i] = s_hover_target[i];
            continue;
        }
        s_hover[i] = anim_exp_approach(s_hover[i], s_hover_target[i],
                                       120.0, (double)elapsed);
        glowed = true;
    }
    if (glowed) {
        for (int i = 0; i < napplets(); i++)
            if (s_hover[i] > 0.01 || s_hover_target[i] > 0.01)
                paint_dirty(i, -1);
    }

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
    return i >= 0 && i < napplets() && s_over[i];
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
 * panel_click() — route a button press on the bar through the
 * hit-region table: the chevrons open the popover, applet regions run
 * their click() (with the matched action id readable via
 * panel_hit_action()), and wheel scrolls go to the hovered applet's
 * wheel hook.  Pressing an applet also engages its press feedback.
 */
void panel_click(const GalaxyPointerEvent *ev)
{
    int x = ev->x;                           /* panel-local x coordinate  */
    int y = ev->y;

    /* wheel scrolls: routed to the hovered applet's wheel hook */
    if (ev->button == GBUTTON_WHEEL_UP || ev->button == GBUTTON_WHEEL_DN) {
        const HitRegion *r = region_find(g_panel_win, x, y);
        if (r && r->applet >= 0 &&
                g_panel_applets[r->applet].wheel) {
            g_panel_applets[r->applet].wheel(
                ev->button == GBUTTON_WHEEL_UP ? 1 : -1);
        }
        return;
    }
    if (ev->button != 1)                     /* only the left button acts */
        return;

    const HitRegion *r = region_find(g_panel_win, x, y);
    if (!r)
        return;
    if (r->applet < 0) {
        /* the overflow chevrons open the popover (action = segment) */
        popover_toggle(r->action == SEG_LEFT ? SEG_LEFT : SEG_RIGHT);
        return;
    }
    int applet = r->applet;
    int action = r->action;
    s_last_action = action;
    s_pressed[applet] = true;                 /* press feedback          */
    paint_dirty(applet, -1);
    if (g_panel_applets[applet].click)
        g_panel_applets[applet].click();
}

/*
 * panel_motion() — pointer moved over the bar: retarget the hover
 * glow (eased by panel_tick) and repaint just the old and new
 * applets' rectangles.
 */
void panel_motion(const GalaxyPointerEvent *ev)
{
    if (ev->window != g_panel_win)
        return;
    const HitRegion *r = region_find(g_panel_win, ev->x, ev->y);
    int target = (r && r->applet >= 0) ? r->applet : -1;
    if (target >= 0 && strcmp(g_panel_applets[target].name, "pills") == 0)
        target = -1;

    int previous = -1;
    for (int i = 0; i < napplets(); i++) {
        if (s_hover_target[i] > 0.0)
            previous = i;
        s_hover_target[i] = (i == target) ? 1.0 : 0.0;
    }
    if (target != previous) {
        /* seed the new glow instantly visible at ~0.15 so the user
         * sees the hover before the easing warms up */
        if (target >= 0 && s_hover[target] < 0.15)
            s_hover[target] = 0.15;
        if (previous >= 0 && target != previous)
            paint_dirty(previous, target);
        else if (target >= 0)
            paint_dirty(target, -1);
    }
}

/*
 * panel_leave() — pointer left the bar: fade every hover glow out.
 */
void panel_leave(void)
{
    for (int i = 0; i < napplets(); i++) {
        s_hover_target[i] = 0.0;
        s_pressed[i] = false;
    }
}

/*
 * panel_release() — the button came up on the bar: end the pressed
 * applet's press feedback.
 */
void panel_release(const GalaxyPointerEvent *ev)
{
    if (ev->window != g_panel_win)
        return;
    for (int i = 0; i < napplets(); i++) {
        if (s_pressed[i]) {
            s_pressed[i] = false;
            paint_dirty(i, -1);
        }
    }
}