/*
 * osd.c — on-screen display (OSD/): notification bubbles in the
 * bottom-right corner, a workspace-switch pill, an alt-tab pill and a
 * clock popup.  Bubbles fade in through the compositor, live for a
 * few seconds and fade out again; expiry and fading are driven by
 * osd_tick() from the main loop.
 *
 * Notification bubbles (osd_notification) are the visual half of the
 * Freedesktop Notifications service (Common/notifications.c): they
 * render a Pango markup body, an urgency-coded border, an optional
 * icon surface and up to three action buttons.  Clicks route back to
 * the service through the OsdActionFn callback, which emits the
 * spec's ActionInvoked / NotificationClosed signals.
 *
 * Drawing goes through the Cairo canvas (Common/draw.c) — bubbles and
 * pill alike — so every OSD surface is backend-neutral.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include "galaxy/components.h"

/* Up to this many message bubbles share the bottom-right corner. */
#define OSD_MAX_MSGS 4
/* A bubble's visible lifetime before the fade-out begins. */
#define OSD_LIFE_MS  4000
/* Up to this many action buttons render on one bubble. */
#define OSD_MAX_ACTIONS 3
#define OSD_MIN_WIDTH 240
#define OSD_MAX_WIDTH 480
#define OSD_TEXT_TOP 12
#define OSD_TEXT_GAP 4

/*
 * OsdAction — one clickable button rendered on a bubble.  The rect is
 * recorded during the paint (like the panel's hit regions) so the
 * click router matches what is on screen.
 */
typedef struct {
    char key[64];
    char label[48];
    int  x, y, w, h;
} OsdAction;

/*
 * Osd — one on-screen element: either a message bubble (stacked in
 * msgs[]) or the single pill (workspace/alt-tab indicator).  The
 * pill reuses the same struct: <title> is the big line, <body> is the
 * marker scanned by draw_pill to find the matching workspace dot.
 */
