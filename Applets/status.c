/*
 * status.c — shared styling for the right-segment status applets
 * (Applets/).
 *
 * The status modules (system monitor, audio, battery, displays, FPS,
 * keyboard, notifications, clock) normally draw as compact 24 px
 * "module" chips (gdraw_panel_module): a raised surface with a quiet
 * outline and a narrow accent rail on the left.  [panel]
 * status_style = powerline restyles the whole group into the classic
 * powerline bar: every module becomes a full-height chevron segment
 * in its accent color, consecutive segments interlock with no gap,
 * and the content switches to dark ink on the bright fill.  The tray
 * uses its own self-contained chevron container because its real
 * XEmbed child windows cannot be clipped to interlocking chevrons;
 * that container interlocks with adjacent status segments.  The
 * session button breaks the run.
 *
 * Geometry.  width() reports the applet's FLAT width W; the layout
 * packs consecutive status applets with zero gap, so segment B starts
 * exactly at segment A's flat right edge.  Each polygon's head slant
 * (A) and tail notch (B) lie on the SAME line — A's head triangle is
 * precisely the notch cut out of B — so every colour boundary is one
 * chevron, never two.  The FIRST segment of a run opens with a flush
 * vertical left edge (nothing precedes it to interlock with), and the
 * LAST closes with a flush right edge (its head slant would otherwise
 * reach past its slot into the neighbouring module's gap).  The paint
 * loops (Panel/panel.c, Panel/popover.c) compute both flags from the
 * layout before each applet draws.
 */
#include "applets.h"

/* How far each segment's slanted head reaches past its flat right
 * edge (and each tail notch is cut past its flat left edge).  Scaled
 * to look right against the 28..56 px panel heights [panel] height
 * allows. */
int applet_status_chevron_depth(void)
{
    int d = panel_height() / 3;
    if (d < 10)
        d = 10;
    if (d > 16)
        d = 16;
    return d;
}

bool applet_status_powerline(void)
{
    return strcmp(cfg_str("panel.status_style", "module"), "powerline")
        == 0;
}

/*
 * applet_status_pad() — horizontal padding between a segment's visible
 * chevron edge and its content.  The chevron depth is added to the
 * usual 12 px so content clears the inward notch as well as the flat
 * edge; module chips keep their 10 px inset.
 */
int applet_status_pad(void)
{
    return applet_status_powerline()
        ? 12 + applet_status_chevron_depth() : 10;
}

/*
 * applet_status_dark() — the ink for content drawn on a bright
 * powerline fill.  The panel colour itself (Gruvbox dark, and the
 * mixed dark base every follow-theme palette derives) reads as ink on
 * all five bright accents while staying a theme colour rather than a
 * hardcoded black.
 */
GalaxyColor applet_status_dark(void)
{
    return theme_color(PAL_PANEL);
}

/* Draw context: whether the applet about to draw opens / closes its
 * powerline run.  Set by the paint loops from layout knowledge. */
static bool s_run_first = true;
static bool s_run_last = false;

void applet_status_run_first(bool first)
{
    s_run_first = first;
}

void applet_status_run_last(bool last)
{
    s_run_last = last;
}

bool applet_status_is_first(void)
{
    return s_run_first;
}

/*
 * applet_status_chevron() — paint one powerline segment covering the
 * full panel height at <x>, flat width <wd> (the applet's reported
 * width).  <first>/<last> drop the tail notch / head slant when the
 * segment opens / closes its run (the draw context seeds both, so
 * passing true is the normal call).  Returns the flat right edge so
 * callers can anchor content without re-deriving geometry.
 */
int applet_status_chevron(Window w, int x, int wd, PalId accent,
                          bool first, bool last)
{
    first = first && s_run_first;
    last = last && s_run_last;

    applet_status_chevron_overlay(w, x, wd, theme_color(accent), first, last);
    return x + wd;
}

void applet_status_chevron_overlay(Window w, int x, int wd,
                                   GalaxyColor color, bool first, bool last)
{
    int H = panel_height();
    int d = applet_status_chevron_depth();
    if (first && last) {
        gdraw_fill(w, color, x, 0, wd, H);
    } else if (first) {
        GalaxyPoint pts[5] = {
            { x, 0 },
            { x + wd, 0 },
            { x + wd + d, H / 2 },
            { x + wd, H },
            { x, H },
        };
        gdraw_polygon(w, pts, 5, color);
    } else if (last) {
        GalaxyPoint pts[5] = {
            { x, 0 },
            { x + wd, 0 },
            { x + wd, H },
            { x, H },
            { x + d, H / 2 },
        };
        gdraw_polygon(w, pts, 5, color);
    } else {
        GalaxyPoint pts[6] = {
            { x, 0 },
            { x + wd, 0 },
            { x + wd + d, H / 2 },
            { x + wd, H },
            { x, H },
            { x + d, H / 2 },
        };
        gdraw_polygon(w, pts, 6, color);
    }
}

int applet_status_baseline(GFont *font, int y, int height)
{
    return y + (height - gfont_height(font)) / 2 + gfont_ascent(font);
}

/*
 * applet_status_gap() — the packed gap between two consecutive
 * applets inside a segment, from the panel layout's point of view.
 *
 * Zero between two powerline status applets: the layout packs them
 * flat-edge to flat-edge and every boundary is one shared chevron.
 *
 * NEGATIVE (‑chevron depth) between the powerline TRAY and the status
 * applet that FOLLOWS it: the tray is a real X window that cannot
 * paint past its own right edge, so its self-contained chevron head
 * ends flush AT the window edge — the following status segment must
 * start depth px INSIDE the tray window for the same one-shared-
 * chevron interlock (the segment's tail notch is exactly the tray's
 * head slant; the tray window, stacked above the panel, covers it).
 * Without the overlap the boundary showed a depth-wide wedge of bare
 * panel background at EVERY row — the "powerline is not aligned"
 * report.  <a> is the tray, <b> the status applet after it.
 *
 * The status applet BEFORE the tray keeps gap 0: its head slant
 * paints depth px past its flat edge on the panel window, which shows
 * through the transparent notch cut in the tray window's left side —
 * one shared chevron again, no overlap needed there.
 *
 * <a> and <b> are registry indices; either may be -1 (a boundary), in
 * which case the normal 8 px gap applies.
 */
int applet_status_gap(int a, int b)
{
    if (!applet_status_powerline() || a < 0 || b < 0)
        return 8;
    bool a_tray = strcmp(g_panel_applets[a].name, "tray") == 0;
    bool a_joiner = g_panel_applets[a].status_applet || a_tray;
    bool b_joiner = g_panel_applets[b].status_applet ||
                    strcmp(g_panel_applets[b].name, "tray") == 0;
    if (a_tray && g_panel_applets[b].status_applet)
        return -applet_status_chevron_depth();   /* overlap: the tray's
                                                 * head fills the next
                                                 * segment's notch */
    return a_joiner && b_joiner ? 0 : 8;
}
