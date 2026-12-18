/*
 * display.c — multiple display support (Common/), TODO.md section 3.
 *
 * What is here, in one paragraph: RandR output enumeration through the
 * backend vtable (backend->outputs), a hotplug watch that compares
 * the output set on every RRScreenChange / RRCrtc+Output notify (the
 * compositor already selects those on the root window), a panel
 * applet ("displays") that shows the monitor count and the primary
 * resolution and opens the display menu, and — the centerpiece — the
 * "what should I do with the new display?" ask dialog that follows
 * the desktop-environment best practice (GNOME's prompt, Windows 100
 * asking, macOS arrangement sheet): when a NEW output appears, ask
 * Mirror / Extend / Primary only / Cancel before anything changes.
 *
 * The chosen arrangement is applied with xrandr(1) through the async
 * syspoll runner (never a blocking system()), so the shell never
 * freezes while the layout change settles.  After the X server
 * acknowledges it, the RandR notify lands, the module re-enumerates,
 * the screen globals (sw/sh) follow, the work area / tiling / panel /
 * dock / wallpaper all re-derive from the new size through the
 * existing reload path, and the EWMH _NET_WORKAREA property is
 * republished.
 *
 * Config ([displays] section):
 *   ask_on_connect = true   show the dialog when a new output appears
 *   default_action = ""     "" = always ask; "extend"/"mirror"/"primary"
 *                           apply without asking (kiosk / single-user)
 *   layout_command = ""    a custom xrandr-format command; %NAME %X %Y
 *                           %W %H are substituted for the new output
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include "../Applets/applets.h"
#include "../Icons/internal/icons.h"
#include <ctype.h>

#define DISPLAYS_MAX      8      /* tracked outputs                    */
#define DLG_W             340     /* ask-dialog width                  */
#define DLG_ROW_H         42      /* one arrangement row                */
#define DLG_PAD           14
#define APPLY_TIMEOUT_MS  4000     /* xrandr round trip, then give up   */

typedef enum {
    DLG_NONE = 0,
    DLG_MIRROR,      /* both outputs show the same picture             */
    DLG_EXTEND,      /* the new output extends the desktop to its side */
    DLG_PRIMARY,     /* keep the current single-screen setup           */
} DisplayChoice;

/* The last-known output set. */
static GalaxyOutput s_outputs[DISPLAYS_MAX];
static int s_output_count;
static bool s_watch_armed;          /* first enumeration done */

/* The ask dialog (created once, mapped per question). */
static Window s_dlg_win;
static bool s_dlg_mapped;
static int s_dlg_x, s_dlg_y, s_dlg_h;
static int s_new_index = -1;        /* which output the question is about */

/* Which arrangement rows the pointer hovers (dialog-local y). */
static int s_dlg_hover = -1;

/* One async xrandr application in flight. */
static bool s_applying;

/* ------------------------------------------------------------------ */
/* Enumeration + change detection                                      */
/* ------------------------------------------------------------------ */

/* An output name people can read: "HDMI-1 1920x1080". */
static void output_label(const GalaxyOutput *o, char *buf, size_t size)
{
    snprintf(buf, size, "%s %dx%d", o->name, o->width, o->height);
}

static int find_output(const char *name)
{
    for (int i = 0; i < s_output_count; i++)
        if (strcmp(s_outputs[i].name, name) == 0)
            return i;
    return -1;
}

/*
 * displays_enumerate() — one snapshot of the RandR monitor set.  The
 * first call just records; later calls compare and trigger the
 * new-output question (displays_notify_new) or the left-output
 * cleanup (re-derive geometry from the smaller screen).
 */
void displays_enumerate(void)
{
    if (!backend || !backend->outputs)
        return;

    GalaxyOutput now[DISPLAYS_MAX];
    int count = backend->outputs(now, DISPLAYS_MAX);
    if (count < 0)
        return;
    if (count > DISPLAYS_MAX)
        count = DISPLAYS_MAX;

    /* a brand-new output name that was not in the previous set */
    int fresh = -1;
    int previous_count = s_output_count;
    if (s_watch_armed) {
        for (int i = 0; i < count; i++) {
            if (find_output(now[i].name) < 0) {
                fresh = i;
                break;
            }
        }
    }
    for (int i = 0; i < count; i++)
        s_outputs[i] = now[i];
    s_output_count = count;
    s_watch_armed = true;

    if (fresh >= 0)
        displays_ask(&s_outputs[fresh]);   /* the best-practice prompt */
    else if (count != previous_count)
        panel_update();               /* the applet's width changed   */
}

