/*
 * taskbar.c — the floating Material dock (Taskbar/): a centered glass
 * shelf with a launcher button and one icon per current-workspace window.
 *
 * Icons magnify on hover and running windows show a small state dot.
 * Clicking focuses a window or minimizes/restores it with the compositor's
 * genie warp; the launcher button opens the shell app launcher.
 *
 * The bar is a repaint-the-whole-thing surface like the panel: it is
 * small, and partial redraws would cost more than they save.
 */
#include "galaxy/galaxy.h"
#include <ctype.h>     /* toupper for the letter-tile fallback */

/* Dock geometry constants (px). */
#define TB_PAD          10
#define TB_GAP           8
#define TB_CELL         48
#define TB_ICON_BASE    32
#define TB_ICON_NEAR    40
#define TB_ICON_HOVER   48
#define TB_BOTTOM_GAP   12
#define TB_MAX_CLIENTS 128
#define TB_MAX_BUTTONS (TB_MAX_CLIENTS + 1)

/*
 * btn — the hit rectangles of dock items currently on screen, in dock
 * coordinates. Entry zero is the GalaxyShell launcher.
 */
static struct {
    Client *c;
    bool    launcher;
    int     x, w;
} s_btn[TB_MAX_BUTTONS];
static int s_btn_n = 0;
static int s_hovered = -1;

static Window tb_win = None;
static int tb_x, tb_y, tb_w, tb_h;

/*
 * taskbar_height() — reserved bottom work-area height, including the
 * floating dock's bottom clearance.
 */
int taskbar_height(void)
{
    static int h = -1;
    if (h < 0)
        h = cfg_int("taskbar.height", 88, 72, 128);
    return h;
}

/*
 * taskbar_window() — the bar's window (None before taskbar_init).
 */
Window taskbar_window(void)
{
    return tb_win;
}

bool taskbar_geometry(int *x, int *y, int *w, int *h)
{
    if (!tb_win || tb_w < 1 || tb_h < 1)
        return false;
    if (x) *x = tb_x;
    if (y) *y = tb_y;
    if (w) *w = tb_w;
    if (h) *h = tb_h;
    return true;
}

/*
 * taskbar_init() — create and map the floating dock.
 *
 * Same recipe as the top panel: an override-redirect strip we paint
 * entirely ourselves — ARGB glass when the compositor runs, parent
 * visual otherwise — centered above the bottom screen edge.
 */
