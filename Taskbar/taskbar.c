/*
 * taskbar.c — the XFCE-style dock (Taskbar/): a full-width glass strip
 * along the bottom of the screen with one button per window of the
 * current workspace.
 *
 * Each button shows the app's _NET_WM_ICON (with a hue-rotated letter
 * tile fallback), a clipped title, and a Material state indicator: the
 * focused window's button is primaryContainer with a full-width
 * primary underline, plain running windows get a short underline, and
 * minimized windows are dimmed.  Clicking a button focuses the window,
 * or minimizes/restores it (with the compositor's Compiz-style genie
 * warp — see compositor.c) when it is already focused / minimized.
 *
 * The bar is a repaint-the-whole-thing surface like the panel: it is
 * small, and partial redraws would cost more than they save.
 */
#include "galaxy/galaxy.h"
#include <ctype.h>     /* toupper for the letter-tile fallback */

/* Button layout constants (px). */
#define TB_PAD       24                   /* bar margin left/right      */
#define TB_GAP       8                    /* gap between buttons        */
#define TB_BTN_MAX   210                   /* widest a button may be     */
#define TB_BTN_MIN   56                   /* narrowest before clipping  */
#define TB_IND_H     3                    /* indicator underline height */

/*
 * btn — the hit rectangles of the buttons currently on screen, in bar
 * coordinates, refreshed by every taskbar_update() so clicks always
 * match what is visible.  Entry i belongs to s_btn_c[i]'s window.
 */
#define TB_MAX 128
static struct {
    Client *c;                            /* the client it represents   */
    int     x, w;                         /* bar-local hit rect         */
} s_btn[TB_MAX];
static int s_btn_n = 0;                   /* buttons in use             */

static Window tb_win = None;              /* the bar window             */

/*
 * taskbar_height() — the configured bar height (galaxy.conf
 * [taskbar] height, clamped into a sane range).
 */
int taskbar_height(void)
{
    static int h = -1;
    if (h < 0)
        h = cfg_int("taskbar.height", 56, 40, 96);
    return h;
}

/*
 * taskbar_window() — the bar's window (None before taskbar_init).
 */
Window taskbar_window(void)
{
    return tb_win;
}

/*
 * taskbar_init() — create and map the bar.
 *
 * Same recipe as the top panel: an override-redirect strip we paint
 * entirely ourselves — ARGB glass when the compositor runs, parent
 * visual otherwise — parked at the bottom of the screen.
 */
void taskbar_init(void)
{
    int H = taskbar_height();
    XSetWindowAttributes attrs;
    attrs.override_redirect = True;          /* unmanaged strip           */
    attrs.event_mask = ExposureMask | ButtonPressMask;
    attrs.background_pixmap = None;          /* we paint every pixel      */
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    if (g_composite && g_have_argb) {
        tb_win = XCreateWindow(dpy, root, 0, sh - H, (unsigned)sw, (unsigned)H, 0,
                               32, InputOutput, g_argb_visual,
                               CWEventMask | CWBackPixmap | CWOverrideRedirect |
                               CWColormap | CWBorderPixel, &attrs);
    } else {
        tb_win = XCreateWindow(dpy, root, 0, sh - H, (unsigned)sw, (unsigned)H, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWEventMask | CWBackPixmap | CWOverrideRedirect,
                               &attrs);
    }
    XMapWindow(dpy, tb_win);
    taskbar_update();                        /* first full paint */
}

/*
 * load_client_icon() — read the client's _NET_WM_ICON property once
 * and cache it as an XRender picture.
 *
 * The property is a concatenation of [width, height, ARGB pixels...]
 * icons, typically largest first; the one closest to 32 px (the button
 * icon size) is chosen, converted to premultiplied BGRA and uploaded
 * through the shared icon uploader.  A missing property leaves the
 * letter-tile fallback in place.
 */