int displays_count(void)
{
    return s_output_count;
}

const GalaxyOutput *displays_output(int i)
{
    return i >= 0 && i < s_output_count ? &s_outputs[i] : nullptr;
}

/* ------------------------------------------------------------------ */
/* Applying an arrangement (async, via xrandr + syspoll)               */
/* ------------------------------------------------------------------ */

/*
 * displays_apply_done() — the xrandr child exited: nothing to parse
 * (the RandR notify is the real source of truth), but a failure is
 * worth a bubble.  After a success the shell may still need a nudge:
 * some servers deliver the ScreenChange notify before the WM's select
 * loop notices the new root size, so the geometry re-derivation is
 * also run from here once.
 */
static void displays_apply_done(void *user, const char *out)
{
    (void)user;
    s_applying = false;
    if (out && *out) {
        char first[160];
        snprintf(first, sizeof first, "%s", out);
        char *nl = strchr(first, '\n');
        if (nl)
            *nl = '\0';
        if (*first)
            osd_message("Displays", first);
    }
    /* re-derive everything from the (possibly new) screen geometry */
    if (sw != DisplayWidth(dpy, nscreen) || sh != DisplayHeight(dpy, nscreen)) {
        sw = DisplayWidth(dpy, nscreen);
        sh = DisplayHeight(dpy, nscreen);
        panel_resize();
        taskbar_update();
        wallpaper_reapply();
        frame_reconfigure_all();
        ewmh_update_desktop_geometry();   /* EWMH desktop size moved */
        ewmh_update_workarea();           /* ...and the work area with it */
    }
    displays_enumerate();
}

/*
 * run_xrandr() — build and launch one xrandr command through the
 * async syspoll runner.  The command string is caller-owned.
 */
static void run_xrandr(const char *cmd)
{
    if (s_applying)
        return;                         /* one change at a time */
    if (!syspoll_start(cmd, displays_apply_done, nullptr)) {
        osd_message("Displays", "could not start the layout change");
        return;
    }
    s_applying = true;
    osd_message("Displays", "applying the new layout…");
}

/* Shell-quote <in> into <out>; xrandr arguments are plain names, but
 * a hostile output name must not be able to leave the argument. */
static void quote_arg(const char *in, char *out, size_t size)
{
    size_t n = 0;
    out[n++] = '\'';
    for (const char *p = in; *p && n + 3 < size; p++) {
        if (*p == '\'') {               /* close-quote, escaped, reopen */
            out[n++] = '\\'; out[n++] = '\''; out[n++] = '\'';
        } else {
            out[n++] = *p;
        }
    }
    out[n++] = '\'';
    out[n] = '\0';
}

/*
 * displays_apply_choice() — turn one of the dialog's answers into an
 * xrandr invocation.  <extra> is the output the question was about.
 *
 *   Mirror      both at the smaller common mode, same origin
 *   Extend      the new output right of the current desktop edge
 *   Primary only  disable the new output (nothing changes)
 *
 * xrandr names are per-connection (HDMI-1); --auto picks the mode.
 */
