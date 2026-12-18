/*
 * pills.c — the workspace pills applet (Applets/).
 *
 * One pill per workspace (ws_count of them).  The pill of the
 * workspace you are on is wide and carries the workspace name; the
 * others are compact rounded-square chips showing just their number. Clicking a
 * pill switches to that workspace (with the usual workspace OSD).
 *
 * [panel] ws_style = "powerline" swaps the whole group for the
 * classic powerline bar: chevron segments fanning out to the right,
 * the active one solid accent with its name, the rest quiet frame
 * chips — same hit rectangles, same click behaviour.
 */
#include "applets.h"

/* Chevron depth: how far each segment's slanted tail reaches left and
 * its head reaches right.  Half the pill height reads best. */
#define CHEVRON 12

/*
 * pill_widths() — measure every pill and return the group's total
 * width.  Shared by the width hook and draw() so measurement and
 * painting can never disagree.  Measured through Pango
 * (gfont_text_width) so the three-segment layout engine keeps working
 * on the Cairo canvas.
 *
 * Pill mode: the active pill fits its label, the others stay square,
 * 6 px gaps between them.  Powerline mode: every segment carries its
 * full label (name or number) and the chevron notch is the separator,
 * so there are no gaps — each segment's advance is its flat width
 * plus one chevron, and consecutive segments interlock.
 */
static int pill_widths(int pw[])
{
    GFont *f = gfont_get(FONT_PANEL_BOLD);
    bool powerline = strcmp(cfg_str("panel.ws_style", "pill"), "powerline") == 0;
    int total = 0;

    for (int i = 0; i < ws_count; i++) {
        if (powerline) {
            int inner = 12 + gfont_text_width(f, ws_names[i]);
            if (inner < 34)                        /* number-only floor */
                inner = 34;
            pw[i] = inner + 2 * CHEVRON;           /* tail notch + head */
            total += pw[i];
        } else {
            pw[i] = (i == ws_current) ? 20 + gfont_text_width(f, ws_names[i])
                                      : 28;
            if (pw[i] < 28)
                pw[i] = 28;
            total += pw[i] + 6;
        }
    }
    if (!powerline)
        total -= 6;                                /* no trailing gap   */
    return total;
}

int applet_pills_width(void)
{
    int pw[GALAXY_WS_MAX];
    return pill_widths(pw);
}

/*
 * draw_powerline() — the chevron bar.  Each segment is a hexagon:
 * left tip, slanted up to the top edge, flat across, slanted head
 * down to the right tip, and back.  Segment i advances by
 * (flat + CHEVRON) but the next segment's left tip starts at the
 * previous flat edge, so neighbours interlock by one chevron and
 * every colour boundary draws as a single chevron — the classic
 * powerline look.  Active = solid primary container with the name;
 * inactive = quiet frame fill.  The first segment has a flush left
 * edge (no tail notch) so the group starts cleanly at its box.
 */