static void load_client_icon(Client *c)
{
    if (c->icon_loaded)
        return;                              /* read at most once */
    c->icon_loaded = true;

    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(dpy, c->win, a_net_wm_icon, 0, 1UL << 18, False,
                           XA_CARDINAL, &type, &fmt, &nitems, &bytes,
                           &data) != Success || !data)
        return;                              /* no icon: fallback tile */

    unsigned long *d = (unsigned long *)data;
    unsigned long pos = 0;
    int best_w = 0, best_h = 0, best_off = 0;
    while (pos + 2 < nitems) {               /* walk every icon in the list */
        int w = (int)d[pos], h = (int)d[pos + 1];
        if (w <= 0 || h <= 0 || w > 512 || h > 512)
            break;                           /* malformed: stop */
        if (pos + 2 + (unsigned long)(w * h) > nitems)
            break;                           /* truncated: stop */
        if (!best_w || abs(w - 32) < abs(best_w - 32)) {
            best_w = w; best_h = h; best_off = (int)(pos + 2);
        }
        pos += 2 + (unsigned long)(w * h);
    }
    if (best_w) {                            /* convert ARGB → BGRA */
        uint8_t *bgra = xmalloc((size_t)best_w * best_h * 4);
        for (int i = 0; i < best_w * best_h; i++) {
            unsigned long px = d[best_off + i];
            uint8_t a = (uint8_t)(px >> 24);
            /* the spec's pixels are straight alpha; pictures are
             * premultiplied — scale the channels on the way in.  The
             * ZPixmap byte order is [B, G, R, A] on LSB-first. */
            bgra[i * 4 + 0] = (uint8_t)((px & 0xff) * a / 255);
            bgra[i * 4 + 1] = (uint8_t)(((px >> 8) & 0xff) * a / 255);
            bgra[i * 4 + 2] = (uint8_t)(((px >> 16) & 0xff) * a / 255);
            bgra[i * 4 + 3] = a;
        }
        c->icon_pic = icon_upload_argb(bgra, best_w, best_h);
        c->icon_w = best_w;
        c->icon_h = best_h;
    }
    XFree(data);
}

/*
 * taskbar_icon_free() — drop the cached icon picture (called when the
 * client unmanages or a fresh _NET_WM_ICON arrives).
 */
void taskbar_icon_free(Client *c)
{
    if (c->icon_pic)
        XRenderFreePicture(dpy, c->icon_pic);
    c->icon_pic = None;
    c->icon_loaded = false;                  /* may re-read later */
}

/*
 * draw_button() — paint one button at <bx> in the bar.
 *
 * Layers: the Material pill (primaryContainer when focused,
 * surfaceContainerHigh glass otherwise, dimmer when minimized), the
 * icon (themed _NET_WM_ICON picture, or a hue-rotated letter tile),
 * the clipped title, and the state underline at the bottom edge.
 * <bw> is the computed width; the hit table is filled by the caller.
 */
static void draw_button(Window w, Client *c, int bx, int bw, int index)
{
    int H = taskbar_height();
    int bh = H - 16;                         /* button height */
    int by = 8;                              /* button y in bar coords */
    bool focused = (c == g_focused && !c->minimized);

    load_client_icon(c);                    /* no-op once cached */

    /* the pill */
    if (focused) {
        win_rounded(w, pal_alpha(PAL_PRIMARY_CONTAINER, 0xd8), pal(PAL_CYAN),
                    bx, by, bw, bh, 14);
    } else if (c->minimized) {
        win_rounded(w, pal_alpha(PAL_BG, 0x60), pal_alpha(PAL_FRAME, 0x80),
                    bx, by, bw, bh, 14);
    } else {
        win_rounded(w, pal_alpha(PAL_FRAME_BG, 0xa8), pal(PAL_FRAME),
                    bx, by, bw, bh, 14);
    }

    /* the icon: 24 px, themed picture or letter tile */
    int isz = 24;
    int ix = bx + 10;
    int iy = by + (bh - isz) / 2;
    if (c->icon_pic) {
        XRenderComposite(dpy, PictOpOver, c->icon_pic, None, win_pic(w),
                         0, 0, 0, 0, ix, iy, (unsigned)isz, (unsigned)isz);
    } else {
        win_rounded(w, hsl_color(fmod(index * 137.508, 360.0), 0.72, 0.58, 255),
                    rc8(0, 0, 0, 0x30), ix, iy, isz, isz, 8);
        char tile[8];
        const char *p = c->name;             /* first visible character */
        while (*p && *p == ' ')
            p++;
        tile[0] = (char)toupper((unsigned char)(*p ? *p : '?'));
        tile[1] = 0;
        XftFont *tf = font_get(FONT_LAUNCH_BOLD);
        draw_text(w, tf, ix + isz / 2 - text_width(tf, tile) / 2,
                  iy + isz / 2 + 5, tile, rc8(0xff, 0xff, 0xff, 0xff));
    }

    /* the title, clipped to what is left of the pill */
    int tx = ix + isz + 8;
    int tw = bw - (tx - bx) - 8;
    if (tw > 16) {
        char buf[96];
        size_t n = strlen(c->name);
        if (n >= sizeof buf) n = sizeof buf - 1;
        memcpy(buf, c->name, n);
        buf[n] = '\0';
        XftFont *f = font_get(FONT_PANEL);
        while (n > 1 && text_width(f, buf) > tw)
            buf[--n] = '\0';                 /* chop until it fits */
        draw_text(w, f, tx, by + bh / 2 + 4, buf,
                  c->minimized ? pal_alpha(PAL_TEXT_DIM, 0xb0)
                               : (focused ? pal(PAL_ON_PRIMARY)
                                          : pal(PAL_TEXT_DIM)));
    }

    /* the state underline along the pill's bottom edge */
    int uy = by + bh - 4 - TB_IND_H / 2;
    if (focused) {                           /* active: full width */
        win_rounded(w, pal(PAL_CYAN), rc8(0, 0, 0, 0),
                    bx + 10, uy, bw - 20, TB_IND_H, 2);
    } else if (!c->minimized) {              /* running: short mark */
        win_rounded(w, pal_alpha(PAL_CYAN, 0xa0), rc8(0, 0, 0, 0),
                    bx + 10, uy, 24, TB_IND_H, 2);
    } else {                                 /* minimized: dim dot */
        win_diamond(w, bx + 14, uy + 1, 2, pal(PAL_FRAME));
    }
}