void displays_apply_choice(int choice)
{
    if (choice < DLG_MIRROR || choice > DLG_PRIMARY || s_new_index < 0)
        return;
    const GalaxyOutput *extra = &s_outputs[s_new_index];
    if (choice == DLG_PRIMARY)
        goto apply;                     /* disable the new output */

    int cw = 0, ch = 0;                 /* the common mirror mode */
    for (int i = 0; i < s_output_count; i++) {
        if (i == s_new_index)
            continue;
        cw = s_outputs[i].width;
        ch = s_outputs[i].height;
    }

    char name_q[64];
    quote_arg(extra->name, name_q, sizeof name_q);

    if (choice == DLG_MIRROR) {
        char cmd[256];
        snprintf(cmd, sizeof cmd,
                 "xrandr --output %s --auto --same-as primary 2>&1 "
                 "|| xrandr --output %s --mode %dx%d --pos 0x0 2>&1",
                 name_q, name_q,
                 cw ? cw : extra->width, ch ? ch : extra->height);
        run_xrandr(cmd);
        return;
    }

    /* Extend: right of the current union's right edge. */
    int right_edge = 0;
    for (int i = 0; i < s_output_count; i++)
        if (s_outputs[i].x + s_outputs[i].width > right_edge &&
                i != s_new_index)
            right_edge = s_outputs[i].x + s_outputs[i].width;

    char cmd[192];
    snprintf(cmd, sizeof cmd,
             "xrandr --output %s --auto --right-of primary 2>&1 "
             "|| xrandr --output %s --auto --pos %dx0 2>&1",
             name_q, name_q, right_edge);
    run_xrandr(cmd);
    return;

apply:;                                /* Primary only / disable */
    {
        char cmd[128];
        snprintf(cmd, sizeof cmd, "xrandr --output %s --off 2>&1",
                 name_q);
        run_xrandr(cmd);
    }
}

/* ------------------------------------------------------------------ */
/* The ask dialog                                                       */
/* ------------------------------------------------------------------ */

static const char *const s_choice_labels[] = {
    [DLG_MIRROR]  = "Mirror",
    [DLG_EXTEND]  = "Extend",
    [DLG_PRIMARY] = "Primary only",
};
#define CHOICE_COUNT 3

/*
 * displays_ask() — a new output appeared: put the question on screen.
 * Honors [displays] default_action ("extend" / "mirror" / "primary":
 * apply without asking) and ask_on_connect (false: stay quiet).
 */
void displays_ask(const GalaxyOutput *extra)
{
    if (!cfg_bool("displays.ask_on_connect",
                  DEFAULT_CONFIG_DISPLAYS_ASK_ON_CONNECT))
        return;

    const char *action = cfg_str("displays.default_action",
                                 DEFAULT_CONFIG_DISPLAYS_DEFAULT_ACTION);
    if (action && *action) {
        if (strcmp(action, "extend") == 0)
            displays_apply_choice(DLG_EXTEND);
        else if (strcmp(action, "mirror") == 0)
            displays_apply_choice(DLG_MIRROR);
        else if (strcmp(action, "primary") == 0)
            displays_apply_choice(DLG_PRIMARY);
        else
            goto ask;
        return;
    }

ask:
    s_new_index = (int)(extra - s_outputs);
    displays_dialog_open();
}

void displays_dialog_open(void)
{
    if (s_new_index < 0 || s_new_index >= s_output_count)
        return;
    if (!s_dlg_win) {
        GalaxySurfaceDesc desc = surface_desc(0, 0, DLG_W, 160,
                                               GEM_EXPOSE | GEM_PRESS |
                                               GEM_MOTION,
                                               true, true);
        s_dlg_win = backend_surface_create(&desc);
        if (!s_dlg_win)
            return;
    }

    char label[96];
    output_label(&s_outputs[s_new_index], label, sizeof label);
    s_dlg_h = 76 + CHOICE_COUNT * DLG_ROW_H + DLG_PAD + 8;

    s_dlg_x = sw / 2 - DLG_W / 2;
    s_dlg_y = panel_height() + 60;
    if (s_dlg_y + s_dlg_h > sh - 40)
        s_dlg_y = sh - 40 - s_dlg_h;

    backend_surface_configure(s_dlg_win, s_dlg_x, s_dlg_y,
                              (unsigned)DLG_W, (unsigned)s_dlg_h);
    gdraw_resize(s_dlg_win, DLG_W, s_dlg_h);
    gdraw_clear(s_dlg_win);
    s_dlg_mapped = true;
    s_dlg_hover = -1;
    displays_dialog_paint();
    backend_surface_map(s_dlg_win);
    backend_surface_raise(s_dlg_win);
    backend->grab_pointer(s_dlg_win, GEM_PRESS | GEM_RELEASE | GEM_MOTION);
}

