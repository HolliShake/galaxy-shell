/*
 * pills.c — the workspace pills applet (Applets/).
 *
 * One pill per workspace (GALAXY_WS_COUNT of them).  The pill of the
 * workspace you are on is wide and carries the workspace name; the
 * others are compact circles showing just their number.  Clicking a
 * pill switches to that workspace (with the usual workspace OSD).
 */
#include "applets.h"

/* Hit rectangle of every pill, in panel-local x coordinates.  Refreshed
 * by every draw so clicks always match what is on screen. */
static int s_pill_x[GALAXY_WS_COUNT];
static int s_pill_w[GALAXY_WS_COUNT];

/* Which pill the most recent hit() matched (-1 = none).  hit() records
 * it here so click() knows which workspace to switch to. */
static int s_hit_ws = -1;

/*
 * applet_pills_draw() — paint one pill per workspace, left to right
 * starting at the incoming cursor <x>.
 *
 * The active pill: rounded rectangle with the workspace name centered
 * in it.  Inactive pills: small rounded squares with just the number.
 * The loop stores each pill's hit rectangle and advances the cursor by
 * pill width + 8 px gap.  Returns the cursor after the last pill
 * (including its trailing gap — the same convention the original
 * monolithic panel used).
 */
int applet_pills_draw(Window w, int x)
{
    int H = GALAXY_PANEL_H;                  /* panel height, for centering */

    for (int i = 0; i < GALAXY_WS_COUNT; i++) {
        bool active = (i == ws_current);     /* is this the visible workspace? */
        XftFont *f = font_get(FONT_PANEL_BOLD);

        /* active pills are sized to their label; inactive stay compact */
        int pw = active ? 16 + text_width(f, ws_names[i]) : 24;
        int ph = 20;                         /* pill height */
        int py = (H - ph) / 2;               /* vertically centered */

        if (active) {
            /* primaryContainer pill, primary outline, onPrimary label */
            win_rounded(w, pal_alpha(PAL_PRIMARY_CONTAINER, 0xd0), pal(PAL_CYAN),
                        x, py, pw, ph, 9);
            draw_text(w, f, x + pw / 2 - text_width(f, ws_names[i]) / 2,
                      py + ph / 2 + 4, ws_names[i], pal(PAL_ON_PRIMARY));
        } else {
            /* dim surface pill with the number (1-based) centered */
            win_rounded(w, pal_alpha(PAL_BG, 0x80), pal(PAL_FRAME),
                        x, py, pw, ph, 9);
            char num[2] = { (char)('1' + i), 0 };
            draw_text(w, f, x + pw / 2 - text_width(f, num) / 2,
                      py + ph / 2 + 4, num, pal(PAL_TEXT_DIM));
        }

        /* record the hit rectangle and advance to the next pill */
        s_pill_x[i] = x;
        s_pill_w[i] = pw;
        x += pw + 8;                         /* 8 px gap between pills */
    }
    return x;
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
        if (px >= s_pill_x[i] && px <= s_pill_x[i] + s_pill_w[i]) {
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
