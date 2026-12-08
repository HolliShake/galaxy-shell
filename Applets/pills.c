/*
 * pills.c — the workspace pills applet (Applets/).
 *
 * One pill per workspace (GALAXY_WS_COUNT of them).  The pill of the
 * workspace you are on is wide and carries the workspace name; the
 * others are compact rounded-square chips showing just their number. Clicking a
 * pill switches to that workspace (with the usual workspace OSD).
 */
#include "applets.h"
#include "galaxy/cairo_draw.h"

/* Hit rectangle of every pill, in window-local x coordinates.  Refreshed
 * by every draw so clicks always match what is on screen. */
static int s_pill_x[GALAXY_WS_COUNT];
static int s_pill_w[GALAXY_WS_COUNT];

/* Which pill the most recent hit() matched (-1 = none).  hit() records
 * it here so click() knows which workspace to switch to. */
static int s_hit_ws = -1;

/*
 * pill_widths() — measure every pill (the active one fits its label,
 * inactive ones stay square) and return the group's total width
 * including the 6 px gaps between pills.  Shared by the width hook and
 * draw() so measurement and painting can never disagree.
 */
static int pill_widths(int pw[])
{
    XftFont *f = font_get(FONT_PANEL_BOLD);
    int total = 0;
    for (int i = 0; i < GALAXY_WS_COUNT; i++) {
        pw[i] = (i == ws_current) ? 20 + text_width(f, ws_names[i]) : 28;
        if (pw[i] < 28)
            pw[i] = 28;
        total += pw[i];
    }
    return total + 6 * (GALAXY_WS_COUNT - 1);
}

int applet_pills_width(void)
{
    int pw[GALAXY_WS_COUNT];
    return pill_widths(pw);
}

/*
 * applet_pills_draw() — paint one pill per workspace, left to right
 * starting at the incoming cursor <x>.
 *
 * The active pill is a filled Material selection chip with its label;
 * inactive pills are outlined number chips.  The loop stores each
 * pill's hit rectangle and advances the cursor by pill width + 6 px
 * gap; the returned cursor has no trailing gap.
 */
int applet_pills_draw(Window w, int x)
{
    int H = panel_height();                  /* panel height, for centering */
    int pw[GALAXY_WS_COUNT];
    (void)pill_widths(pw);                   /* widths match the measure */

    for (int i = 0; i < GALAXY_WS_COUNT; i++) {
        bool active = (i == ws_current);     /* the visible workspace?  */
        XftFont *f = font_get(FONT_PANEL_BOLD);

        int ph = 28;
        int width = pw[i];
        int py = (H - ph) / 2;               /* vertically centered */
        int radius = ph / 4;

        GalaxyCairo canvas;
        if (galaxy_cairo_begin(&canvas, w)) {
            if (active) {
                galaxy_cairo_fill_rounded(canvas.context,
                                          pal(PAL_PRIMARY_CONTAINER),
                                          x, py, width, ph, radius);
            } else {
                galaxy_cairo_stroke_rounded(
                    canvas.context, pal_alpha(PAL_FRAME, 0x90),
                    x, py, width, ph, radius, 1);
            }
            galaxy_cairo_end(&canvas);
        }

        if (active) {
            draw_text(w, f, x + width / 2 - text_width(f, ws_names[i]) / 2,
                      py + ph / 2 + 4, ws_names[i], pal(PAL_ON_PRIMARY));
        } else {
            char num[2] = { (char)('1' + i), 0 };
            draw_text(w, f, x + width / 2 - text_width(f, num) / 2,
                      py + ph / 2 + 4, num, pal(PAL_TEXT_DIM));
        }

        /* record the hit rectangle and advance to the next pill */
        s_pill_x[i] = x;
        s_pill_w[i] = width;
        x += width + 6;                      /* 6 px chip gap */
    }
    return x - 6;                            /* no trailing gap */
}

/*
 * applet_pills_hit() — did the click land on one of the pills?
 *
 * Scans the pills left to right and remembers which one matched in
 * s_hit_ws so the click hook can act on it.
 */
bool applet_pills_hit(int px)
{
    s_hit_ws = -1;                           /* reset before scanning */
    for (int i = 0; i < GALAXY_WS_COUNT; i++) {
        if (px >= s_pill_x[i] && px < s_pill_x[i] + s_pill_w[i]) {
            s_hit_ws = i;                    /* remember the pill */
            return true;
        }
    }
    return false;
}

/*
 * applet_pills_click() — switch to the workspace whose pill was hit.
 * wm_switch_ws() replays the whole switch (hide/show frames, focus, OSD).
 */
void applet_pills_click(void)
{
    if (s_hit_ws >= 0)
        wm_switch_ws(s_hit_ws, true);        /* true = show the OSD pill */
}
