/*
 * panel.c — the top panel bar and its two-segment layout (Panel/).
 *
 * The panel is a full-width, panel_height() tall override-redirect
 * strip at the top of the screen.  This file owns the bar itself and
 * — the important part — the LAYOUT ENGINE:
 *
 *   1. Measure: every applet's width() hook reports its desired
 *      width (0 = hidden).
 *   2. Pack: the applets belong to two segments — left (logo,
 *      workspace pills) and right (the status group, tray, clock).
 *      Each segment is packed into its own box and the two boxes are
 *      separated by SEG_GAP, so segments can never collide.
 *   3. Shed: when the two boxes do not fit the screen, the innermost
 *      applets of the wider side move into the overflow popover
 *      (Panel/popover.c) — a system-tray-style popup that slides out
 *      below the bar — until everything fits.  Pinned applets (the
 *      tray) never move.
 *   4. Glide: applet positions are animated toward their layout
 *      targets by panel_tick() (shared exp-approach easing), so when
 *      a tray icon docks or a pill widens, the whole bar reshuffles
 *      smoothly instead of snapping.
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
#include "../Applets/applets.h"

/* Layout constants — the geometry contract of the bar. */
#define PANEL_EDGE  14     /* outer margin from the screen edges       */
#define APPLET_GAP   8     /* gap between applets inside a segment     */
#define SEG_GAP     24     /* guaranteed gap between segment boxes     */
#define CHEVRON_W   26     /* the overflow chevron chip                */
#define MAX_APPLETS 16     /* registry capacity for layout state       */

/* The effective applet table: Applets/applets.c reorders the registry
 * by [panel] order; s_view[i] is what the layout/hit code reads.
 * Filled lazily by napplets() — every layout path funnels through it,
 * so no consumer can see a null entry. */
static const PanelApplet *s_view[MAX_APPLETS];
static bool s_view_filled;

/* Per-applet layout state, indexed like g_panel_applets. */
static bool  s_over[MAX_APPLETS];      /* lives in the popover?        */
static int   s_target[MAX_APPLETS];    /* layout-assigned panel x      */
static double s_cur[MAX_APPLETS];      /* animated x (exp-approach)    */
static bool  s_laid_out;               /* first layout done?          */
static bool  s_shown[MAX_APPLETS];     /* visible on the bar last layout */

/*
 * napplets() — the registry size, clamped to the capacity of the
 * per-applet state arrays above so a larger registry cannot index past
 * them (applets beyond MAX_APPLETS are simply not laid out).
 */

/* Refresh s_view from the [panel] order view (cheap: a pointer copy).
 * Called from panel_resize/panel_update, which every layout pass goes
 * through, so config reloads (SIGHUP) pick the new order up live. */
static void refresh_view(void)
{
    int n = 0;
    panel_applets_ordered(&n);
    if (n > MAX_APPLETS)
        n = MAX_APPLETS;
    for (int i = 0; i < n; i++)
        s_view[i] = panel_applets_view_at(i);
    for (int i = n; i < MAX_APPLETS; i++)
        s_view[i] = nullptr;
    s_view_filled = true;
}

static int napplets(void)
{
    if (!s_view_filled)          /* first call fills the view */
        refresh_view();
    int n = 0;
    panel_applets_ordered(&n);
    return n < MAX_APPLETS ? n : MAX_APPLETS;
}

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
static int    s_hovered_applet = -1;
static int    s_hovered_action = -1;
static int    s_pressed_applet = -1;
static int    s_pressed_action = -1;
static bool   s_status_first[MAX_APPLETS];
static bool   s_status_last[MAX_APPLETS];

/* The on-bar bounding rectangle of each applet's regions — where its
 * hover glow paints.  Refreshed by every region registration. */
static int s_rect_x0[MAX_APPLETS], s_rect_x1[MAX_APPLETS];

