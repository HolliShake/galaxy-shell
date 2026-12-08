/*
 * session_menu.c — the panel dropdown for sleep, logout and shutdown.
 */
#include "galaxy/galaxy.h"
#include "../Icons/internal/icons.h"

#define SESSION_MENU_W 228
#define SESSION_MENU_H 156
#define SESSION_STATUS_MARKER "\n__GALAXY_SESSION_STATUS="

typedef enum {
    SESSION_ACTION_NONE,
    SESSION_ACTION_SLEEP,
    SESSION_ACTION_LOGOUT,
    SESSION_ACTION_SHUTDOWN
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
    default: return "";
    }
}

static void draw_action_icon(Window w, SessionAction action, int x, int y,
                             int size, XRenderColor color)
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
    default:
        break;
    }
}

static void draw_action_icon_badge(Window w, SessionAction action, int x, int y,
                                   int badge_size, int icon_size,
                                   XRenderColor icon_color)
{
    XRenderColor background = action == SESSION_ACTION_SHUTDOWN
        ? pal_alpha(PAL_DANGER, 0x30)
        : pal_alpha(PAL_PRIMARY, 0x28);
    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, w)) {
        galaxy_cairo_fill_rounded(canvas.context, background, x, y,
                                  badge_size, badge_size, badge_size / 4);
        galaxy_cairo_end(&canvas);
    }
    int inset = (badge_size - icon_size) / 2;
    draw_action_icon(w, action, x + inset, y + inset, icon_size, icon_color);
}

static void draw_centered(Window w, XftFont *font, const char *text,
                          int x, int y, int width, XRenderColor color)
{
    int text_x = x + (width - text_width(font, text)) / 2;
    draw_text(w, font, text_x, y, text, color);
}

static void session_menu_paint(void)
{
    if (!s_mapped)
        return;

    win_rounded(s_window, pal(PAL_FRAME_BG), pal(PAL_FRAME),
                0, 0, SESSION_MENU_W, SESSION_MENU_H, 12);
    XftFont *title_font = font_get(FONT_PANEL_BOLD);
    XftFont *body_font = font_get(FONT_OSD_BODY);

    if (!s_confirm) {
        draw_text(s_window, title_font, 16, 25, "Session", pal(PAL_TEXT));
        const SessionAction actions[] = {
            SESSION_ACTION_SLEEP, SESSION_ACTION_LOGOUT,
            SESSION_ACTION_SHUTDOWN
        };
        for (int i = 0; i < 3; i++) {
            int y = 37 + i * 36;
            XRenderColor accent = actions[i] == SESSION_ACTION_SHUTDOWN
                ? pal_alpha(PAL_DANGER, 0x20)
                : pal_alpha(PAL_PRIMARY, 0x14);
            GalaxyCairo canvas;
            if (galaxy_cairo_begin(&canvas, s_window)) {
                galaxy_cairo_fill_rounded(canvas.context, accent, 10, y,
                                          SESSION_MENU_W - 20, 30, 9);
                galaxy_cairo_end(&canvas);
            }
            XRenderColor icon_color = actions[i] == SESSION_ACTION_SHUTDOWN
                ? pal(PAL_DANGER) : pal(PAL_TEXT);
            draw_action_icon_badge(s_window, actions[i], 15, y + 4,
                                   22, 16, icon_color);
            draw_text(s_window, body_font, 46, y + 20,
                      action_label(actions[i]), pal(PAL_TEXT));
        }
        return;
    }

    SessionAction action = (SessionAction)s_confirm;
    char prompt[64];
    snprintf(prompt, sizeof prompt, "Confirm %s?", action_label(action));
    XRenderColor icon_color = action == SESSION_ACTION_SHUTDOWN
        ? pal(PAL_DANGER) : pal(PAL_TEXT);
    draw_action_icon_badge(s_window, action, 14, 8, 26, 16, icon_color);
    draw_text(s_window, title_font, 48, 28, prompt, pal(PAL_TEXT));
    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, s_window)) {
        galaxy_cairo_fill_rounded(canvas.context, pal(PAL_PANEL),
                                  10, 72, 96, 34, 9);
        galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_FRAME),
                                    10, 72, 96, 34, 9, 1);
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal_alpha(PAL_DANGER, 0x35),
                                  118, 72, 100, 34, 9);
        galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_DANGER),
                                    118, 72, 100, 34, 9, 1);
        galaxy_cairo_end(&canvas);
    }
    draw_centered(s_window, body_font, "Cancel", 10, 94, 96,
                  pal(PAL_TEXT));
    draw_centered(s_window, body_font, action_label(action),
                  118, 94, 100, pal(PAL_TEXT));
}

static void session_menu_close(void)
{
    if (!s_mapped)
        return;
    XUngrabPointer(dpy, CurrentTime);
    XUnmapWindow(dpy, s_window);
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
        XSetWindowAttributes attrs;
        attrs.override_redirect = True;
        attrs.event_mask = ExposureMask | ButtonPressMask;
        attrs.background_pixmap = None;
        attrs.colormap = g_argb_cmap;
        attrs.border_pixel = 0;
        if (g_composite && g_have_argb) {
            s_window = XCreateWindow(dpy, root, 0, 0,
                    SESSION_MENU_W, SESSION_MENU_H, 0, 32, InputOutput,
                    g_argb_visual,
                    CWEventMask | CWBackPixmap | CWOverrideRedirect |
                    CWColormap | CWBorderPixel, &attrs);
        } else {
            s_window = XCreateWindow(dpy, root, 0, 0,
                    SESSION_MENU_W, SESSION_MENU_H, 0, CopyFromParent,
                    InputOutput, CopyFromParent,
                    CWEventMask | CWBackPixmap | CWOverrideRedirect, &attrs);
        }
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
    XMoveWindow(dpy, s_window, x, y);
    XMapRaised(dpy, s_window);
    s_mapped = true;
    s_confirm = SESSION_ACTION_NONE;

    int grab = XGrabPointer(dpy, s_window, False,
            ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
            GrabModeAsync, GrabModeAsync, None, None, CurrentTime);
    if (grab != GrabSuccess) {
        XUnmapWindow(dpy, s_window);
        s_mapped = false;
        fprintf(stderr, GALAXY_NAME ": session menu pointer grab failed (%d)\n",
                grab);
        return;
    }
    session_menu_paint();
}

bool session_menu_is_window(Window window)
{
    return s_window != None && window == s_window;
}

void session_menu_button(XButtonEvent *event)
{
    if (!s_mapped || event->type != ButtonPress)
        return;
    if (event->button != Button1) {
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

    if (event->y < 37 || event->y >= 145)
        return;
    int row = (event->y - 37) / 36;
    if (row < 0 || row > 2)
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

void session_menu_expose(Window window)
{
    if (window == s_window)
        session_menu_paint();
}

void session_menu_shutdown(void)
{
    if (!s_window)
        return;
    if (s_mapped)
        XUngrabPointer(dpy, CurrentTime);
    XUnmapWindow(dpy, s_window);
    galaxy_cairo_forget(s_window);
    XDestroyWindow(dpy, s_window);
    s_window = None;
    s_mapped = false;
}