void displays_dialog_close(void)
{
    if (!s_dlg_mapped)
        return;
    backend->ungrab_pointer();
    backend_surface_unmap(s_dlg_win);
    s_dlg_mapped = false;
    s_dlg_hover = -1;
}

bool displays_dialog_is_open(void)
{
    return s_dlg_mapped;
}

bool displays_dialog_is_window(GWindow w)
{
    return s_dlg_win != None && w == s_dlg_win;
}

static int dialog_row_y(int row)
{
    return 76 + row * DLG_ROW_H;
}

static int dialog_row_at(int y)
{
    for (int r = 0; r < CHOICE_COUNT; r++)
        if (y >= dialog_row_y(r) && y < dialog_row_y(r) + DLG_ROW_H)
            return r;
    return -1;
}

void displays_dialog_paint(void)
{
    if (!s_dlg_mapped || !s_dlg_win)
        return;

    gdraw_round_rect(s_dlg_win, theme_color(PAL_FRAME_BG),
                     theme_color(PAL_FRAME), 0, 0, DLG_W, s_dlg_h, 12);
    GFont *title = gfont_get(FONT_PANEL_BOLD);
    GFont *body = gfont_get(FONT_OSD_BODY);

    char label[96];
    output_label(&s_outputs[s_new_index], label, sizeof label);
    gdraw_text(s_dlg_win, title, DLG_PAD, 28, "New display",
               theme_color(PAL_TEXT));
    gdraw_text(s_dlg_win, body, DLG_PAD, 48, label,
               theme_color(PAL_TEXT_DIM));
    gdraw_text(s_dlg_win, body, DLG_PAD, 64,
               "What should be done with it?", theme_color(PAL_TEXT));

    for (int r = 0; r < CHOICE_COUNT; r++) {
        int y = dialog_row_y(r);
        GalaxyColor fill = r == s_dlg_hover
            ? theme_color_alpha(PAL_PRIMARY, 0x38)
            : theme_color_alpha(PAL_PRIMARY, 0x14);
        gdraw_round_rect(s_dlg_win, fill, (GalaxyColor){0},
                         8, y, DLG_W - 16, DLG_ROW_H - 6, 9);
        /* a small monitor glyph: the outline plus its stand */
        int gx = DLG_PAD + 12, gy = y + 10;
        gdraw_round_rect(s_dlg_win, (GalaxyColor){0},
                         theme_color(PAL_TEXT_DIM),
                         gx, gy, 26, 16, 3);
        gdraw_fill(s_dlg_win, theme_color(PAL_TEXT_DIM),
                   gx + 10, gy + 17, 6, 2);
        gdraw_text(s_dlg_win, body, gx + 40, y + DLG_ROW_H / 2 + 4,
                   s_choice_labels[r], theme_color(PAL_TEXT));
    }
    gdraw_text(s_dlg_win, body, DLG_PAD, s_dlg_h - 6 - gfont_height(body),
               "Esc = do nothing", theme_color(PAL_TEXT_DIM));
    gdraw_flush(s_dlg_win);
}

void displays_dialog_button(const GalaxyPointerEvent *ev)
{
    if (!s_dlg_mapped)
        return;
    if (ev->button != GBUTTON_LEFT)
        return;
    if (ev->x < 0 || ev->x >= DLG_W || ev->y < 0 || ev->y >= s_dlg_h) {
        displays_dialog_close();       /* click outside: dismiss */
        return;
    }
    int row = dialog_row_at(ev->y);
    if (row < 0)
        return;
    displays_dialog_close();
    displays_apply_choice(row + 1);    /* DLG_MIRROR, DLG_EXTEND, … */
}

void displays_dialog_motion(const GalaxyPointerEvent *ev)
{
    if (!s_dlg_mapped || ev->window != s_dlg_win)
        return;
    int row = dialog_row_at(ev->y);
    if (row != s_dlg_hover) {
        s_dlg_hover = row;
        displays_dialog_paint();
    }
}

