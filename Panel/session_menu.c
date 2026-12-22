/*
 * session_menu.c — the panel dropdown for session actions.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include "../Icons/internal/icons.h"

#define SESSION_MENU_W 228
#define SESSION_MENU_H 192

typedef enum {
    SESSION_ACTION_NONE,
    SESSION_ACTION_SLEEP,
    SESSION_ACTION_LOGOUT,
    SESSION_ACTION_SHUTDOWN,
    SESSION_ACTION_RESTART
} SessionAction;

static Window s_window;
static bool s_mapped;
static int s_confirm;

static const char *action_label(SessionAction action)
{
    switch (action) {
    case SESSION_ACTION_SLEEP: return "Sleep";
    case SESSION_ACTION_LOGOUT: return "Log out";
    case SESSION_ACTION_SHUTDOWN: return "Shut down";
    case SESSION_ACTION_RESTART: return "Restart";
    default: return "";
    }
}

static void draw_action_icon(Window w, SessionAction action, int x, int y,
                             int size, GalaxyColor color)
{
    switch (action) {
    case SESSION_ACTION_SLEEP:
        icon_sleep_draw(w, x, y, size, color);
        break;
    case SESSION_ACTION_LOGOUT:
        icon_logout_draw(w, x, y, size, color);
        break;
    case SESSION_ACTION_SHUTDOWN:
        icon_shutdown_draw(w, x, y, size, color);
        break;
    case SESSION_ACTION_RESTART:
        icon_restart_draw(w, x, y, size, color);
        break;
    default:
        break;
    }
}

static void draw_action_icon_badge(Window w, SessionAction action, int x, int y,
                                   int badge_size, int icon_size,
                                   GalaxyColor icon_color)
{
    GalaxyColor background = action == SESSION_ACTION_SHUTDOWN
        ? theme_color_alpha(PAL_DANGER, 0x30)
        : theme_color_alpha(PAL_PRIMARY, 0x28);
    gdraw_round_rect(w, background, (GalaxyColor){0},
                     x, y, badge_size, badge_size, badge_size / 4);
    int inset = (badge_size - icon_size) / 2;
    draw_action_icon(w, action, x + inset, y + inset, icon_size, icon_color);
}

static void draw_centered(Window w, GFont *font, const char *text,
                          int x, int y, int width, GalaxyColor color)
{
    int text_x = x + (width - gfont_text_width(font, text)) / 2;
    gdraw_text(w, font, text_x, y, text, color);
}

static void session_menu_paint(void)
{
    if (!s_mapped)
        return;

    /* frost-glass card with a softer 16 px corner — the same styling
     * as the notification center and calendar (one visual language
     * for every popover, this round's [4] polish) — now painted with
     * the UNIFIED glass veil: the sheet's panel colour at the one
     * shared 0xb4 level, so the frost reads at the same strength as
     * the bar, the dock and every other glass surface. */
    gdraw_round_rect(s_window, theme_glass_veil(),
                     theme_color_alpha(PAL_FRAME, 0x80),
                     0, 0, SESSION_MENU_W, SESSION_MENU_H, 16);
    GFont *title_font = gfont_get(FONT_PANEL_BOLD);
    GFont *body_font = gfont_get(FONT_OSD_BODY);

    if (!s_confirm) {
        gdraw_text(s_window, title_font, 16, 25, "Session",
                   theme_color(PAL_TEXT));
        const SessionAction actions[] = {
            SESSION_ACTION_SLEEP, SESSION_ACTION_LOGOUT,
            SESSION_ACTION_SHUTDOWN, SESSION_ACTION_RESTART
        };
        for (int i = 0; i < 4; i++) {
            int y = 37 + i * 36;
            GalaxyColor accent = actions[i] == SESSION_ACTION_SHUTDOWN
                ? theme_color_alpha(PAL_DANGER, 0x20)
                : theme_color_alpha(PAL_PRIMARY, 0x14);
            gdraw_round_rect(s_window, accent, (GalaxyColor){0},
                             10, y, SESSION_MENU_W - 20, 30, 10);
            GalaxyColor icon_color = actions[i] == SESSION_ACTION_SHUTDOWN
                ? theme_color(PAL_DANGER) : theme_color(PAL_TEXT);
            draw_action_icon_badge(s_window, actions[i], 15, y + 4,
                                   22, 16, icon_color);
            gdraw_text(s_window, body_font, 46, y + 20,
                       action_label(actions[i]), theme_color(PAL_TEXT));
        }
        gdraw_flush(s_window);
        return;
    }

    SessionAction action = (SessionAction)s_confirm;
    char prompt[64];
    snprintf(prompt, sizeof prompt, "Confirm %s?", action_label(action));
    GalaxyColor icon_color = action == SESSION_ACTION_SHUTDOWN
        ? theme_color(PAL_DANGER) : theme_color(PAL_TEXT);
    draw_action_icon_badge(s_window, action, 14, 8, 26, 16, icon_color);
    gdraw_text(s_window, title_font, 48, 28, prompt, theme_color(PAL_TEXT));
    gdraw_round_rect(s_window, theme_color(PAL_PANEL), theme_color(PAL_FRAME),
                     10, 72, 96, 34, 10);
    gdraw_round_rect(s_window, theme_color_alpha(PAL_DANGER, 0x35),
                     theme_color(PAL_DANGER), 118, 72, 100, 34, 10);
    draw_centered(s_window, body_font, "Cancel", 10, 94, 96,
                  theme_color(PAL_TEXT));
    draw_centered(s_window, body_font, action_label(action),
                  118, 94, 100, theme_color(PAL_TEXT));
    gdraw_flush(s_window);
}

