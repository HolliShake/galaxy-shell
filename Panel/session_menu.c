/*
 * session_menu.c — the panel dropdown for session actions.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include "../Icons/internal/icons.h"

#define SESSION_MENU_W 228
#define SESSION_MENU_H 192
#define SESSION_STATUS_MARKER "\n__GALAXY_SESSION_STATUS="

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

    gdraw_round_rect(s_window, theme_color(PAL_FRAME_BG),
                     theme_color(PAL_FRAME),
                     0, 0, SESSION_MENU_W, SESSION_MENU_H, 12);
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
                             10, y, SESSION_MENU_W - 20, 30, 9);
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
                     10, 72, 96, 34, 9);
    gdraw_round_rect(s_window, theme_color_alpha(PAL_DANGER, 0x35),
                     theme_color(PAL_DANGER), 118, 72, 100, 34, 9);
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
    backend_surface_unmap(s_window);
    s_mapped = false;
    s_confirm = SESSION_ACTION_NONE;
}

static void session_action_done(void *user, const char *output)
{
    (void)user;
    const char *marker = strstr(output, SESSION_STATUS_MARKER);
    if (!marker) {
        if (*output) {
            fprintf(stderr, GALAXY_NAME ": session action output: %s\n", output);
            osd_message("Session action failed", output);
        } else {
            fprintf(stderr, GALAXY_NAME
                    ": session action ended without a status result\n");
            osd_message("Session action failed", "No result was returned");
        }
        return;
    }

    char *end = nullptr;
    long status = strtol(marker + strlen(SESSION_STATUS_MARKER), &end, 10);
    if (end == marker + strlen(SESSION_STATUS_MARKER)) {
        fprintf(stderr, GALAXY_NAME ": could not parse session action status\n");
        osd_message("Session action failed", "Could not read the command result");
        return;
    }
    if (status == 0)
        return;

    char details[144];
    size_t length = (size_t)(marker - output);
    if (length >= sizeof details)
        length = sizeof details - 1;
    memcpy(details, output, length);
    while (length && (details[length - 1] == '\n' ||
                      details[length - 1] == '\r'))
        length--;
    details[length] = '\0';
    if (!details[0])
        snprintf(details, sizeof details, "Command exited with status %ld", status);
    fprintf(stderr, GALAXY_NAME ": session action failed: %s\n", details);
    osd_message("Session action failed", details);
}

static void run_action(SessionAction action)
{
    const char *command = nullptr;
    if (action == SESSION_ACTION_SLEEP) {
        command = "systemctl suspend";
    } else if (action == SESSION_ACTION_SHUTDOWN) {
        command = "systemctl poweroff";
    } else if (action == SESSION_ACTION_RESTART) {
        command = "systemctl reboot";
    } else if (action == SESSION_ACTION_LOGOUT) {
        const char *session_id = getenv("XDG_SESSION_ID");
        if (!session_id || !*session_id) {
            osd_message("Logout unavailable",
                        "No login session ID is available");
            return;
        }
        command = "loginctl terminate-session \"$XDG_SESSION_ID\"";
    } else {
        return;
    }

    char wrapped[320];
    int written = snprintf(wrapped, sizeof wrapped,
            "%s 2>&1; result=$?; printf '%s%%d\\n' \"$result\"",
            command, SESSION_STATUS_MARKER);
    if (written < 0 || (size_t)written >= sizeof wrapped) {
        osd_message("Session action failed", "Could not prepare the command");
        return;
    }
    if (!syspoll_start(wrapped, session_action_done, nullptr))
        osd_message("Session action failed", "Could not start the request");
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
    XMapRaised(dpy, s_window);
    s_mapped = true;
    s_confirm = SESSION_ACTION_NONE;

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
    if (action == SESSION_ACTION_SLEEP) {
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