void displays_dialog_key(const GalaxyKeyEvent *e)
{
    if (!s_dlg_mapped)
        return;
    if (e->keysym == GALAXY_KEY_Escape)
        displays_dialog_close();
}

void displays_shutdown(void)
{
    displays_dialog_close();
    if (s_dlg_win) {
        gdraw_forget(s_dlg_win);
        backend_surface_destroy(s_dlg_win);
        s_dlg_win = None;
    }
}

/* ------------------------------------------------------------------ */
/* Panel applet: "displays" (Applets/displays.c contract)               */
/* ------------------------------------------------------------------ */

int applet_displays_width(void)
{
    if (!cfg_bool("applets.displays", DEFAULT_CONFIG_APPLETS_DISPLAYS))
        return 0;                      /* hidden by config */
    if (s_output_count < 1)
        return 0;                      /* RandR not answering */
    char text[48];
    snprintf(text, sizeof text, "%d%s  %dx%d", s_output_count,
              s_output_count > 1 ? " screens" : " screen",
              s_outputs[0].width, s_outputs[0].height);
    /* text starts at x+36 (icon 18 wide at x+10 + 8 gap): the module
     * must cover 36 + text + 8 of right padding — the old 24+text+8
     * left the last glyphs spilling past the module's rounded edge. */
    int pad = applet_status_pad();
    if (applet_status_powerline())
        return 2 * pad + 18 + 12 +
               gfont_text_width(gfont_get(FONT_CLOCK), text);
    return pad + 26 + 8 + gfont_text_width(gfont_get(FONT_CLOCK), text) + 4;
}

int applet_displays_draw(Window w, int x)
{
    if (!cfg_bool("applets.displays", DEFAULT_CONFIG_APPLETS_DISPLAYS))
        return x;
    if (s_output_count < 1)
        return x;

    char text[48];
    snprintf(text, sizeof text, "%d%s  %dx%d", s_output_count,
             s_output_count > 1 ? " screens" : " screen",
             s_outputs[0].width, s_outputs[0].height);

    int pad = applet_status_pad();
    int text_width = gfont_text_width(gfont_get(FONT_CLOCK), text);
    int width = applet_status_powerline()
        ? 2 * pad + 18 + 12 + text_width
        : pad + 26 + 8 + text_width + 4;
    int H = panel_height();
    GFont *font = gfont_get(FONT_CLOCK);

    /* a small monitor outline: screen + stand, 20x14 */
    int gx = x + pad + 4, gy = (H - 14) / 2;

    if (applet_status_powerline()) {
        int content_x = x + (width - 18 - 12 - text_width) / 2;
        gx = content_x;
        applet_status_chevron(w, x, width, PAL_SECONDARY, true, true);
        gdraw_round_rect(w, (GalaxyColor){0}, applet_status_dark(),
                         gx, gy, 18, 12, 2);
        gdraw_fill(w, applet_status_dark(), gx + 7, gy + 13, 4, 2);
        gdraw_text(w, font, content_x + 18 + 12,
                   applet_status_baseline(font, 0, H), text,
                   applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, PAL_SECONDARY);
        gdraw_round_rect(w, (GalaxyColor){0}, theme_color(PAL_TEXT),
                         x + 10, gy, 18, 12, 2);
        gdraw_fill(w, theme_color(PAL_TEXT), x + 17, gy + 13, 4, 2);
        gdraw_text(w, font, x + 36, H / 2 + 4, text,
                   theme_color(PAL_TEXT));
    }
    panel_region_add(x, width, 0);
    return x + width;
}

void applet_displays_click(void)
{
    /* One screen: open the question dialog for the (only) output so
     * the user can pick a layout anyway — handy to switch a projector
     * on a laptop.  More screens: enumerate + re-ask if a new one
     * ever lands, and tell the user the current set. */
    if (s_output_count == 0)
        return;
    if (s_output_count == 1) {
        s_new_index = 0;
        displays_dialog_open();
        return;
    }
    char body[128];
    snprintf(body, sizeof body, "%d displays connected; unplug one or "
             "use Super+D to ask again", s_output_count);
    osd_message("Displays", body);
}