void taskbar_init(void)
{
    int H = taskbar_height() - TB_BOTTOM_GAP;
    XSetWindowAttributes attrs;
    attrs.override_redirect = True;
    attrs.event_mask = ExposureMask | ButtonPressMask |
                       PointerMotionMask | LeaveWindowMask;
    attrs.background_pixmap = None;
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    if (g_composite && g_have_argb) {
        tb_win = XCreateWindow(dpy, root, (sw - 64) / 2, sh - taskbar_height(),
                               64, (unsigned)H, 0,
                               32, InputOutput, g_argb_visual,
                               CWEventMask | CWBackPixmap | CWOverrideRedirect |
                               CWColormap | CWBorderPixel, &attrs);
    } else {
        tb_win = XCreateWindow(dpy, root, (sw - 64) / 2, sh - taskbar_height(),
                               64, (unsigned)H, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWEventMask | CWBackPixmap | CWOverrideRedirect,
                               &attrs);
    }
    taskbar_update();
    XMapWindow(dpy, tb_win);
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
 * draw_button() — paint the launcher glyph or a magnified app icon and
 * its running-state dot in one fixed-width dock cell.
 */
static void draw_button(Window w, Client *c, bool launcher,
                        int bx, int cell, int dock_h, int index)
{
    int icon_size = TB_ICON_BASE;
    if (index == s_hovered)
        icon_size = TB_ICON_HOVER;
    else if (s_hovered >= 0 && abs(index - s_hovered) == 1)
        icon_size = TB_ICON_NEAR;
    if (icon_size > cell)
        icon_size = cell;
    if (icon_size < 1)
        return;

    int ix = bx + (cell - icon_size) / 2;
    int iy = dock_h - 12 - icon_size;

    if (launcher) {
        win_rounded(w, pal(PAL_PRIMARY_CONTAINER), rc8(0, 0, 0, 0),
                    ix, iy, icon_size, icon_size, icon_size / 2);
        win_diamond(w, ix + icon_size / 2, iy + icon_size / 2,
                    icon_size / 4, pal(PAL_CYAN));
        return;
    }

    load_client_icon(c);
    if (c->icon_pic && c->icon_w > 0 && c->icon_h > 0) {
        double scale = fmin((double)icon_size / c->icon_w,
                            (double)icon_size / c->icon_h);
        int dw = (int)(c->icon_w * scale + 0.5);
        int dh = (int)(c->icon_h * scale + 0.5);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        XTransform transform = {{
            { XDoubleToFixed((double)c->icon_w / dw), 0, 0 },
            { 0, XDoubleToFixed((double)c->icon_h / dh), 0 },
            { 0, 0, XDoubleToFixed(1) },
        }};
        XTransform identity = {{
            { XDoubleToFixed(1), 0, 0 },
            { 0, XDoubleToFixed(1), 0 },
            { 0, 0, XDoubleToFixed(1) },
        }};
        XRenderSetPictureFilter(dpy, c->icon_pic, FilterBest, nullptr, 0);
        XRenderSetPictureTransform(dpy, c->icon_pic, &transform);
        XRenderComposite(dpy, PictOpOver, c->icon_pic, None, win_pic(w),
                         0, 0, 0, 0, ix + (icon_size - dw) / 2,
                         iy + (icon_size - dh) / 2, (unsigned)dw, (unsigned)dh);
        XRenderSetPictureTransform(dpy, c->icon_pic, &identity);
        XRenderSetPictureFilter(dpy, c->icon_pic, FilterNearest, nullptr, 0);
    } else {
        win_rounded(w, hsl_color(fmod(index * 137.508, 360.0), 0.72, 0.58, 255),
                    rc8(0, 0, 0, 0x30), ix, iy, icon_size, icon_size,
                    icon_size / 4);
        char tile[2];
        const char *p = c->name;
        while (*p == ' ')
            p++;
        tile[0] = (char)toupper((unsigned char)(*p ? *p : '?'));
        tile[1] = '\0';
        XftFont *font = font_get(FONT_LAUNCH_BOLD);
        draw_text(w, font, ix + icon_size / 2 - text_width(font, tile) / 2,
                  iy + icon_size / 2 + 5, tile, rc8(255, 255, 255, 255));
    }

    int dot = 6;
    int dx = bx + (cell - dot) / 2;
    int dy = dock_h - 8 - dot;
    XRenderColor indicator = c == g_focused && !c->minimized
        ? pal(PAL_CYAN) : (c->minimized ? pal(PAL_FRAME) : pal(PAL_TEXT_DIM));
    win_rounded(w, indicator, rc8(0, 0, 0, 0),
                dx, dy, dot, dot, dot / 2);
}

/*
 * taskbar_update() — resize and repaint the floating dock, keeping its
 * fixed-size cells centered while hover magnification changes.
 */
void taskbar_update(void)
{
    if (!tb_win)
        return;
    Window w = tb_win;
    int dock_h = taskbar_height() - TB_BOTTOM_GAP;

    Client *list[TB_MAX_CLIENTS];
    int n_clients = 0;
    for (Client *c = g_clients; c && n_clients < TB_MAX_CLIENTS; c = c->next)
        if (c->ws == ws_current && !c->dock)
            list[n_clients++] = c;

    int item_count = n_clients + 1;          /* launcher stays available */
    int max_width = sw - 24;
    if (max_width < 1)
        max_width = sw;
    int cell_space = max_width - 2 * TB_PAD - (item_count - 1) * TB_GAP;
    if (cell_space < item_count)
        cell_space = item_count;
    int cell = cell_space / item_count;
    if (cell > TB_CELL)
        cell = TB_CELL;
    if (cell < 1)
        cell = 1;
    tb_w = 2 * TB_PAD + item_count * cell + (item_count - 1) * TB_GAP;
    tb_h = dock_h;
    tb_x = (sw - tb_w) / 2;
    tb_y = sh - taskbar_height();
    XMoveResizeWindow(dpy, w, tb_x, tb_y, (unsigned)tb_w, (unsigned)tb_h);

    win_fill(w, rc8(0, 0, 0, 0), 0, 0, tb_w, tb_h);
    if (g_composite && g_have_argb) {
        win_rounded(w, pal_alpha(PAL_PANEL, 0xe0), pal_alpha(PAL_FRAME, 0x90),
                    0, 0, tb_w, tb_h, tb_h / 2);
    } else {
        win_fill(w, pal(PAL_PANEL), 0, 0, tb_w, tb_h);
    }

    s_btn_n = item_count;
    if (s_hovered >= s_btn_n)
        s_hovered = -1;
    int x = TB_PAD;
    s_btn[0].c = nullptr;
    s_btn[0].launcher = true;
    s_btn[0].x = x;
    s_btn[0].w = cell;
    draw_button(w, nullptr, true, x, cell, tb_h, 0);
    x += cell + TB_GAP;

    for (int i = 0; i < n_clients; i++) {
        int index = i + 1;
        s_btn[index].c = list[i];
        s_btn[index].launcher = false;
        s_btn[index].x = x;
        s_btn[index].w = cell;
        draw_button(w, list[i], false, x, cell, tb_h, index);
        x += cell + TB_GAP;
    }
}

/*
 * taskbar_click() — a button press on the bar.
 *
 * The launcher item opens the app launcher. Window items restore a
 * minimized client, minimize the focused client, or focus another one.
 */
void taskbar_click(XButtonEvent *ev)
{
    if (ev->button != 1)
        return;                              /* left button only */
    int x = ev->x;
    for (int i = 0; i < s_btn_n; i++) {
        if (x >= s_btn[i].x && x < s_btn[i].x + s_btn[i].w) {
            if (s_btn[i].launcher) {
                launcher_toggle();
                return;
            }
            Client *c = s_btn[i].c;
            if (!c)
                return;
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

void taskbar_motion(XMotionEvent *ev)
{
    if (!ev)
        return;
    int next = -1;
    int best_distance = (TB_CELL + TB_GAP) / 2;
    for (int i = 0; i < s_btn_n; i++) {
        int center = s_btn[i].x + s_btn[i].w / 2;
        int distance = abs(ev->x - center);
        if (distance < best_distance) {
            best_distance = distance;
            next = i;
        }
    }
    if (next != s_hovered) {
        s_hovered = next;
        taskbar_update();
    }
}

void taskbar_leave(void)
{
    if (s_hovered >= 0) {
        s_hovered = -1;
        taskbar_update();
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
            *x = tb_x + s_btn[i].x;
            *w = s_btn[i].w;
            *y = tb_y;
            *h = tb_h;
            return true;
        }
    }
    return false;
}
