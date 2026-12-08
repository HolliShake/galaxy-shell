/*
 * galaxy-test.c — GalaxyShell test harness (tools/): opens sample
 * clients, and can drive the shell remotely via synthetic key events
 * and EWMH messages (used by tests/smoke.sh to capture screenshots of
 * every feature).
 *
 * Every mode is a one-shot command except the default (no arguments),
 * which opens three sample clients with distinct titles/colors and
 * stays alive until the WM deletes them.
 *
 * Usage:
 *   galaxy-test                 open three sample clients and stay alive
 *   galaxy-test --ws N          switch to workspace N (EWMH message)
 *   galaxy-test --launch        send Super+Space (open the launcher)
 *   galaxy-test --type TEXT     type TEXT into the launcher
 *   galaxy-test --enter         send Return (launch selected launcher row)
 *   galaxy-test --esc           send Escape
 *   galaxy-test --close         send Super+Q (close focused window)
 *   galaxy-test --minimize      send Super+I (minimize focused window)
 *   galaxy-test --click-panel X Y    click the panel at (X, Y)
 *   galaxy-test --click-taskbar X Y  click the taskbar at (X, Y)
 *   galaxy-test --state         print _NET client list / desktop state
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

/*
 * send_key() — deliver one synthetic KeyPress to the root window with
 * modifier mask <state> (0 for plain keys, Mod4Mask for Super chords).
 * The shell's root grabs pick these up; a 30 ms gap between keys (the
 * caller sleeps) mimics human typing so the launcher animates.
 */
/*
 * ignore_xerror() — the --state probe below reads WM_STATE off every
 * window in _NET_CLIENT_LIST; when a client died between the list
 * being published and our probe, that read raises BadWindow.  It is
 * expected and must not abort the dump: answer 0 and carry on.
 */
static int ignore_xerror(Display *d, XErrorEvent *e)
{
    (void)d; (void)e;
    return 0;
}

static void send_key(Display *d, Window root, KeySym sym, unsigned state)
{
    XKeyEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = KeyPress;
    ev.display = d;
    ev.window = root;
    ev.root = root;
    ev.subwindow = None;
    ev.time = CurrentTime;
    ev.x = 1; ev.y = 1;
    ev.x_root = 1; ev.y_root = 1;
    ev.same_screen = True;
    ev.keycode = XKeysymToKeycode(d, sym);
    ev.state = state;
    XSendEvent(d, root, False, KeyPressMask, (XEvent *)&ev);
    XFlush(d);
}

/*
 * main() — dispatch on argv[1]; each branch connects, acts, exits.
 * The command modes are handled in argument order: workspace switch,
 * launcher open, typing, Enter, close, Escape, panel click, state
 * dump; anything else falls through to the sample-client mode.
 */
