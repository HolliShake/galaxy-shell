/*
 * osd.c — on-screen display (OSD/): notification bubbles in the
 * bottom-right corner, a workspace-switch pill, an alt-tab pill and a
 * clock popup.  Bubbles fade in through the compositor, live for a
 * few seconds and fade out again; expiry and fading are driven by
 * osd_tick() from the main loop.
 */
#include "galaxy/galaxy.h"

/* Up to this many message bubbles share the bottom-right corner. */
#define OSD_MAX_MSGS 4
/* A bubble's visible lifetime before the fade-out begins. */
#define OSD_LIFE_MS  4000

/*
 * Osd — one on-screen element: either a message bubble (stacked in
 * msgs[]) or the single pill (workspace/alt-tab indicator).  The
 * pill reuses the same struct: <title> is the big line, <body> is the
 * marker scanned by draw_pill to find the matching workspace dot.
 */
typedef struct Osd {
    Window w;
    int    x, y, wd, ht;
    char   title[96];
    char   body[160];
    bool   clock_popup;
    uint32_t notification_id;
    unsigned long t_die;               /* expiry time               */
    bool   has_deadline;
    bool   dying;                      /* fade-out in progress      */
    struct Osd *next;
} Osd;

/* msgs — the bubble stack in the bottom-right corner.  Slot 0 is the
 * lowest (oldest) bubble; new bubbles stack on top of it. */
static Osd *msgs[OSD_MAX_MSGS];
/* pill — the single reusable pill (workspace switch / alt-tab). */
static Osd *pill = nullptr;

/* ------------------------------------------------------------------ */
/* Bubble drawing                                                     */
/* ------------------------------------------------------------------ */

/*
 * draw_osd() — paint one message bubble: transparent clear (rounded
 * corners), glass box, then the title line and — when set — the body
 * line beneath it.
 */
static void draw_osd(Osd *o)
{
    win_fill(o->w, rc8(0, 0, 0, 0), 0, 0, o->wd, o->ht);
    /* translucent surfaceContainerHigh glass with a primary outline */
    win_rounded(o->w, pal_alpha(PAL_FRAME_BG, 0xe0), pal_alpha(PAL_PRIMARY, 0xb4),
                0, 0, o->wd, o->ht, 12);

    XftFont *ft = font_get(FONT_OSD_TITLE);
    XftFont *fb = font_get(FONT_OSD_BODY);
    draw_text(o->w, ft, 16, 26, o->title, pal(PAL_TEXT));
    if (o->body[0])
        draw_text(o->w, fb, 16, 48, o->body, pal(PAL_TEXT_DIM));
}

/*
 * draw_pill() — paint the pill: the big centered title (a workspace
 * name or the alt-tab "name — n of m" line) plus a row of workspace
 * dots where the dot of the pill's own workspace (found by matching
 * its body marker against ws_names) is bright and larger.
 */
static void draw_pill(void)
{
    if (!pill)
        return;
    win_fill(pill->w, rc8(0, 0, 0, 0), 0, 0, pill->wd, pill->ht);
    /* surfaceContainerHigh glass with a primary outline */
    win_rounded(pill->w, pal_alpha(PAL_FRAME_BG, 0xf0), pal_alpha(PAL_PRIMARY, 0xb4),
                0, 0, pill->wd, pill->ht, 16);

    /* title centered */
    XftFont *f = font_get(FONT_OSD_BIG);
    draw_text(pill->w, f, pill->wd / 2 - text_width(f, pill->title) / 2,
              40, pill->title, pal(PAL_TEXT));

    /* workspace dots: which one is ours? */
    int idx = 0;
    for (int i = 0; i < GALAXY_WS_COUNT; i++)   /* body holds the ws name */
        if (strncmp(ws_names[i], pill->body, sizeof ws_names[0]) == 0)
            idx = i;
    int dots = GALAXY_WS_COUNT;                  /* one dot per workspace */
    int dx = pill->wd / 2 - (dots * 18 - 8) / 2; /* centered row of dots */
    for (int i = 0; i < dots; i++) {
        bool on = (i == idx);                    /* ours shines */
        win_diamond(pill->w, dx + i * 18 + 4, pill->ht - 22, on ? 4 : 3,
                    on ? pal(PAL_PRIMARY) : pal(PAL_FRAME));
    }
}