/* ------------------------------------------------------------------ */
/* Dirty-rectangle repaints (GalaxyDirty, Common/dirty.c)              */
/* ------------------------------------------------------------------ */

/* The layout widths (want[]) of the last pass: a width change reshapes
 * an applet's painted span, so both its old and new span are damaged. */
static int s_want[MAX_APPLETS];

/* The dirty-rectangle set accumulated by panel_update() — what the
 * next paint() is clipped to.  Degrades to `full` (repaint the whole
 * bar) whenever damage overflows the bounded set, never dropping it. */
static GalaxyDirty s_repaint;

/* panel_update()'s heuristic clock: the time of the previous call.  The
 * main loop calls panel_update() once per second for the clock tick; a
 * call that lands on that cadence repaints only the applets whose
 * content actually changes every second — see panel_update(). */
static unsigned long s_last_update_ms;

/* The geometry and config generation the last full paint rendered at:
 * either changing (panel resize, display hotplug, live settings/theme
 * reapply) invalidates the whole persistent buffer. */
static int s_painted_sw, s_painted_h;
static unsigned s_painted_gen;

/* Set by panel_resize(): the buffer was reallocated, so the next
 * panel_update() must repaint everything whatever the heuristic says. */
static bool s_force_full;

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

int panel_hover_action(void)
{
    if (g_region_window != g_panel_win ||
            s_region_applet != s_hovered_applet)
        return -1;
    return s_hovered_action;
}

double panel_hover_amount(void)
{
    if (g_region_window != g_panel_win || s_region_applet < 0 ||
            s_region_applet >= MAX_APPLETS)
        return 0.0;
    return s_hover[s_region_applet];
}

