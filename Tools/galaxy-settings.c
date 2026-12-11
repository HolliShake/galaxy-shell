/*
 * galaxy-settings.c — standalone opener for the shell's Settings GUI
 * (Tools/).
 *
 * A freedesktop.org menu entry (Data/galaxyshell-settings.desktop)
 * points at this binary.  It talks to the running shell the same way
 * pagers talk to any EWMH window manager: a _GALAXY_COMMAND
 * ClientMessage on the root window, which the X server delivers
 * straight to the WM (the client that selected SubstructureRedirect).
 * The shell reacts by toggling its in-shell Settings GUI — the same
 * window Super+S opens.
 *
 * Why not fake a Super+S keypress?  Synthetic key events sent with
 * XSendEvent never trigger passive key grabs and are only seen by
 * clients that selected KeyPressMask on the root — input routing on
 * real desktops (focus, other grab owners, XWayland) can swallow
 * them, so the dialog simply never appeared.  A root ClientMessage
 * has none of those failure modes.
 *
 * Diagnostics: exits 1 with a human-readable reason when the display
 * is unreachable or no window manager is running (the Settings GUI
 * lives inside the GalaxyShell process, so the shell must be up).
 */
#define _POSIX_C_SOURCE 200809L
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* command ids — keep in sync with ewmh_client_message() in Window/ewmh.c */
#define GALAXY_CMD_SETTINGS 0L
#define GALAXY_CMD_LAUNCHER 1L

static int wm_is_running(Display *d, Window root)
{
    Atom check = XInternAtom(d, "_NET_SUPPORTING_WM_CHECK", False);
    Atom type;
    int fmt;
    unsigned long n, left;
    unsigned char *prop = NULL;

    /* any EWMH WM publishes this root property; its absence means
     * there is no window manager on this display at all */
    if (XGetWindowProperty(d, root, check, 0, 1, False, XA_WINDOW,
                           &type, &fmt, &n, &left, &prop) != Success)
        return 0;
    int ok = (prop != NULL && n > 0);
    XFree(prop);
    return ok;
}

int main(int argc, char **argv)
{
    const char *dpy_name = getenv("DISPLAY");
    Display *d = XOpenDisplay(NULL);
    if (!d) {
        fprintf(stderr, "galaxy-settings: cannot open display %s\n",
                dpy_name && *dpy_name ? dpy_name : "(DISPLAY is unset)");
        return 1;
    }
    Window root = DefaultRootWindow(d);

    if (!wm_is_running(d, root)) {
        fprintf(stderr,
                "galaxy-settings: no window manager is running on %s.\n"
                "  The Settings GUI lives inside the GalaxyShell process —\n"
                "  start it first (./galaxy), then run galaxy-settings.\n",
                DisplayString(d));
        XCloseDisplay(d);
        return 1;
    }

    /* optional second argument selects the launcher instead */
    long cmd = GALAXY_CMD_SETTINGS;
    if (argc > 1 && strcmp(argv[1], "--launcher") == 0)
        cmd = GALAXY_CMD_LAUNCHER;

    XClientMessageEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type         = ClientMessage;
    ev.display      = d;
    ev.window       = root;
    ev.message_type = XInternAtom(d, "_GALAXY_COMMAND", False);
    ev.format       = 32;
    ev.data.l[0]    = cmd;

    /* The delivery rule for SendEvent'd ClientMessages on a window the
     * sender does not own: the event_mask names the bits the receiving
     * client must have selected — the shell (as WM) selects
     * SubstructureNotifyMask on the root.  An empty mask reaches no
     * client at all.  Same convention wmctrl and the EWMH pagers use. */
    XSendEvent(d, root, False, SubstructureNotifyMask, (XEvent *)&ev);
    XFlush(d);
    XCloseDisplay(d);
    return 0;
}