int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(nullptr);
    if (!d) {
        fprintf(stderr, "galaxy-test: cannot open display\n");
        return 1;
    }
    Window root = DefaultRootWindow(d);

    if (argc >= 2 && strcmp(argv[1], "--ws") == 0) {
        /* EWMH _NET_CURRENT_DESKTOP message → wm_switch_ws */
        int ws = (argc > 2) ? atoi(argv[2]) : 0;
        XClientMessageEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = ClientMessage;
        ev.window = root;
        ev.message_type = XInternAtom(d, "_NET_CURRENT_DESKTOP", False);
        ev.format = 32;
        ev.data.l[0] = ws;
        XSendEvent(d, root, False, SubstructureNotifyMask,
                   (XEvent *)&ev);
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--launch") == 0) {
        send_key(d, root, XK_space, Mod4Mask);   /* Super+Space */
        XCloseDisplay(d);
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "--type") == 0) {
        /* one KeyPress per character; capitals are sent as their
         * lowercase keysym (the query is case-insensitive anyway) */
        for (const unsigned char *p = (const unsigned char *)argv[2]; *p; p++) {
            KeySym sym = (KeySym)*p;
            if (*p >= 'A' && *p <= 'Z')
                sym = (KeySym)tolower(*p);
            send_key(d, root, sym, 0);
            usleep(30000);                    /* typing rhythm */
        }
        XCloseDisplay(d);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--enter") == 0) {
        send_key(d, root, XK_Return, 0);     /* launch selected row */
        XCloseDisplay(d);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--close") == 0) {
        send_key(d, root, XK_q, Mod4Mask);   /* Super+Q */
        XCloseDisplay(d);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--minimize") == 0) {
        send_key(d, root, XK_i, Mod4Mask);   /* Super+I (genie warp) */
        XCloseDisplay(d);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--esc") == 0) {
        send_key(d, root, XK_Escape, 0);     /* close the launcher */
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --click-panel X Y / --click-taskbar X Y — deliver a synthetic
     * left-button press at (px, py) on the override-redirect strip at
     * the top (panel) or bottom (taskbar) of the screen.
     */
    if (argc >= 4 && (strcmp(argv[1], "--click-panel") == 0 ||
                      strcmp(argv[1], "--click-taskbar") == 0)) {
        int px = atoi(argv[2]), py = atoi(argv[3]);
        bool at_top = strcmp(argv[1], "--click-panel") == 0;
        int H = DisplayHeight(d, DefaultScreen(d));
        Window rret, pret, *children;
        unsigned n;
        Window strip = None;
        if (XQueryTree(d, root, &rret, &pret, &children, &n)) {
            for (unsigned i = 0; i < n; i++) {   /* scan toplevels */
                XWindowAttributes wa;
                if (!XGetWindowAttributes(d, children[i], &wa))
                    continue;
                if (wa.override_redirect && wa.class == InputOutput &&
                        wa.map_state == IsViewable &&
                        wa.width >= wa.screen->width - 2 &&
                        ((at_top && wa.y == 0) ||
                         (!at_top && wa.y > H / 2))) {
                    strip = children[i];         /* the shell strip */
                    break;
                }
            }
            XFree(children);
        }
        if (!strip) {
            fprintf(stderr, "galaxy-test: shell strip not found\n");
            return 1;
        }
        XButtonEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = ButtonPress;
        ev.display = d;
        ev.window = strip;
        ev.root = root;
        ev.subwindow = None;
        ev.time = CurrentTime;
        ev.x = px; ev.y = py;
        ev.x_root = px; ev.y_root = py;
        ev.same_screen = True;
        ev.button = 1;
        ev.state = 0;
        XSendEvent(d, strip, False, ButtonPressMask, (XEvent *)&ev);
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--state") == 0) {
        XSetErrorHandler(ignore_xerror);   /* dead clients must not kill the dump */
        /* print the managed client count, how many are minimized
         * (WM_STATE == IconicState) and the current desktop, read
         * back from the EWMH properties the WM publishes */
        Atom list = XInternAtom(d, "_NET_CLIENT_LIST", False);
        Atom desk = XInternAtom(d, "_NET_CURRENT_DESKTOP", False);
        Atom wm_state = XInternAtom(d, "WM_STATE", False);
        Atom type;
        int fmt;
        unsigned long nitems, bytes;
        unsigned char *data = nullptr;
        Window *clients = nullptr;
        unsigned long nclients = 0;
        if (XGetWindowProperty(d, root, list, 0, 64, False, XA_WINDOW, &type,
                               &fmt, &nitems, &bytes, &data) == Success && data) {
            clients = (Window *)data;
            nclients = nitems;
            printf("clients: %lu\n", nitems);
        } else {
            printf("clients: 0\n");
        }
        int iconic = 0;                       /* count minimized windows */
        for (unsigned long i = 0; i < nclients; i++) {
            unsigned char *sd = nullptr;
            unsigned long sn, sb;
            if (XGetWindowProperty(d, clients[i], wm_state, 0, 2, False,
                                   wm_state, &type, &fmt, &sn, &sb,
                                   &sd) == Success && sd && sn >= 1) {
                if ((long)*(unsigned long *)sd == 3)   /* IconicState */
                    iconic++;
            }
            if (sd)
                XFree(sd);
        }
        XSync(d, False);                    /* flush before reporting */
        printf("minimized: %d\n", iconic);
        if (clients)
            XFree(clients);
        if (XGetWindowProperty(d, root, desk, 0, 1, False, XA_CARDINAL, &type,
                               &fmt, &nitems, &bytes, &data) == Success && data) {
            printf("desktop: %ld\n", (long)*(unsigned long *)data);
            XFree(data);
        } else {
            printf("desktop: ?\n");
        }
        XCloseDisplay(d);
        return 0;
    }

    /* default: open sample clients and keep them alive */
    /* three windows with distinct titles, sizes and backgrounds; each
     * registers WM_DELETE_WINDOW, sets a minimum size so the
     * size-hints code path gets exercised, and publishes a procedural
     * _NET_WM_ICON so the taskbar's icon path is exercised too */
    struct { const char *title; int w, h; long fg; long ic; } specs[] = {
        { "Stardust — Editor",   560, 380, 0x141a36, 0x00d4ff },
        { "Nebula — Viewer",     460, 300, 0x201648, 0x7b4dff },
        { "Pulsar — Terminal",   620, 420, 0x0e1230, 0xff4d9d },
    };
    Window wins[3];
    Atom wm_delete = XInternAtom(d, "WM_DELETE_WINDOW", False);
    Atom net_wm_icon = XInternAtom(d, "_NET_WM_ICON", False);

    for (int i = 0; i < 3; i++) {           /* create all three clients */
        wins[i] = XCreateSimpleWindow(d, root, 60 + 40 * i, 80 + 40 * i,
                                      (unsigned)specs[i].w, (unsigned)specs[i].h, 1,
                                      0x4d5ad8, (unsigned long)specs[i].fg);
        XStoreName(d, wins[i], specs[i].title);
        XSetWMProtocols(d, wins[i], &wm_delete, 1);

        /* a 32x32 ARGB icon: a two-tone disc in the client's accent
         * color with a bright core (full alpha, straight color) */
        {
            long icon[2 + 32 * 32];
            icon[0] = 32; icon[1] = 32;      /* width, height */
            long r = (specs[i].ic >> 16) & 0xff, g = (specs[i].ic >> 8) & 0xff,
                 b = specs[i].ic & 0xff;
            for (int y = 0; y < 32; y++)
                for (int x = 0; x < 32; x++) {
                    int dx = x - 15, dy = y - 15;
                    int d2 = dx * dx + dy * dy;
                    long px = 0;              /* transparent outside */
                    if (d2 <= 6 * 6)
                        px = 0xffffffff;       /* bright core */
                    else if (d2 <= 16 * 16)
                        px = 0xff000000UL | (r << 16) | (g << 8) | b;
                    icon[2 + y * 32 + x] = px;
                }
            XChangeProperty(d, wins[i], net_wm_icon, XA_CARDINAL, 32,
                            PropModeReplace, (unsigned char *)icon, 2 + 32 * 32);
        }

        /* exercise the size-hints code path */
        XSizeHints sh;
        memset(&sh, 0, sizeof sh);
        sh.flags = PMinSize;
        sh.min_width = 220;
        sh.min_height = 140;
        XSetWMNormalHints(d, wins[i], &sh);

        XSelectInput(d, wins[i], ExposureMask | StructureNotifyMask);
        XMapWindow(d, wins[i]);
    }
    XFlush(d);

    /* keep the clients alive; exit on WM_DELETE or signal */
    while (1) {
        while (XPending(d)) {               /* drain events */
            XEvent e;
            XNextEvent(d, &e);
            if (e.type == ClientMessage && (Atom)e.xclient.data.l[0] == wm_delete)
                return 0;                   /* the WM closed us: exit */
        }
        usleep(50000);                      /* poll at 20 Hz */
    }
}
