/*
 * pills.c — the workspace pills applet (Applets/).
 *
 * One pill per workspace (ws_count of them).  The pill of the
 * workspace you are on is wide and carries the workspace name; the
 * others are compact rounded-square chips showing just their number. Clicking a
 * pill switches to that workspace (with the usual workspace OSD).
 *
 * The ACTIVE pill FOLLOWS THE SHEET PALETTE: a filled chip of
 * PAL_PRIMARY (the design sheet's blue swatch — #61a5fa dark /
 * #3b82f6 light, re-sampled from the uploaded reference image) with
 * PAL_ON_PRIMARY text, the sheet's own blue selection chip.  The old
 * PRIMARY_CONTAINER fill was an invented navy-blue mix that appears
 * nowhere on the sheet; the active workspace now visibly carries the
 * palette's primary accent (and matches the overflow chevron, the
 * other solid selected-state chip on the bar).
 *
 * The workspace indicator is ALWAYS pills — the powerline restyling
 * option was removed (the chevron look stays available for the RIGHT
 * segment's status modules via [panel] status_style, where it belongs).
 *
 * Spacing: the gap between two pills is PILL_GAP, and PILL_GAP equals
 * the layout engine's inter-applet gap (the 8 px applet_status_gap()
 * default that separates the logo from this group), so the whole left
 * segment reads as one evenly spaced rhythm — no tighter inner gap.
 * The pill height (28 px) and the 4-px-multiple spacing sit on the
 * shell's 4 px baseline grid (UI/UX spacing principle).
 */
#include "applets.h"

/* The gap between consecutive pills.  Must equal the panel layout's
 * inter-applet gap (applet_status_gap()'s non-powerline default, 8 px
 * in Panel/panel.c) so logo→pills and pill→pill spacing are equal. */
#define PILL_GAP 8

/*
 * pill_widths() — measure every pill and return the group's total
 * width.  Shared by the width hook and draw() so measurement and
 * painting can never disagree.  Measured through Pango
 * (gfont_text_width) so the two-segment layout engine keeps working
 * on the Cairo canvas.
 *
 * The active pill fits its label, the others stay square chips;
 * PILL_GAP between them, no trailing gap.
 */
static int pill_widths(int pw[])
{
    GFont *f = gfont_get(FONT_PANEL_BOLD);
    int total = 0;

    for (int i = 0; i < ws_count; i++) {
        pw[i] = (i == ws_current) ? 20 + gfont_text_width(f, ws_names[i])
                                  : 28;
        if (pw[i] < 28)
            pw[i] = 28;
        total += pw[i] + PILL_GAP;
    }
    total -= PILL_GAP;                         /* no trailing gap   */
    return total;
}

int applet_pills_width(void)
{
    int pw[GALAXY_WS_MAX];
    return pill_widths(pw);
}

/*
 * pill_baseline() — the text baseline that optically centres a font
 * inside a pill of height <ph>: derived from the font's OWN metrics
 * (half-leading, the CSS/Apple-HIG convention Material 3 also uses:
 * equal space above the ascent and below the descent) instead of the
 * old hand-tuned "+4" magic number that only held for one font size.
 */
static int pill_baseline(GFont *f, int ph)
{
    int fh = gfont_height(f);
    int asc = gfont_ascent(f);
    return (ph - fh) / 2 + asc;
}

/*
 * applet_pills_draw() — paint one pill per workspace, left to right
 * starting at the incoming cursor <x>.
 *
 * The active pill is a filled selection chip of PAL_PRIMARY with its
 * label in PAL_ON_PRIMARY (the sheet's blue); inactive pills are
 * outlined number chips.  Every pill registers its own hit rectangle
 * with action = the workspace index, so click() reads the matched pill
 * back through panel_hit_action().
 */
int applet_pills_draw(Window w, int x)
{
    int pw[GALAXY_WS_MAX];
    (void)pill_widths(pw);                   /* widths match the measure */

    int H = panel_height();                  /* panel height, for centering */

    for (int i = 0; i < ws_count; i++) {
        bool active = (i == ws_current);     /* the visible workspace?  */
        GFont *f = gfont_get(FONT_PANEL_BOLD);

        int ph = 28;
        int width = pw[i];
        int py = (H - ph) / 2;               /* vertically centered */
        int radius = ph / 4;
        int base = pill_baseline(f, ph);      /* metrics-centered text */

        if (active) {
            /* the sheet's blue selection chip: the palette's primary
             * fill, on-primary text — the active workspace carries the
             * uploaded palette's primary accent */
            gdraw_round_rect(w, theme_color(PAL_PRIMARY),
                             (GalaxyColor){0}, x, py, width, ph, radius);
        } else {
            gdraw_stroke_round_rect(w, theme_color_alpha(PAL_FRAME, 0x90),
                                     x, py, width, ph, radius, 1);
        }

        if (active) {
            gdraw_text(w, f, x + width / 2 - gfont_text_width(f, ws_names[i]) / 2,
                       py + base, ws_names[i],
                       theme_color(PAL_ON_PRIMARY));
        } else {
            char num[2] = { (char)('1' + i), 0 };
            gdraw_text(w, f, x + width / 2 - gfont_text_width(f, num) / 2,
                       py + base, num, theme_color(PAL_TEXT_DIM));
        }

        /* register the pill's hit rectangle (action = workspace) and
         * advance to the next one */
        panel_region_add(x, width, i);
        x += width + PILL_GAP;               /* the shared left-segment gap */
    }
    return x - PILL_GAP;                     /* no trailing gap */
}

/*
 * applet_pills_click() — switch to the workspace whose pill was hit.
 * wm_switch_ws() replays the whole switch (hide/show frames, focus, OSD).
 */
void applet_pills_click(void)
{
    int ws = panel_hit_action();
    if (ws >= 0 && ws < ws_count)
        wm_switch_ws(ws, true);               /* true = show the OSD pill */
}