/*
 * taskbar_update() — repaint the whole bar.
 *
 * Glass background first (frosted: the compositor blurs the backdrop
 * behind the strip before painting it), then the window list — every
 * non-dock client of the current workspace in MRU order — laid out as
 * a centered row of equal-width buttons that shrink to fit.  The hit
 * table is rebuilt from scratch each time.
 */
void taskbar_update(void)
{
    if (!tb_win)
        return;
    Window w = tb_win;
    int H = taskbar_height();

    /* the frosted glass background */
    win_fill(w, pal_alpha(PAL_PANEL, 0xd8), 0, 0, sw, H);
    win_grad(w, 0, 0, sw, 2, pal(PAL_VIOLET), pal(PAL_CYAN), true);
    win_fill(w, pal_alpha(PAL_TEXT, 0x14), 0, H - 1, sw, 1);

    /* the window list of the current workspace, MRU order */
    Client *list[TB_MAX];
    int n = 0;
    for (Client *c = g_clients; c && n < TB_MAX; c = c->next)
        if (c->ws == ws_current && !c->dock)
            list[n++] = c;
    if (!n) {
        s_btn_n = 0;
        return;                              /* empty bar */
    }

    /* equal-width buttons that shrink to fit the screen */
    int bw = (sw - 2 * TB_PAD - (n - 1) * TB_GAP) / n;
    if (bw > TB_BTN_MAX) bw = TB_BTN_MAX;
    if (bw < TB_BTN_MIN) bw = TB_BTN_MIN;
    int total = n * bw + (n - 1) * TB_GAP;
    int x = (sw - total) / 2;

    s_btn_n = n;
    for (int i = 0; i < n; i++) {
        draw_button(w, list[i], x, bw, i);
        s_btn[i].c = list[i];
        s_btn[i].x = x;
        s_btn[i].w = bw;
        x += bw + TB_GAP;
    }
}

/*
 * taskbar_click() — a button press on the bar.
 *
 * XFCE taskbar semantics per button: a minimized window is restored
 * (genie warp out), the focused window is minimized (genie warp into
 * the button), and any other window is focused.
 */
void taskbar_click(XButtonEvent *ev)
{
    if (ev->button != 1)
        return;                              /* left button only */
    int x = ev->x;                           /* bar-local coordinate */
    for (int i = 0; i < s_btn_n; i++) {
        if (x >= s_btn[i].x && x <= s_btn[i].x + s_btn[i].w) {
            Client *c = s_btn[i].c;
            if (c->minimized)
                wm_restore(c);              /* pull it back out */
            else if (c == g_focused)
                wm_minimize(c);              /* funnel it in */
            else
                wm_focus(c);                 /* just focus it */
            return;
        }
    }
}

/*
 * taskbar_button_rect() — the on-screen rectangle of the button that
 * represents <frame>'s client, or false when it has none.  The
 * compositor aims the minimize genie at this rectangle's center.
 */
bool taskbar_button_rect(Window frame, int *x, int *y, int *w, int *h)
{
    for (int i = 0; i < s_btn_n; i++) {
        if (s_btn[i].c && s_btn[i].c->frame == frame) {
            *x = s_btn[i].x;
            *w = s_btn[i].w;
            *y = sh - taskbar_height();     /* the bar's y origin */
            *h = taskbar_height();
            return true;
        }
    }
    return false;
}