typedef struct Osd {
    GWindow w;
    int    x, y, target_x, target_y, wd, ht;
    double motion_x, motion_y;
    double vel_x, vel_y;         /* the motion spring's velocity */
    int    body_baseline, body_width;
    char   title[96];
    char   body[160];               /* notification bodies hold Pango markup */
    bool   clock_popup;
    uint32_t notification_id;
    int    urgency;                 /* 0 low · 1 normal · 2 critical      */
    cairo_surface_t *icon;          /* owned ARGB32 surface, or null      */
    OsdAction actions[OSD_MAX_ACTIONS];
    int    n_actions;
    OsdActionFn on_action;          /* notification click callback        */
    void  *on_action_user;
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
static unsigned long s_osd_last_tick;

/* ------------------------------------------------------------------ */
/* Bubble drawing                                                     */
/* ------------------------------------------------------------------ */

/*
 * draw_osd() — paint one message bubble, noctalia-style: transparent
 * clear (rounded corners), a frosted glass card, the icon in a round
 * badge tile, the title line, the markup body beneath it, the action
 * buttons at the bottom.  No outline and NO accent rail — the user
 * judged the old urgency rail a "timer border effect" that broke the
 * look; the frosted blur alone separates the card from the backdrop.
 * The glass stays at the UNIFIED veil level (theme_glass_veil: the
 * sheet's panel colour at the one shared 0xb4): a 0xe6 fill smothered
 * the frost behind it (the blur could never show through ~90% opacity).
 */
static void draw_osd(Osd *o)
{
    gdraw_clear(o->w);
    /* frosted-blur backdrop behind the bubble's glass, clipped to the
     * bubble's own 16 px corner radius */
    compositor_set_glass_radius(o->w, o->x, o->y, o->wd, o->ht, 16);

    /* the glass card: translucent fill, no border, 16 px corners */
    gdraw_round_rect(o->w, theme_glass_veil(),
                     (GalaxyColor){0},
                     0, 0, o->wd, o->ht, 16);


    GFont *ft = gfont_get(FONT_OSD_TITLE);
    GFont *fb = gfont_get(FONT_OSD_BODY);

    int tx = o->icon ? 64 : 16;
    if (o->icon) {
        /* the icon sits in a round tile so translucent PNGs read well */
        gdraw_round_rect(o->w, theme_color_alpha(PAL_FRAME_BG, 0x90),
                         (GalaxyColor){0}, 14, 12, 40, 40, 12);
        gdraw_blit_surface(o->w, o->icon, 14, 12, 40);
    }
    gdraw_text_ellipsis(o->w, ft, tx, OSD_TEXT_TOP + gfont_ascent(ft),
                        o->body_width, o->title, theme_color(PAL_TEXT));

    if (o->body[0])
        gdraw_text_markup(o->w, fb, tx, o->body_baseline, o->body_width,
                          o->body, theme_color(PAL_TEXT_DIM));

    /* action buttons: right-aligned pills along the bottom edge; the
     * rects are recorded for osd_button()'s hit test */
    int widths[OSD_MAX_ACTIONS] = {0};
    int available = o->wd - 28 - (o->n_actions - 1) * 8;
    if (available < 0)
        available = 0;
    int wanted = 0;
    for (int i = 0; i < o->n_actions; i++) {
        widths[i] = gfont_text_width(fb, o->actions[i].label) + 20;
        wanted += widths[i];
    }
    if (wanted > available && o->n_actions > 0) {
        int each = available / o->n_actions;
        int extra = available % o->n_actions;
        for (int i = 0; i < o->n_actions; i++)
            widths[i] = each + (i < extra ? 1 : 0);
    }
    /* gdraw_* paints into the offscreen double buffer; hand it to the
     * backend BEFORE the component buttons draw — they paint straight
     * onto the surface canvas (galaxy_cairo_begin), so a later
     * gdraw_flush() would copy the buffer over them and smother them.
     * That was the "blank bottom half" bug this round: the +38 action
     * reserve showed, the buttons did not. */
    gdraw_flush(o->w);

    int bx = o->wd - 14;
    for (int i = 0; i < o->n_actions; i++) {
        OsdAction *a = &o->actions[i];
        a->w = widths[i];
        a->h = 28;
        a->x = bx - a->w;
        a->y = o->ht - 36;
        bx = a->x - 8;
        if (a->w > 0) {
            /* UNIFORM BUTTONS: the toast actions now draw through the
             * shared component — same recipe, radius, state layer and
             * FONT_PANEL_BOLD label as the Settings Save/Reset row, so
             * every clickable pill in the shell reads as one system.
             * The last action is the emphasized call to action
             * (PRIMARY, the Save-button look); the rest are outlined. */
            GalaxyButton btn = {
                .x = a->x, .y = a->y, .w = a->w, .h = a->h,
                .label = a->label,
                .variant = (i == o->n_actions - 1)
                    ? GALAXY_BUTTON_PRIMARY : GALAXY_BUTTON_OUTLINED,
            };
            galaxy_button_draw(o->w, &btn);
        }
    }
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
    gdraw_clear(pill->w);
    /* surfaceContainerHigh glass with a primary outline */
    gdraw_round_rect(pill->w, theme_color_alpha(PAL_FRAME_BG, 0xf0),
                     theme_color_alpha(PAL_PRIMARY, 0xb4),
                     0, 0, pill->wd, pill->ht, 16);

    /* title centered */
    GFont *f = gfont_get(FONT_OSD_BIG);
    gdraw_text(pill->w, f, pill->wd / 2 - gfont_text_width(f, pill->title) / 2,
               40, pill->title, theme_color(PAL_TEXT));

    /* workspace dots: which one is ours? */
    int idx = 0;
    for (int i = 0; i < ws_count; i++)   /* body holds the ws name */
        if (strncmp(ws_names[i], pill->body, sizeof ws_names[0]) == 0)
            idx = i;
    int dots = ws_count;                  /* one dot per workspace */
    int dx = pill->wd / 2 - (dots * 18 - 8) / 2; /* centered row of dots */
    for (int i = 0; i < dots; i++) {
        bool on = (i == idx);                    /* ours shines */
        gdraw_diamond(pill->w, dx + i * 18 + 4, pill->ht - 22, on ? 4 : 3,
                      on ? theme_color(PAL_PRIMARY) : theme_color(PAL_FRAME));
    }
    gdraw_flush(pill->w);
}

bool osd_is_window(GWindow w)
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
 * make_osd_window() — create one OSD surface at (x, y): override-
 * redirect (unmanaged), exposure-driven repaint, ARGB glass when the
 * compositor runs, parent visual otherwise.  Notification bubbles
 * also select button presses (their action buttons are clickable).
 */
static GWindow make_osd_window(int x, int y, int w, int h, unsigned events)
{
    GalaxySurfaceDesc desc = surface_desc(x, y, w, h,
                                          GEM_EXPOSE | events,
                                          true, true);
    return backend_surface_create(&desc);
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
    compositor_clear_glass(o->w);
    backend_surface_destroy(o->w);
    gdraw_forget(o->w);                         /* drop the canvas */
    if (o->icon)
        cairo_surface_destroy(o->icon);
    free(o);
    *slot = nullptr;
}

/*
 * osd_expose() — redraw whichever OSD element owns window <w>
 * (dispatched from shell_dispatch() in main.c).
 */
void osd_expose(GWindow w)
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
 * restack_msgs() — re-lay out the bubble stack.  This round the stack
 * moved to the TOP-RIGHT corner under the panel (the noctalia-shell /
 * macOS Catalina convention: toasts drop in from the top edge beside
 * the notification center they expand), stacking downward with an 8 px
 * gap; [0] is the newest (topmost) bubble.  The old bottom-right stack
 * fought the dock for space and its spring-up motion read as "rising
 * from the dock" rather than "arriving".
 */
static void restack_msgs(void)
{
    int y = panel_height() + 6;
    for (int i = 0; i < OSD_MAX_MSGS; i++) {
        Osd *o = msgs[i];
        if (!o)
            continue;
        o->target_x = sw - o->wd - 18;
        o->target_y = y;
        y += o->ht + 8;                       /* 8 px gap between bubbles */
    }
}

static void measure_osd(Osd *o)
{
    GFont *ft = gfont_get(FONT_OSD_TITLE);
    GFont *fb = gfont_get(FONT_OSD_BODY);
    int max_width = sw - 40;
    if (max_width < 1)
        max_width = 1;
    if (max_width > OSD_MAX_WIDTH)
        max_width = OSD_MAX_WIDTH;

    int text_x = o->icon ? 64 : 16;
    int title_width = gfont_text_width(ft, o->title) + text_x + 16;
    int body_natural = o->body[0] ? gfont_text_width_markup(fb, o->body) : 0;
    int wanted_width = title_width;
    if (body_natural + text_x + 16 > wanted_width)
        wanted_width = body_natural + text_x + 16;
    if (o->n_actions) {
        int actions_width = 28 + (o->n_actions - 1) * 8;
        for (int i = 0; i < o->n_actions; i++)
            actions_width += gfont_text_width(fb, o->actions[i].label) + 20;
        if (actions_width > wanted_width)
            wanted_width = actions_width;
    }

    int min_width = OSD_MIN_WIDTH < max_width ? OSD_MIN_WIDTH : max_width;
    o->wd = wanted_width < min_width ? min_width : wanted_width;
    if (o->wd > max_width)
        o->wd = max_width;
    o->body_width = o->wd - text_x - 16;
    if (o->body_width < 1)
        o->body_width = 1;

    int title_height = gfont_height(ft);
    int body_height = o->body[0]
        ? gfont_text_markup_height(fb, o->body_width, o->body) : 0;
    o->body_baseline = OSD_TEXT_TOP + title_height + OSD_TEXT_GAP +
                       gfont_ascent(fb);
    int content_bottom = OSD_TEXT_TOP + title_height;
    if (o->body[0])
        content_bottom = OSD_TEXT_TOP + title_height + OSD_TEXT_GAP +
                         body_height;
    if (o->icon && content_bottom < 52)
        content_bottom = 52;
    o->ht = content_bottom + 14;
    if (o->ht < 48)
        o->ht = 48;
    if (o->icon && o->ht < 64)
        o->ht = 64;
    if (o->n_actions)
        o->ht += 38;
}

static void insert_osd(Osd *o, unsigned events)
{
    Osd *list[OSD_MAX_MSGS + 1];
    int n = 0;
    for (int i = 0; i < OSD_MAX_MSGS; i++)
        if (msgs[i])
            list[n++] = msgs[i];
    if (n == OSD_MAX_MSGS) {
        /* Slot pressure: retire the oldest bubble.  A real
         * notification goes through osd_notification_close() first —
         * the same path a natural expiry takes — so the service side
         * sees its close, instead of the window vanishing behind its
         * back through a raw osd_destroy() (which left the
         * Notification record active forever, waiting for a user
         * who could never dismiss a bubble that no longer exists).
         * Internal bubbles (id 0) have no service-side record and
         * are simply destroyed. */
        Osd *oldest = msgs[0];
        if (oldest->notification_id)
            osd_notification_close(oldest->notification_id);
        osd_destroy(&msgs[0]);
        n = 0;
        for (int i = 0; i < OSD_MAX_MSGS; i++)
            if (msgs[i])
                list[n++] = msgs[i];
    }
    list[n++] = o;
    for (int i = 0; i < OSD_MAX_MSGS; i++)
        msgs[i] = i < n ? list[i] : nullptr;

    restack_msgs();
    o->motion_x = o->target_x + 28.0;      /* slide in from the right */
    o->motion_y = o->target_y - 14.0;      /* and drop from the panel */
    o->x = (int)lround(o->motion_x);
    o->y = (int)lround(o->motion_y);
    o->w = make_osd_window(o->x, o->y, o->wd, o->ht, events);
    draw_osd(o);
    backend_surface_map(o->w);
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
                     uint32_t notification_id, int expire_timeout_ms,
                     unsigned events)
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
            int old_w = existing->wd, old_h = existing->ht;
            measure_osd(existing);
            if (old_w != existing->wd || old_h != existing->ht) {
                gdraw_resize(existing->w, existing->wd, existing->ht);
                restack_msgs();
                backend_surface_configure(existing->w, existing->x,
                                           existing->y, existing->wd,
                                           existing->ht);
            }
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
    o->urgency = 1;

    o->has_deadline = expire_timeout_ms >= 0;
    o->t_die = now_ms() + (unsigned long)(expire_timeout_ms < 0
            ? 0 : expire_timeout_ms);
    o->dying = false;
    measure_osd(o);
    insert_osd(o, events);
}