bool osd_is_window(Window w)
{
    for (int i = 0; i < OSD_MAX_MSGS; i++)
        if (msgs[i] && msgs[i]->w == w)
            return true;
    return pill && pill->w == w;
}

/* ------------------------------------------------------------------ */
/* Window helpers                                                       */
/* ------------------------------------------------------------------ */

/*
 * make_osd_window() — create one OSD window at (x, y): override-
 * redirect (unmanaged), exposure-driven repaint, ARGB glass when the
 * compositor runs, parent visual otherwise.
 */
static Window make_osd_window(int x, int y, int w, int h)
{
    XSetWindowAttributes attrs;
    attrs.override_redirect = True;
    attrs.event_mask = ExposureMask;
    attrs.background_pixmap = None;      /* we paint every pixel ourselves */
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    if (g_composite && g_have_argb)
        return XCreateWindow(dpy, root, x, y, (unsigned)w, (unsigned)h, 0,
                             32, InputOutput, g_argb_visual,
                             CWEventMask | CWBackPixmap | CWOverrideRedirect |
                             CWColormap | CWBorderPixel, &attrs);
    return XCreateWindow(dpy, root, x, y, (unsigned)w, (unsigned)h, 0,
                         CopyFromParent, InputOutput, CopyFromParent,
                         CWEventMask | CWBackPixmap | CWOverrideRedirect, &attrs);
}

/*
 * osd_destroy() — destroy one OSD window (bubble or pill) and drop
 * its cached drawing resources.  <slot> points at the pointer to
 * clear, so the caller's array entry dies with the element.
 */
static void osd_destroy(Osd **slot)
{
    Osd *o = *slot;
    if (!o)
        return;
    XDestroyWindow(dpy, o->w);
    pic_forget(o->w);                         /* drop caches */
    xft_forget(o->w);
    free(o);
    *slot = nullptr;
}

/*
 * osd_expose() — redraw whichever OSD element owns window <w>
 * (dispatched from the WM's Expose case).
 */
void osd_expose(Window w)
{
    for (int i = 0; i < OSD_MAX_MSGS; i++)    /* a bubble? */
        if (msgs[i] && msgs[i]->w == w) {
            draw_osd(msgs[i]);
            return;
        }
    if (pill && pill->w == w)                 /* or the pill */
        draw_pill();
}

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

/*
 * osd_init() — nothing to prepare: bubbles and the pill are created
 * on demand the first time they are shown.
 */
void osd_init(void)
{
    /* nothing to prepare: bubbles are created on demand */
}

/*
 * push_msg() — show a message bubble (the core of osd_message and
 * osd_clock_popup).
 *
 * Sizes the bubble to its text (clamped to a sane range), stacks it
 * upward in the bottom-right corner, evicting the oldest bubble when
 * all slots are full, then creates, paints and maps the window — the
 * compositor's fade-in does the rest.
 */