static void session_menu_close(void)
{
    if (!s_mapped)
        return;
    backend->ungrab_pointer();
    compositor_clear_glass(s_window);     /* drop the frosted backdrop */
    backend_surface_unmap(s_window);
    s_mapped = false;
    s_confirm = SESSION_ACTION_NONE;
}

/*
 * session_menu_done() — the logind result of one of the menu's
 * actions: on failure, keep the OSD error reporting the old
 * shelling-out path had (the message text is what logind or the
 * legacy fallback command reported).
 */
static void session_menu_done(void *user, bool ok, const char *message)
{
    (void)user;
    if (ok)
        return;
    const char *text = (message && *message) ? message
                       : "No result was returned";
    fprintf(stderr, GALAXY_NAME ": session action failed: %s\n", text);
    osd_message("Session action failed", text);
}

/*
 * run_action() — execute one confirmed session action through the
 * logind D-Bus client (Common/logind.c): Suspend/PowerOff/Reboot are
 * Manager calls, Log out is TerminateSession; without login1 it all
 * falls back to the async systemctl commands transparently, with the
 * same completion callback and OSD error reporting.
 */
static void run_action(SessionAction action)
{
    switch (action) {
    case SESSION_ACTION_SLEEP:
        logind_suspend(session_menu_done, nullptr);
        return;
    case SESSION_ACTION_LOGOUT:
        logind_logout(session_menu_done, nullptr);
        return;
    case SESSION_ACTION_SHUTDOWN:
        logind_poweroff(session_menu_done, nullptr);
        return;
    case SESSION_ACTION_RESTART:
        logind_reboot(session_menu_done, nullptr);
        return;
    default:
        return;
    }
}

void session_menu_toggle(int anchor_x, int anchor_w)
{
    if (s_mapped) {
        session_menu_close();
        return;
    }
    if (!s_window) {
        GalaxySurfaceDesc desc = surface_desc(0, 0, SESSION_MENU_W,
                                               SESSION_MENU_H,
                                               GEM_EXPOSE | GEM_PRESS,
                                               true, true);
        s_window = backend_surface_create(&desc);
    }

    int x = anchor_x + anchor_w - SESSION_MENU_W;
    if (x + SESSION_MENU_W > sw - 8)
        x = sw - SESSION_MENU_W - 8;
    if (x < 8)
        x = 8;
    int y = panel_height() + 4;
    if (y + SESSION_MENU_H > sh - 8)
        y = sh - SESSION_MENU_H - 8;
    if (y < 8)
        y = 8;
    backend_surface_move(s_window, x, y);
    backend_surface_raise(s_window);
    /* the frosted backdrop (macOS/Hyprland glass) behind the menu,
     * clipped to the menu's own 16 px corner radius */
    if (g_composite && g_have_argb)
        compositor_set_glass_radius(s_window, x, y, SESSION_MENU_W,
                                     SESSION_MENU_H, 16);
    backend_surface_map(s_window);
    s_mapped = true;
    s_confirm = SESSION_ACTION_NONE;
    /* open animation: materialize like a macOS popover */
    if (g_composite)
        compositor_fade_in(s_window, 0.0, 1.0);

    bool grab = backend->grab_pointer(s_window,
                                       GEM_PRESS | GEM_RELEASE | GEM_MOTION);
    if (!grab) {
        backend_surface_unmap(s_window);
        s_mapped = false;
        fprintf(stderr, GALAXY_NAME ": session menu pointer grab failed (%d)\n",
                grab);
        return;
    }
    session_menu_paint();
}

bool session_menu_is_window(GWindow window)
{
    return s_window != None && window == s_window;
}

void session_menu_button(const GalaxyPointerEvent *event)
{
    if (!s_mapped)
        return;
    if (event->button != GBUTTON_LEFT) {
        if (event->x < 0 || event->x >= SESSION_MENU_W ||
                event->y < 0 || event->y >= SESSION_MENU_H)
            session_menu_close();
        return;
    }
    if (event->x < 0 || event->x >= SESSION_MENU_W ||
            event->y < 0 || event->y >= SESSION_MENU_H) {
        session_menu_close();
        return;
    }

    if (s_confirm) {
        if (event->y >= 72 && event->y < 106) {
            SessionAction action = (SessionAction)s_confirm;
            if (event->x >= 118) {
                session_menu_close();
                run_action(action);
            } else {
                s_confirm = SESSION_ACTION_NONE;
                session_menu_paint();
            }
        }
        return;
    }

    if (event->y < 37 || event->y >= 181)
        return;
    int row = (event->y - 37) / 36;
    if (row < 0 || row > 3)
        return;
    SessionAction action = (SessionAction)(SESSION_ACTION_SLEEP + row);
    /* session.confirm (Settings → Idle & power) gates the confirm step:
     * when it is off, every action — shutdown and restart included —
     * runs immediately on click, exactly like Sleep always has. */
    if (action == SESSION_ACTION_SLEEP || !cfg_bool("session.confirm", true)) {
        session_menu_close();
        run_action(action);
    } else {
        s_confirm = action;
        session_menu_paint();
    }
}

void session_menu_expose(GWindow window)
{
    if (window == s_window)
        session_menu_paint();
}

void session_menu_shutdown(void)
{
    if (!s_window)
        return;
    if (s_mapped)
        backend->ungrab_pointer();
    backend_surface_unmap(s_window);
    gdraw_forget(s_window);
    backend_surface_destroy(s_window);
    s_window = None;
    s_mapped = false;
}