/*
 * osd_message() — show a titled notification bubble.
 */
void osd_message(const char *title, const char *body)
{
    push_msg(title, body, false, 0, (int)OSD_LIFE_MS, 0);
}

/*
 * osd_notification() — show one Freedesktop notification bubble.
 * Replaces any bubble already carrying <id> (the spec's replace-id).
 * The bubble owns <icon> from here on; <on_action> receives both
 * button clicks (action_key set) and whole-bubble dismissals (null).
 */
void osd_notification(uint32_t id, const char *title, const char *body_markup,
                      int expire_timeout_ms, int urgency,
                      cairo_surface_t *icon,
                      const char *const *action_keys,
                      const char *const *action_labels, int n_actions,
                      OsdActionFn on_action, void *user)
{
    for (int i = 0; i < OSD_MAX_MSGS; i++) {
        if (msgs[i] && msgs[i]->notification_id == id) {
            osd_destroy(&msgs[i]);
            break;
        }
    }

    Osd *o = xmalloc(sizeof *o);
    memset(o, 0, sizeof *o);
    snprintf(o->title, sizeof o->title, "%s", title ? title : "");
    snprintf(o->body, sizeof o->body, "%s", body_markup ? body_markup : "");
    o->notification_id = id;
    o->urgency = urgency < 0 || urgency > 2 ? 1 : urgency;
    o->icon = icon;
    o->on_action = on_action;
    o->on_action_user = user;
    o->has_deadline = expire_timeout_ms >= 0;
    o->t_die = now_ms() + (unsigned long)(expire_timeout_ms < 0
            ? 0 : expire_timeout_ms);
    o->n_actions = 0;
    if (action_keys && action_labels) {
        for (int i = 0; i < n_actions && o->n_actions < OSD_MAX_ACTIONS;
             i++) {
            if (!action_keys[i] || !action_labels[i] || !*action_keys[i] ||
                    !*action_labels[i] || strcmp(action_keys[i], "default") == 0)
                continue;       /* "default" is the bubble itself */
            snprintf(o->actions[o->n_actions].key,
                     sizeof o->actions[o->n_actions].key, "%s", action_keys[i]);
            snprintf(o->actions[o->n_actions].label,
                     sizeof o->actions[o->n_actions].label, "%s",
                     action_labels[i]);
            o->n_actions++;
        }
    }

    measure_osd(o);
    insert_osd(o, GEM_PRESS);
}