static void push_msg(const char *title, const char *body, bool clock_popup,
                     uint32_t notification_id, int expire_timeout_ms)
{
    if (clock_popup) {
        for (int i = 0; i < OSD_MAX_MSGS; i++) {
            Osd *existing = msgs[i];
            if (!existing || !existing->clock_popup)
                continue;
            snprintf(existing->title, sizeof existing->title, "%s", title);
            snprintf(existing->body, sizeof existing->body, "%s", body ? body : "");
            existing->t_die = now_ms() + OSD_LIFE_MS;
            existing->has_deadline = true;
            existing->dying = false;
            compositor_set_alpha(existing->w, 1.0, true);
            draw_osd(existing);
            return;
        }
    }

    Osd *o = xmalloc(sizeof *o);
    memset(o, 0, sizeof *o);
    snprintf(o->title, sizeof o->title, "%s", title);
    snprintf(o->body, sizeof o->body, "%s", body ? body : "");
    o->clock_popup = clock_popup;
    o->notification_id = notification_id;

    /* measure the text to size the bubble */
    XftFont *ft = font_get(FONT_OSD_TITLE);
    XftFont *fb = font_get(FONT_OSD_BODY);
    int wt = text_width(ft, o->title);
    int wb = o->body[0] ? text_width(fb, o->body) : 0;
    o->wd = 24 + (wt > wb ? wt : wb);          /* widest line + padding */
    if (o->wd < 240) o->wd = 240;              /* minimum width */
    if (o->wd > sw - 40) o->wd = sw - 40;      /* never off-screen */
    o->ht = o->body[0] ? 64 : 44;               /* one or two lines  */
    o->has_deadline = expire_timeout_ms >= 0;
    o->t_die = now_ms() + (unsigned long)(expire_timeout_ms < 0
            ? 0 : expire_timeout_ms);
    o->dying = false;

    /* stack upward; replace the lowest when full */
    Osd *list[OSD_MAX_MSGS + 1];
    int n = 0;
    for (int i = 0; i < OSD_MAX_MSGS; i++)     /* collect live bubbles */
        if (msgs[i])
            list[n++] = msgs[i];
    if (n == OSD_MAX_MSGS) {                   /* full: drop the oldest */
        osd_destroy(&msgs[0]);
        n = 0;
        for (int i = 0; i < OSD_MAX_MSGS; i++)
            if (msgs[i])
                list[n++] = msgs[i];
    }
    list[n++] = o;                             /* the newcomer */

    /* re-lay out the whole stack: [0] is the lowest bubble.  The
     * stack sits above the taskbar, not on top of it. */
    int y = sh - taskbar_height() - 18;
    for (int i = 0; i < n; i++) {              /* restack bottom→top */
        y -= list[i]->ht + 8;                  /* 8 px gap between bubbles */
        if (list[i]->w)
            XMoveWindow(dpy, list[i]->w, sw - list[i]->wd - 18, y);
        list[i]->x = sw - list[i]->wd - 18;
        list[i]->y = y;
    }
    for (int i = 0; i < OSD_MAX_MSGS; i++)     /* write the array back */
        msgs[i] = (i < n) ? list[i] : nullptr;

    o->w = make_osd_window(o->x, o->y, o->wd, o->ht);
    draw_osd(o);
    XMapWindow(dpy, o->w);          /* compositor fades it in */
}

/*
 * osd_message() — show a titled notification bubble.
 */
void osd_message(const char *title, const char *body)
{
    push_msg(title, body, false, 0, (int)OSD_LIFE_MS);
}

void osd_notification(uint32_t id, const char *title, const char *body,
                      int expire_timeout_ms)
{
    for (int i = 0; i < OSD_MAX_MSGS; i++) {
        if (msgs[i] && msgs[i]->notification_id == id) {
            osd_destroy(&msgs[i]);
            break;
        }
    }
    push_msg(title, body, false, id, expire_timeout_ms);
}

void osd_notification_close(uint32_t id)
{
    for (int i = 0; i < OSD_MAX_MSGS; i++) {
        Osd *o = msgs[i];
        if (!o || o->notification_id != id)
            continue;
        o->dying = true;
        o->t_die = now_ms();
        o->has_deadline = true;
        compositor_set_alpha(o->w, 0.0, true);
        return;
    }
}

/*
 * osd_clock_popup() — the panel clock's click action: a bubble with
 * the full weekday-date and the seconds-accurate time.
 */
void osd_clock_popup(void)
{
    time_t t = time(nullptr);
    struct tm tmv;
    localtime_r(&t, &tmv);
    char date[64], time_s[32];
    strftime(date, sizeof date, "%A, %d %B %Y", &tmv);
    strftime(time_s, sizeof time_s, "%H:%M:%S", &tmv);
    push_msg(date, time_s, true, 0, (int)OSD_LIFE_MS);
}

/*
 * show_pill() — (re)show the single pill with <title> and the
 * workspace marker <marker>, for <life_ms>.  The pill window is
 * created once and reused: it just moves, resizes, repaints and its
 * fade target snaps back to opaque.
 */