int panel_pressed_action(void)
{
    if (g_region_window != g_panel_win ||
            s_region_applet != s_pressed_applet ||
            s_pressed_applet < 0 || !s_pressed[s_pressed_applet])
        return -1;
    return s_pressed_action;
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
        if (s_view[i]->segment == seg && want[i] && over[i])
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
    int w = 0, n = 0, prev = -1;
    bool overflowed = false;
    for (int i = 0; i < napplets(); i++) {
        if (s_view[i]->segment != seg || !want[i])
            continue;
        if (over[i]) {
            overflowed = true;
            continue;
        }
        if (n)
            w += applet_status_gap(prev, i);   /* 0 between powerline  */
        w += want[i];
        n++;
        prev = i;
    }
    if (overflowed)
        w += CHEVRON_W + (n ? applet_status_gap(prev, -1) : 0);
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
        const PanelApplet *a = s_view[i];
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
 * layout() — measure every applet, pack the two segments into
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

    /*
     * Shed loop.  Order of last resort: move the innermost applets
     * of the wider side into the popover until the two boxes fit.
     */
    for (;;) {
        int lw = seg_content(SEG_LEFT, want, over);
        int rw = seg_content(SEG_RIGHT, want, over);
        int avail = sw - 2 * PANEL_EDGE - SEG_GAP;
        if (lw + rw <= avail)
            break;                          /* everything fits */

        bool from_left;
        int i = pick_shed(want, over, &from_left);
        if (i < 0)
            break;      /* pathological (tiny screen): nothing left   */
        over[i] = true;                     /* into the popover  */
    }

    /* Side boxes: left grows from the left edge, right from the right. */
    int rw = seg_content(SEG_RIGHT, want, over);

    /* Assign target positions. */
    s_chev_x[0] = s_chev_x[1] = -1;

    int cursor = PANEL_EDGE;                /* left segment           */
    int prev = -1;
    for (int i = 0; i < n; i++) {
        if (A[i].segment != SEG_LEFT || !want[i] || over[i])
            continue;
        if (prev >= 0)
            cursor += applet_status_gap(prev, i);
        s_target[i] = cursor;
        cursor += want[i];
        prev = i;
    }
    if (seg_has_overflow(SEG_LEFT, want, over))
        s_chev_x[0] = cursor;       /* seg_content() reserves a gap before it */

    cursor = sw - PANEL_EDGE - rw;          /* right segment          */
    if (seg_has_overflow(SEG_RIGHT, want, over)) {
        s_chev_x[1] = cursor;
        cursor += CHEVRON_W + applet_status_gap(-1, -1);
    }
    prev = -1;
    for (int i = 0; i < n; i++) {
        if (A[i].segment != SEG_RIGHT || !want[i] || over[i])
            continue;
        if (prev >= 0)
            cursor += applet_status_gap(prev, i);
        s_target[i] = cursor;
        cursor += want[i];
        prev = i;
    }

    /* Commit: remember which applets overflow and seed animation. */
    for (int i = 0; i < n && i < MAX_APPLETS; i++) {
        s_over[i] = over[i];
        s_want[i] = want[i];         /* span shape, for dirty tracking */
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
 * paint() — repaint the bar at the CURRENT (animated) positions into
 * its Cairo double buffer and blit once: the backdrop (solid, or the
 * glass gradient when [panel] alpha is set), every visible applet at
 * its cursor, hover glow / press feedback, and the overflow chevrons.
 * Callers may gdraw_clip_push() a dirty rectangle first — everything
 * outside it keeps the previous frame's pixels.
 */
static void paint(void)
{
    if (!g_panel_win)
        return;
    Window w = g_panel_win;
    int H = panel_height();

    /* The bar's backdrop.  Default ([panel] alpha 0): the classic opaque
     * solid fill — a solid surface prevents content behind the panel
     * showing through, and the bar stays deliberately square and
     * full-bleed: no rounded corners, no side margins — any elevation
     * comes from the compositor's minimal Material shadow, not from the
     * bar's own shape.
     *
     * Glass bar ([panel] alpha > 0): a vertical gradient from a
     * slightly lighter tint of the panel colour at the top to the panel
     * colour itself at the bottom — the subtle sheen a Material app bar
     * has — with BOTH stops at the configured alpha so the compositor's
     * optional frosted-blur backdrop shows through the window.  The
     * buffer is reset first: gdraw_gradient() composites OVER, so
     * without the reset every repaint would stack another translucent
     * background onto the previous frame's and darken toward opaque.
     * The canvas flattens translucent colours on the non-composited
     * path, so a glass bar stays an opaque solid there. */
    int glass = cfg_int("panel.alpha", DEFAULT_CONFIG_PANEL_ALPHA, 0, 100);
    /* the frosted-blur backdrop rides under a translucent bar */
    if (glass > 0)
        compositor_set_glass(w, 0, 0, sw, panel_height());
    else
        compositor_clear_glass(w);
    if (glass > 0) {
        int a8 = glass * 255 / 100;        /* 100% -> 0xff, straight alpha */
        /* the bar's tint FOLLOWS THE UPLOADED SHEET PALETTE: the base
         * is PAL_PANEL — the sheet's panel-surface swatch (#1d1c2e
         * dark / #ffffff light), the exact colour the design sheet's
         * browser window paints — read through the palette role, so
         * the panel background tracks the palette on every refresh
         * (and a followed GTK theme recolors it like everything else).
         * The same role at (default 70% ≈) the unified glass veil
         * level, so the frost reads at one strength shell-wide.
         * LIGHT MODE additionally carries the shell's primary: the
         * tint blends toward PAL_PRIMARY (the Settings Save button's
         * background color), so in light mode the panel visibly
         * carries the primary color; dark mode keeps the unified
         * neutral recipe. */
        GalaxyColor base = theme_color_alpha(PAL_PANEL, a8);
        const char *tmode = cfg_str("theme.mode", "dark");
        if (tmode && strcmp(tmode, "light") == 0) {
            GalaxyColor prim = theme_color(PAL_PRIMARY);
            const double t = 0.18;         /* a tint, not a repaint */
            base.r += (prim.r - base.r) * t;
            base.g += (prim.g - base.g) * t;
            base.b += (prim.b - base.b) * t;
        }
        GalaxyColor lite = {               /* top stop: base lifted ~16%  */
            base.r + (1.0 - base.r) * 0.16,
            base.g + (1.0 - base.g) * 0.16,
            base.b + (1.0 - base.b) * 0.16,
            base.a,
        };
        gdraw_clear(w);
        gdraw_gradient(w, 0, 0, sw, H, lite, base, false);
    } else {
        gdraw_fill(w, theme_color(PAL_PANEL), 0, 0, sw, H);
    }

    /* applets at their animated positions; each draw hook registers
     * its clickable rectangles into the shared hit-region table */
    panel_region_begin(w);
    {
        bool run_open = true;               /* any status applet yet? */
        for (int i = 0; i < napplets(); i++) {
            if (s_over[i]) {
                s_status_first[i] = s_status_last[i] = false;
                continue;                   /* lives in the popover   */
            }
            if (s_view[i]->status_applet) {
                applet_status_run_first(run_open);
                s_status_first[i] = run_open;
                /* the run continues only when the very next visible
                 * applet is also a status applet (registry order ==
                 * on-bar order); the powerline tray bridges this run,
                 * while other modules close it with a flush edge. */
                bool closer = true;
                for (int j = i + 1; j < napplets(); j++) {
                    if (s_over[j] || s_want[j] <= 0)
                        continue;
                    bool tray_joiner = applet_status_powerline() &&
                            s_view[j] && strcmp(s_view[j]->name, "tray") == 0;
                    closer = !(s_view[j] && s_view[j]->status_applet) &&
                             !tray_joiner;
                    break;
                }
                s_status_last[i] = closer;
                applet_status_run_last(closer);
                run_open = false;
            } else {
                s_status_first[i] = s_status_last[i] = false;
                bool tray_joiner = applet_status_powerline() &&
                        strcmp(s_view[i]->name, "tray") == 0 &&
                        s_want[i] > 0;
                run_open = tray_joiner ? false : true;
            }
            int x = (int)(s_cur[i] + 0.5);
            panel_region_applet(i);
            s_view[i]->draw(w, x);
        }
    }

    /* hover glow and press feedback over the applets' rectangles */
    for (int i = 0; i < napplets(); i++) {
        double glow = s_hover[i];
        if (s_pressed[i])
            glow = 1.0;                     /* full while pressed       */
        if (glow <= 0.02 || s_rect_x1[i] <= s_rect_x0[i])
            continue;
        if (applet_status_powerline() && s_view[i]->status_applet) {
            GalaxyColor tint = s_pressed[i]
                ? gcolor(0, 0, 0, (int)(0x50 * glow))
                : gcolor(255, 255, 255, (int)(0x38 * glow));
            applet_status_chevron_overlay(w, (int)(s_cur[i] + 0.5),
                    s_want[i], tint, s_status_first[i], s_status_last[i]);
        } else {
            GalaxyColor tint = s_pressed[i]
                ? gcolor(0, 0, 0, (int)(0x50 * glow))
                : gcolor(255, 255, 255, (int)(0x20 * glow));
            gdraw_round_rect(w, tint, (GalaxyColor){0},
                             s_rect_x0[i], 2, s_rect_x1[i] - s_rect_x0[i],
                             H - 4, 6);
        }
    }

    /* the overflow chevrons (regions carry their segment as action) */
    panel_region_applet(-1);
    if (s_chev_x[0] >= 0)
        draw_chevron(w, s_chev_x[0], false);       /* left: points right */
    if (s_chev_x[1] >= 0)
        draw_chevron(w, s_chev_x[1], true);        /* right: points left */

    gdraw_flush(w);
}

/*
 * span_of() — one applet's painted horizontal span, as (x0, x1):
 * its registered region span (the brackets the draw hooks report,
 * which cover every pixel the applet paints) when a paint has seeded
 * it, otherwise its laid-out position plus width.  Returns false when
 * the applet has no on-bar pixels right now.
 */
static bool span_of(int i, int *x0, int *x1)
{
    if (i < 0 || i >= napplets() || s_over[i])
        return false;
    if (s_rect_x1[i] > s_rect_x0[i]) {
        *x0 = s_rect_x0[i];
        *x1 = s_rect_x1[i];
        return true;
    }
    if (s_want[i] > 0) {
        *x0 = s_target[i];
        *x1 = s_target[i] + s_want[i];
        return true;
    }
    return false;
}

/*
 * span_damage() — mark one applet's span damaged, padded by a couple of
 * pixels for the antialiasing that bleeds past text and chip outlines.
 */
static void span_damage(GalaxyDirty *d, int i)
{
    int x0, x1;
    if (!span_of(i, &x0, &x1))
        return;
    dirty_add(d, x0 - 3, 0, x1 - x0 + 6, panel_height());
}

/*
 * repaint_dirty() — ONE clipped-paint path: clip the canvas to the union
 * of the dirty set's rectangles (gdraw_clip_rects), run the normal
 * paint() — the persistent double buffer keeps every pixel outside the
 * clip exactly as the previous frame painted it — and drop the clip.
 * A `full` set (or the capacity fallback inside dirty_add) repaints
 * the whole bar instead; an empty set repaints nothing.
 */
static void repaint_dirty(const GalaxyDirty *d)
{
    if (!g_panel_win)
        return;
    if (dirty_is_full(d)) {
        paint();
        return;
    }
    int n = dirty_count(d);
    if (n < 1)
        return;
    gdraw_clip_rects(g_panel_win, dirty_rect(d, 0), n);
    paint();
    gdraw_clip_pop(g_panel_win);
}

/*
 * paint_dirty() — repaint only the union of the given applets' (and
 * optionally the pointer's) rectangles, through the same dirty-set
 * machinery panel_update() uses: hover transitions, press feedback and
 * panel_refresh_fps() all land here, so the rest of the bar is never
 * repainted.
 */
static void paint_dirty(int a, int b)
{
    if (!g_panel_win)
        return;
    GalaxyDirty d;
    dirty_reset(&d, false);
    int idx[2] = { a, b };
    for (int k = 0; k < 2; k++)
        span_damage(&d, idx[k]);
    repaint_dirty(&d);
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
 * with [panel] alpha > 0 the bar paints its backdrop translucently
 * (see paint()) and the compositor frosts the backdrop behind it.
 * Otherwise it inherits the parent visual and renders opaque.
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
    refresh_view();
    if (!g_panel_win)
        return;
    backend_surface_configure(g_panel_win, 0, 0, (unsigned)sw,
                      (unsigned)panel_height());
    gdraw_resize(g_panel_win, sw, panel_height());
    tray_panel_update();                 /* the tray host follows suit */
    s_force_full = true;      /* the Cairo buffer was resized: repaint all */
    panel_update();
}

/*
 * content_tick_applet() — does this applet's painted content change on
 * the main loop's once-per-second cadence (clock, sysmon, fps), or
 * through a panel_update() call whose layout is otherwise unchanged?
 * The audio and battery can have a same-width text change —
 * which the layout diff in panel_update() cannot see — pushed by an
 * event that the time heuristic cannot tell apart from the clock
 * tick, so their spans are always included in a tick pass too:
 * repainting a handful of small chips still costs a fraction of the
 * full bar.
 */
static bool content_tick_applet(int i)
{
    const char *n = s_view[i]->name;
    return strcmp(n, "clock") == 0 || strcmp(n, "sysmon") == 0 ||
           strcmp(n, "fps") == 0 ||
           strcmp(n, "audio") == 0 || strcmp(n, "battery") == 0 ||
           strcmp(n, "kbd") == 0 || strcmp(n, "notify") == 0;
}

/*
 * panel_update() — relayout and repaint.  Called whenever anything
 * changes (focus, clock tick, workspace switch, tray icon docking) —
 * the layout is recomputed from scratch, so the bar always reflects
 * the applets' current widths, and open popovers follow the new
 * layout.
 *
 * The repaint is DIRTY-LIMITED: the persistent double buffer keeps
 * every pixel a pass does not touch, so the one paint() below is
 * clipped (gdraw_clip_rects) to the rectangles that actually changed:
 *
 *   - a MOVED or RESHAPED applet damages its old span (snapshotted
 *     before the relayout) and its new one — workspace switch, tray
 *     docking, applets re-homed into the popover;
 *   - the per-second applets' spans are damaged on the clock-tick
 *     call, where only their content changed;
 *   - anything else — the first layout, a config generation change
 *     (fonts / theme / Settings), a bar or screen geometry change, a
 *     resize that reallocated the buffer, or a call that is NOT on the
 *     once-per-second cadence — repaints the whole bar.
 *
 * The tick heuristic (main.c must stay untouched, so the reason is
 * derived from time): the main loop's clock tick calls panel_update()
 * at a steady ~1000 ms cadence, event-driven calls do not.  A call
 * whose gap since the previous one lands in [900, 1600] ms — the
 * second cadence plus the loop's wakeup jitter — is treated as the
 * clock tick; anything faster (event bursts) repaints fully, and an
 * isolated event that slips into the window costs at most one frame
 * of slightly-stale pixels that heals on the next non-cadence call —
 * geometry changes are always caught by the layout diff, and
 * same-width content changes of the event-driven applets are covered
 * by always including their spans in a tick pass (see
 * content_tick_applet()).
 */
void panel_update(void)
{
    refresh_view();
    if (!g_panel_win)
        return;                              /* not created yet */

    unsigned long now = now_ms();
    bool first = !s_laid_out;

    /* Snapshot the painted state BEFORE relayout: the old spans are
     * the pixels a moved applet leaves behind, and the old targets and
     * widths are the layout diff that forces a full repaint.  layout()
     * resets the region-derived spans, so they must be saved first. */
    int old_x0[MAX_APPLETS], old_x1[MAX_APPLETS];
    int old_target[MAX_APPLETS], old_want[MAX_APPLETS];
    bool old_over[MAX_APPLETS];
    int old_chev[2] = { s_chev_x[0], s_chev_x[1] };
    for (int i = 0; i < napplets(); i++) {
        old_x0[i] = s_rect_x0[i];
        old_x1[i] = s_rect_x1[i];
        old_target[i] = s_target[i];
        old_want[i] = s_want[i];
        old_over[i] = s_over[i];
    }

    layout();

    unsigned long gap = s_last_update_ms ? now - s_last_update_ms : 0;
    s_last_update_ms = now;
    bool clock_tick = !first && gap >= 900 && gap <= 1600;

    GalaxyDirty *d = &s_repaint;
    dirty_reset(d, false);

    /* --- accumulate what actually changed -------------------------- */
    if (!clock_tick || first || s_force_full ||
            config_generation() != s_painted_gen ||
            sw != s_painted_sw || panel_height() != s_painted_h)
        dirty_full(d);
    s_force_full = false;

    if (!dirty_is_full(d))
        for (int i = 0; i < napplets(); i++)
            if (content_tick_applet(i))
                span_damage(d, i);

    /* layout diff: moved / reshaped / re-homed applets damage BOTH
     * their old and new spans (the region brackets the last paint
     * registered, else the old target + width) */
    for (int i = 0; i < napplets(); i++) {
        if (s_target[i] == old_target[i] && s_want[i] == old_want[i] &&
                s_over[i] == old_over[i])
            continue;
        int x0, x1;
        if (old_x1[i] > old_x0[i]) {
            x0 = old_x0[i];
            x1 = old_x1[i];
        } else if (old_want[i] > 0 && !old_over[i]) {
            x0 = old_target[i];
            x1 = old_target[i] + old_want[i];
        } else {
            x0 = x1 = 0;                    /* was hidden or off-bar */
        }
        if (x1 > x0)
            dirty_add(d, x0 - 3, 0, x1 - x0 + 6, panel_height());
        span_damage(d, i);                   /* the new span           */
    }
    for (int k = 0; k < 2; k++) {           /* chevrons moved likewise */
        if (s_chev_x[k] == old_chev[k])
            continue;
        if (old_chev[k] >= 0)
            dirty_add(d, old_chev[k] - 3, 0, CHEVRON_W + 6,
                      panel_height());
        if (s_chev_x[k] >= 0)
            dirty_add(d, s_chev_x[k] - 3, 0, CHEVRON_W + 6,
                      panel_height());
    }

    repaint_dirty(d);
    s_painted_sw = sw;
    s_painted_h = panel_height();
    s_painted_gen = config_generation();
    popover_panel_changed();
}

/*
 * panel_expose() — repaint a freshly exposed piece of the bar.  The
 * strip is one row tall, so the exposed region grows to the full
 * width and the paint is clipped to it; the rest of the buffer is
 * still valid.
 */
void panel_expose(int x, int y, int w, int h)
{
    if (!g_panel_win || w < 1 || h < 1)
        return;
    gdraw_clip_push(g_panel_win, x, y, w, h);
    paint();
    gdraw_clip_pop(g_panel_win);
}

/*
 * panel_applet_touch() — the named applet's data changed out of band
 * (UPower pushed a battery percentage, the audio state flipped): when
 * its laid-out span is known, repaint exactly that chip — the data
 * refresh hooks re-measure through the canvas on the next full pass —
 * and leave the rest of the bar alone.  Unknown applet or no span yet:
 * a full pass (the width may have changed either way).
 */
void panel_applet_touch(const char *name)
{
    if (!g_panel_win || !name)
        return;
    for (int i = 0; i < napplets(); i++)
        if (strcmp(s_view[i]->name, name) == 0) {
            if (s_rect_x1[i] > s_rect_x0[i])
                paint_dirty(i, i);
            else
                panel_update();
            return;
        }
    panel_update();
}

void panel_refresh_fps(void)
{
    int fps = compositor_render_fps();
    if (fps == s_displayed_fps)
        return;
    s_displayed_fps = fps;
    for (int i = 0; i < napplets(); i++) {
        if (strcmp(s_view[i]->name, "fps") != 0)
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
        paint();
        popover_tick();
        return;                             /* full paint covers hover */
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
    s_pressed_applet = applet;
    s_pressed_action = action;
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
    int action = target >= 0 ? r->action : -1;

    int previous = -1;
    for (int i = 0; i < napplets(); i++) {
        if (s_hover_target[i] > 0.0)
            previous = i;
        s_hover_target[i] = (i == target) ? 1.0 : 0.0;
    }
    bool action_changed = target >= 0 && target == previous &&
                          action != s_hovered_action;
    s_hovered_applet = target;
    s_hovered_action = target >= 0 ? action : -1;
    if (target != previous) {
        /* seed the new glow instantly visible at ~0.15 so the user
         * sees the hover before the easing warms up */
        if (target >= 0 && s_hover[target] < 0.15)
            s_hover[target] = 0.15;
        if (previous >= 0 && target != previous)
            paint_dirty(previous, target);
        else if (target >= 0)
            paint_dirty(target, -1);
    } else if (action_changed) {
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
    s_hovered_applet = s_hovered_action = -1;
    s_pressed_applet = s_pressed_action = -1;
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
    s_pressed_applet = s_pressed_action = -1;
}