/*
 * osd_dismiss() — begin one bubble's (or the pill's) fade-out: mark
 * it dying, arm the destroy deadline and hand the compositor a
 * single continuous fade to zero, exactly once.  A bubble that is
 * already dying keeps its original t_die: a CloseNotification (or a
 * second dismissal) arriving mid-fade must not re-arm the deadline
 * and stretch the destroy delay, nor restart the alpha animation — a
 * restarted fade would leave the frosted blur visible long after
 * the bubble itself is gone.
 */
static void osd_dismiss(Osd *o)
{
    if (o->dying)
        return;
    o->dying = true;
    o->t_die = now_ms();
    o->has_deadline = true;
    compositor_set_alpha(o->w, 0.0, true);
}

void osd_notification_close(uint32_t id)
{
    for (int i = 0; i < OSD_MAX_MSGS; i++) {
        Osd *o = msgs[i];
        if (!o || o->notification_id != id)
            continue;
        osd_dismiss(o);
        return;
    }
}

/*
 * osd_button() — a press landed on a bubble window (routed from
 * shell_dispatch() in main.c): the action button under the pointer
 * fires its key through the callback; a press anywhere else on a
 * notification bubble is a user dismissal (null key).  Internal
 * messages (no callback) just dismiss.
 *
 * The dismissal targets the bubble by window, not by notification
 * id: internal bubbles all share id 0, so an id-based lookup would
 * close the first id-0 bubble in the stack — possibly a different
 * one than the window the user clicked.
 */