static int draw_powerline(Window w, int x, const int pw[])
{
    int H = panel_height();
    int ph = H - 12;                               /* breathing room   */
    if (ph < 16)
        ph = 16;
    int py = (H - ph) / 2;
    GFont *f = gfont_get(FONT_PANEL_BOLD);
    int hover_action = panel_hover_action();
    double hover = panel_hover_amount();
    int pressed_action = panel_pressed_action();

    for (int i = 0; i < ws_count; i++) {
        bool active = (i == ws_current);
        int flat = pw[i] - 2 * CHEVRON;            /* label area width */
        /* the usable label strip sits between the tail notch and the
         * head slant: [x + CHEVRON, x + CHEVRON + flat] */
        int label_x = x + CHEVRON;
        int label_w = flat;

        GalaxyColor fill = active
            ? theme_color(PAL_PRIMARY_CONTAINER)
            : theme_color_alpha(PAL_FRAME, 0x60);

        GalaxyPoint pts[6];
        int npts;
        if (i == 0) {
            /* flush left edge, head only */
            GalaxyPoint first_pts[5] = {
                { x, py },
                { x + CHEVRON + flat, py },
                { x + pw[i], py + ph / 2 },
                { x + CHEVRON + flat, py + ph },
                { x, py + ph },
            };
            memcpy(pts, first_pts, sizeof first_pts);
            npts = 5;
        } else {
            GalaxyPoint segment_pts[6] = {
                { x, py + ph / 2 },                /* tail tip (notch) */
                { x + CHEVRON, py },
                { x + CHEVRON + flat, py },
                { x + pw[i], py + ph / 2 },        /* head tip          */
                { x + CHEVRON + flat, py + ph },
                { x + CHEVRON, py + ph },
            };
            memcpy(pts, segment_pts, sizeof segment_pts);
            npts = 6;
        }
        gdraw_polygon(w, pts, npts, fill);
        if (hover_action == i && hover > 0.01)
            gdraw_polygon(w, pts, npts,
                          gcolor(255, 255, 255, (int)(0x48 * hover)));
        if (pressed_action == i)
            gdraw_polygon(w, pts, npts, gcolor(0, 0, 0, 0x50));

        const char *label = ws_names[i];
        gdraw_text(w, f, label_x + (label_w - gfont_text_width(f, label)) / 2,
                   applet_status_baseline(f, py, ph), label,
                   active ? theme_color(PAL_ON_PRIMARY)
                          : theme_color(PAL_TEXT_DIM));

        /* hit rectangle: the visible body (skip half the interlocked
         * chevron on each side so overlaps hit the later segment) */
        panel_region_add(x + CHEVRON / 2, pw[i] - CHEVRON, i);
        x += pw[i];
    }
    return x;
}

/*
 * applet_pills_draw() — paint one pill per workspace, left to right
 * starting at the incoming cursor <x>.
 *
 * The active pill is a filled Material selection chip with its label;
 * inactive pills are outlined number chips.  Every pill registers its
 * own hit rectangle with action = the workspace index, so click()
 * reads the matched pill back through panel_hit_action().
 */
int applet_pills_draw(Window w, int x)
{
    int pw[GALAXY_WS_MAX];
    (void)pill_widths(pw);                   /* widths match the measure */

    if (strcmp(cfg_str("panel.ws_style", "pill"), "powerline") == 0)
        return draw_powerline(w, x, pw);

    int H = panel_height();                  /* panel height, for centering */

    for (int i = 0; i < ws_count; i++) {
        bool active = (i == ws_current);     /* the visible workspace?  */
        GFont *f = gfont_get(FONT_PANEL_BOLD);

        int ph = 28;
        int width = pw[i];
        int py = (H - ph) / 2;               /* vertically centered */
        int radius = ph / 4;

        if (active) {
            gdraw_round_rect(w, theme_color(PAL_PRIMARY_CONTAINER),
                             (GalaxyColor){0}, x, py, width, ph, radius);
        } else {
            gdraw_stroke_round_rect(w, theme_color_alpha(PAL_FRAME, 0x90),
                                     x, py, width, ph, radius, 1);
        }

        if (active) {
            gdraw_text(w, f, x + width / 2 - gfont_text_width(f, ws_names[i]) / 2,
                       py + ph / 2 + 4, ws_names[i],
                       theme_color(PAL_ON_PRIMARY));
        } else {
            char num[2] = { (char)('1' + i), 0 };
            gdraw_text(w, f, x + width / 2 - gfont_text_width(f, num) / 2,
                       py + ph / 2 + 4, num, theme_color(PAL_TEXT_DIM));
        }

        /* register the pill's hit rectangle (action = workspace) and
         * advance to the next one */
        panel_region_add(x, width, i);
        x += width + 6;                      /* 6 px chip gap */
    }
    return x - 6;                            /* no trailing gap */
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