static void show_pill(const char *title, const char *marker, unsigned life_ms)
{
    if (!pill) {                                /* first use: allocate */
        pill = xmalloc(sizeof *pill);
        memset(pill, 0, sizeof *pill);
    }
    snprintf(pill->title, sizeof pill->title, "%s", title);
    snprintf(pill->body, sizeof pill->body, "%s", marker);

    /* size to the title, centered under the panel */
    XftFont *f = font_get(FONT_OSD_BIG);
    int wt = text_width(f, pill->title);
    pill->wd = wt + 90;                         /* room for the dot row */
    if (pill->wd < 300) pill->wd = 300;
    pill->ht = 86;
    pill->x = sw / 2 - pill->wd / 2;
    pill->y = panel_height() + 48;
    pill->t_die = now_ms() + life_ms;
    pill->has_deadline = true;
    pill->dying = false;

    if (!pill->w) {                             /* first show: create */
        pill->w = make_osd_window(pill->x, pill->y, pill->wd, pill->ht);
        draw_pill();
        XMapWindow(dpy, pill->w);
    } else {                                    /* reuse: update in place */
        XMoveResizeWindow(dpy, pill->w, pill->x, pill->y,
                          (unsigned)pill->wd, (unsigned)pill->ht);
        compositor_set_alpha(pill->w, 1.0, true);
        draw_pill();
    }
}

/*
 * osd_desktop() — the workspace-switch pill: the workspace's name,
 * its dot lit, for a little over a second.
 */
void osd_desktop(int ws)
{
    if (ws < 0 || ws >= GALAXY_WS_COUNT)
        return;
    char title[96];
    snprintf(title, sizeof title, "%s", ws_names[ws]);
    show_pill(title, ws_names[ws], 1100);
}

/*
 * osd_alt_tab() — highlight the alt-tab candidate: "name — n of m"
 * with the current workspace's dot.
 */
void osd_alt_tab(const char *title, int idx, int total)
{
    char buf[96];
    snprintf(buf, sizeof buf, "%s  \xe2\x80\x94  %d of %d", title, idx, total);
    show_pill(buf, ws_names[ws_current], 1500);
}

/*
 * osd_alt_tab_clear() — the alt-tab cycle ended: begin the pill's
 * fade-out immediately instead of waiting out its lifetime.
 */
void osd_alt_tab_clear(void)
{
    if (pill && !pill->dying) {
        pill->dying = true;
        pill->t_die = now_ms();           /* begin fade-out now */
        compositor_set_alpha(pill->w, 0.0, true);
    }
}

/* ------------------------------------------------------------------ */
/* Timers (called from the main loop)                                   */
/* ------------------------------------------------------------------ */

/*
 * osd_shutdown() — destroy every live bubble and the pill at exit so
 * no OSD allocation survives the process.
 */
void osd_shutdown(void)
{
    for (int i = 0; i < OSD_MAX_MSGS; i++)
        if (msgs[i])
            osd_destroy(&msgs[i]);
    if (pill)
        osd_destroy(&pill);
}

/*
 * osd_tick() — run the OSD clocks once per loop iteration:
 * start the fade-out when a bubble/pill passes its expiry, and
 * destroy it 700 ms later (the fade takes that long), or immediately
 * when there is no compositor to animate the fade.
 */
void osd_tick(void)
{
    unsigned long now = now_ms();

    for (int i = 0; i < OSD_MAX_MSGS; i++) {   /* every live bubble */
        Osd *o = msgs[i];
        if (!o)
            continue;
        if (!o->dying && o->has_deadline && now > o->t_die) {
            o->dying = true;
            compositor_set_alpha(o->w, 0.0, true);
        }
        if (o->dying && (now > o->t_die + 700 || !g_composite))
            osd_destroy(&msgs[i]);             /* faded: remove */
    }

    if (pill) {                                /* same for the pill */
        if (!pill->dying && pill->has_deadline && now > pill->t_die) {
            pill->dying = true;
            compositor_set_alpha(pill->w, 0.0, true);
        }
        if (pill->dying && (now > pill->t_die + 700 || !g_composite))
            osd_destroy(&pill);
    }
}