void osd_button(const GalaxyPointerEvent *ev)
{
    for (int i = 0; i < OSD_MAX_MSGS; i++) {
        Osd *o = msgs[i];
        if (!o || o->w != ev->window)
            continue;
        const char *key = nullptr;
        for (int a = 0; a < o->n_actions; a++)
            if (ev->x >= o->actions[a].x && ev->x < o->actions[a].x + o->actions[a].w &&
                    ev->y >= o->actions[a].y && ev->y < o->actions[a].y + o->actions[a].h)
                key = o->actions[a].key;
        if (o->on_action && o->notification_id)
            o->on_action(o->on_action_user, o->notification_id, key);
        osd_dismiss(o);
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
    push_msg(date, time_s, true, 0, (int)OSD_LIFE_MS, 0);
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
    GFont *f = gfont_get(FONT_OSD_BIG);
    int wt = gfont_text_width(f, pill->title);
    pill->wd = wt + 90;                         /* room for the dot row */
    if (pill->wd < 300) pill->wd = 300;
    pill->ht = 86;
    pill->x = sw / 2 - pill->wd / 2;
    pill->y = panel_height() + 48;
    pill->t_die = now_ms() + life_ms;
    pill->has_deadline = true;
    pill->dying = false;

    if (!pill->w) {                             /* first show: create */
        pill->w = make_osd_window(pill->x, pill->y, pill->wd, pill->ht, 0);
        draw_pill();
        backend_surface_map(pill->w);
    } else {                                    /* reuse: update in place */
        backend_surface_configure(pill->w, pill->x, pill->y,
                                  pill->wd, pill->ht);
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
    if (ws < 0 || ws >= ws_count)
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
 * osd_fade_grace_ms() — how long osd_tick() lets a dying bubble's
 * fade-out run before the window is destroyed: the configured
 * [animation] fade_ms (the same key the compositor animates the
 * fade with) plus a small epsilon for the last frame.  The old
 * hard-coded 700 ms kept a fully faded bubble — and its frosted blur
 * — on screen as an invisible window for ~500 ms past the fade.
 */
static unsigned long osd_fade_grace_ms(void)
{
    int ms = cfg_int("animation.fade_ms", DEFAULT_CONFIG_ANIMATION_FADE_MS,
                     60, 600);
    return (unsigned long)ms + 50;
}

/*
 * osd_tick() — run the OSD clocks once per loop iteration:
 * start the fade-out when a bubble/pill passes its expiry, and
 * destroy it one configured fade later (animation.fade_ms plus a
 * small epsilon), or immediately when there is no compositor to
 * animate the fade.
 */
void osd_tick(void)
{
    unsigned long now = now_ms();
    unsigned long elapsed = s_osd_last_tick ? now - s_osd_last_tick : 16;
    s_osd_last_tick = now;
    if (elapsed > 100)
        elapsed = 100;
    bool restack = false;
    double dt = (double)elapsed / 1000.0;
    unsigned long fade_grace = osd_fade_grace_ms();

    for (int i = 0; i < OSD_MAX_MSGS; i++) {   /* every live bubble */
        Osd *o = msgs[i];
        if (!o)
            continue;

        /* A spring carries the bubble's velocity, so a bubble whose
         * neighbours closed (its target moves up by a whole slot) glides
         * up instead of setting off at full speed.  Critically damped:
         * no swinging past the slot, settled in ~0.25 s. */
        anim_spring(&o->motion_x, &o->vel_x, o->target_x, 0.25, 1.0, dt, 0.5);
        anim_spring(&o->motion_y, &o->vel_y, o->target_y, 0.25, 1.0, dt, 0.5);
        int x = (int)lround(o->motion_x), y = (int)lround(o->motion_y);
        if (x != o->x || y != o->y) {
            o->x = x;
            o->y = y;
            backend_surface_move(o->w, x, y);
            /* THIS ROUND'S FIX: the frost was attached once at paint
             * time (compositor_set_glass in draw_osd) and stayed at the
             * bubble's ENTRY geometry — the seed offsets place the
             * bubble +28/-14 off its slot, so the frost was stuck
             * there while the window glided home: blur permanently
             * misaligned with the card, bleeding outside it.  Re-aim
             * the frost at the window's real position on every move
             * (radius-aware, so the re-aimed frost stays clipped to
             * the card's 16 px corners too). */
            if (!o->dying)
                compositor_set_glass_radius(o->w, x, y, o->wd, o->ht, 16);
        }
        if (!o->dying && o->has_deadline && now > o->t_die)
            osd_dismiss(o);                 /* begin the fade-out */
        if (o->dying && (now > o->t_die + fade_grace || !g_composite)) {
            osd_destroy(&msgs[i]);             /* faded: remove */
            restack = true;
        }
    }
    if (restack)
        restack_msgs();

    if (pill) {                                /* same for the pill */
        if (!pill->dying && pill->has_deadline && now > pill->t_die)
            osd_dismiss(pill);
        if (pill->dying && (now > pill->t_die + fade_grace || !g_composite))
            osd_destroy(&pill);
    }
}
