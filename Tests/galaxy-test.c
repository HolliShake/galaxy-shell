/*
 * galaxy-test.c — GalaxyShell test harness (Tests/): opens sample
 * clients, and can drive the shell remotely via synthetic key events
 * and EWMH messages (used by Tests/smoke.sh to capture screenshots of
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
 *   galaxy-test --click-at X Y       click whichever small shell window
 *                                    contains the screen point (e.g. a
 *                                    tray icon), smallest window wins
 *   galaxy-test --resize-active DX DY drag the active frame's lower-right edge
 *   galaxy-test --active-client-offset print client x/y inside its frame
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


/* keysym_from_name() — XStringToKeysym with case tolerance: users
 * write "left", the canonical keysym name is "Left".  Try the token
 * as-is, then first-letter-capital, then upper, then lower. */
static KeySym keysym_from_name(const char *name)
{
    KeySym sym = XStringToKeysym(name);
    if (sym != NoSymbol)
        return sym;
    char buf[64];
    snprintf(buf, sizeof buf, "%s", name);
    if (buf[0]) {
        buf[0] = (char)toupper((unsigned char)buf[0]);
        sym = XStringToKeysym(buf);
        if (sym != NoSymbol)
            return sym;
        for (char *p = buf; *p; p++)
            *p = (char)toupper((unsigned char)*p);
        sym = XStringToKeysym(buf);
        if (sym != NoSymbol)
            return sym;
        for (char *p = buf; *p; p++)
            *p = (char)tolower((unsigned char)*p);
        sym = XStringToKeysym(buf);
    }
    return sym;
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

static Window find_shell_strip(Display *d, Window root, bool at_top,
                               int px, int py, int *strip_x, int *strip_y)
{
    int screen_h = DisplayHeight(d, DefaultScreen(d));
    Window rret, pret, *children;
    unsigned n;
    Window strip = None;
    if (!XQueryTree(d, root, &rret, &pret, &children, &n))
        return None;
    for (unsigned i = 0; i < n; i++) {
        XWindowAttributes wa;
        if (!XGetWindowAttributes(d, children[i], &wa))
            continue;
        if (!wa.override_redirect || wa.class != InputOutput ||
                wa.map_state != IsViewable)
            continue;
        bool match = at_top &&
            wa.width >= wa.screen->width - 2 && wa.y == 0;
        if (!at_top)
            match = px >= wa.x && px < wa.x + wa.width &&
                    py >= wa.y && py < wa.y + wa.height &&
                    wa.y > screen_h / 2;
        if (match) {
            strip = children[i];
            if (strip_x)
                *strip_x = wa.x;
            if (strip_y)
                *strip_y = wa.y;
            if (at_top)
                break;
        }
    }
    XFree(children);
    return strip;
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
     * --key COMBO — send one synthetic key press to the root with the
     * combo's modifiers ("super+left", "super+shift+tab", "q", ...),
     * exercising the keybinding table like a real keyboard.
     */
    if (argc >= 3 && strcmp(argv[1], "--key") == 0) {
        unsigned mods = 0;
        KeySym sym = NoSymbol;
        char buf[96];
        snprintf(buf, sizeof buf, "%s", argv[2]);
        char *save = nullptr;
        for (char *tok = strtok_r(buf, "+", &save); tok;
                tok = strtok_r(nullptr, "+", &save)) {
            if (strcasecmp(tok, "super") == 0)        mods |= Mod4Mask;
            else if (strcasecmp(tok, "ctrl") == 0)    mods |= ControlMask;
            else if (strcasecmp(tok, "control") == 0) mods |= ControlMask;
            else if (strcasecmp(tok, "alt") == 0)     mods |= Mod1Mask;
            else if (strcasecmp(tok, "shift") == 0)   mods |= ShiftMask;
            else sym = keysym_from_name(tok);
        }
        if (sym == NoSymbol) {
            fprintf(stderr, "galaxy-test: unknown key '%s'\n", argv[2]);
            XCloseDisplay(d);
            return 1;
        }
        send_key(d, root, sym, mods);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --opacity PCT — set _NET_WM_WINDOW_OPACITY on the active client
     * (transset-style, exercising the Sec 7 per-window opacity path).
     */
    if (argc >= 3 && strcmp(argv[1], "--opacity") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom opaque = XInternAtom(d, "_NET_WM_WINDOW_OPACITY", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            fprintf(stderr, "galaxy-test: no active window\n");
            XCloseDisplay(d);
            return 1;
        }
        Window w = *(Window *)data;
        XFree(data);
        long pct = atol(argv[2]);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        unsigned long v = (unsigned long)((double)pct / 100.0 * 0xffffffff);
        XChangeProperty(d, w, opaque, XA_CARDINAL, 32, PropModeReplace,
                        (unsigned char *)&v, 1);
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --rename TEXT — set WM_NAME + _NET_WM_NAME (UTF-8) on the active
     * window.  Exercises the WM's PropertyNotify title path: the title
     * applet must repaint its rectangle (and nothing else on the bar).
     */
    if (argc >= 3 && strcmp(argv[1], "--rename") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom net_name = XInternAtom(d, "_NET_WM_NAME", False);
        Atom utf8 = XInternAtom(d, "UTF8_STRING", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            fprintf(stderr, "galaxy-test: no active window\n");
            XCloseDisplay(d);
            return 1;
        }
        Window w = *(Window *)data;
        XFree(data);
        XTextProperty tp;
        if (Xutf8TextListToTextProperty(d, (char **)&argv[2], 1,
                                        XUTF8StringStyle, &tp) == Success) {
            XSetWMName(d, w, &tp);
            XFree(tp.value);
        }
        XChangeProperty(d, w, net_name, utf8, 8, PropModeReplace,
                        (unsigned char *)argv[2], (int)strlen(argv[2]));
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --solid W H RRGGBB MS — map one solid-colour client for MS
     * milliseconds and let it be destroyed at the end.  A bright, fully
     * opaque target: the per-window opacity step needs a tile whose
     * pixels differ from the wallpaper, and the sample clients are
     * painted in near-wallpaper shades.
     */
    if (argc >= 6 && strcmp(argv[1], "--solid") == 0) {
        int w = atoi(argv[2]), h = atoi(argv[3]);
        unsigned long col = strtoul(argv[4], nullptr, 16);
        int ms = atoi(argv[5]);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        if (w > 4000) w = 4000;
        if (h > 4000) h = 4000;
        if (ms < 100) ms = 100;
        XSetWindowAttributes attrs = {0};
        attrs.background_pixel = col;
        Window win = XCreateWindow(d, root, 0, 0, (unsigned)w, (unsigned)h,
                                   0, CopyFromParent, InputOutput,
                                   CopyFromParent, CWBackPixel, &attrs);
        XStoreName(d, win, "Opacity target");
        XMapWindow(d, win);
        XFlush(d);
        usleep((useconds_t)ms * 1000);
        XCloseDisplay(d);            /* the window dies with us, on purpose */
        return 0;
    }

    /*
     * --active-geometry — print "x y w h" of the active client's
     * frame (root coordinates), for snapping assertions.
     */
    if (argc >= 2 && strcmp(argv[1], "--active-geometry") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            fprintf(stderr, "galaxy-test: no active window\n");
            XCloseDisplay(d);
            return 1;
        }
        Window client = *(Window *)data;
        XFree(data);
        Window frame = client, root_ret, parent = None, *kids = nullptr;
        unsigned nkids = 0;
        if (XQueryTree(d, client, &root_ret, &parent, &kids, &nkids)) {
            if (parent && parent != root_ret)
                frame = parent;      /* the WM's reparenting frame */
            if (kids)
                XFree(kids);
        }
        XWindowAttributes wa;
        if (!XGetWindowAttributes(d, frame, &wa)) {
            fprintf(stderr, "galaxy-test: active frame vanished\n");
            XCloseDisplay(d);
            return 1;
        }
        int rx = 0, ry = 0;
        Window child;
        XTranslateCoordinates(d, frame, root, 0, 0, &rx, &ry, &child);
        printf("%d %d %d %d\n", rx, ry, wa.width, wa.height);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --resize-active DX DY — press the lower-right resize border on
     * the active frame, drag by (DX, DY), and release.  This verifies
     * the real border hit area rather than Super+drag convenience.
     */
    if (argc >= 4 && strcmp(argv[1], "--resize-active") == 0) {
        int dx = atoi(argv[2]), dy = atoi(argv[3]);
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            fprintf(stderr, "galaxy-test: no active window\n");
            XCloseDisplay(d);
            return 1;
        }
        Window client = *(Window *)data;
        XFree(data);
        Window root_ret, parent = None, *kids = nullptr;
        unsigned nkids = 0;
        if (!XQueryTree(d, client, &root_ret, &parent, &kids, &nkids) ||
                !parent || parent == root_ret) {
            if (kids)
                XFree(kids);
            fprintf(stderr, "galaxy-test: active client has no frame\n");
            XCloseDisplay(d);
            return 1;
        }
        if (kids)
            XFree(kids);

        XWindowAttributes wa;
        if (!XGetWindowAttributes(d, parent, &wa)) {
            fprintf(stderr, "galaxy-test: active frame vanished\n");
            XCloseDisplay(d);
            return 1;
        }
        int fx = 0, fy = 0;
        Window child;
        XTranslateCoordinates(d, parent, root, 0, 0, &fx, &fy, &child);
        int lx = wa.width - 4, ly = wa.height - 4;

        XButtonEvent press = {
            .type = ButtonPress, .display = d, .window = parent,
            .root = root, .subwindow = None, .time = CurrentTime,
            .x = lx, .y = ly, .x_root = fx + lx, .y_root = fy + ly,
            .same_screen = True, .button = Button1
        };
        XSendEvent(d, parent, False, ButtonPressMask, (XEvent *)&press);
        XSync(d, False);
        usleep(50000);

        XMotionEvent motion = {
            .type = MotionNotify, .display = d, .window = root,
            .root = root, .subwindow = parent, .time = CurrentTime,
            .x = fx + lx + dx, .y = fy + ly + dy,
            .x_root = fx + lx + dx, .y_root = fy + ly + dy,
            .same_screen = True, .state = Button1Mask, .is_hint = NotifyNormal
        };
        XSendEvent(d, root, False, PointerMotionMask, (XEvent *)&motion);
        XSync(d, False);
        usleep(50000);

        XButtonEvent release = press;
        release.type = ButtonRelease;
        release.window = root;
        release.x = motion.x;
        release.y = motion.y;
        release.x_root = motion.x_root;
        release.y_root = motion.y_root;
        release.state = Button1Mask;
        XSendEvent(d, root, False, ButtonReleaseMask, (XEvent *)&release);
        XSync(d, False);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --active-frame-geom — print the ACTIVE client's FRAME window
     * geometry ("x y w h", absolute).  The titlebar app icon lives at
     * the frame's top-right; tests need the frame, not the client's
     * parent-relative offset.
     */
    /*
     * --set-strut L R T B — set _NET_WM_STRUT_PARTIAL on the active
     * window (0 0 0 0 removes it).  Exercises the WM's strut handling:
     * the work area and tiling must follow.
     */
    if (argc >= 6 && strcmp(argv[1], "--set-strut") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom strut = XInternAtom(d, "_NET_WM_STRUT_PARTIAL", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            fprintf(stderr, "galaxy-test: no active window\n");
            XCloseDisplay(d);
            return 1;
        }
        Window w = *(Window *)data;
        XFree(data);
        long partial[12] = {0};
        partial[0] = atol(argv[2]);
        partial[1] = atol(argv[3]);
        partial[2] = atol(argv[4]);
        partial[3] = atol(argv[5]);
        XChangeProperty(d, w, strut, XA_CARDINAL, 32, PropModeReplace,
                        (unsigned char *)partial, 12);
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --workarea — print _NET_WORKAREA as "x y w h".
     */
    if (argc >= 2 && strcmp(argv[1], "--workarea") == 0) {
        Atom workarea = XInternAtom(d, "_NET_WORKAREA", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, workarea, 0, 4, False,
                               XA_CARDINAL, &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 4) {
            fprintf(stderr, "galaxy-test: no _NET_WORKAREA\n");
            XCloseDisplay(d);
            return 1;
        }
        long *v = (long *)data;
        printf("%ld %ld %ld %ld\n", v[0], v[1], v[2], v[3]);
        XFree(data);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --fs-monitors M0 M1 M2 M3 — send _NET_WM_FULLSCREEN_MONITORS for
     * the active window (which outputs a fullscreen frame spans).
     */
    if (argc >= 6 && strcmp(argv[1], "--fs-monitors") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom fsmon = XInternAtom(d, "_NET_WM_FULLSCREEN_MONITORS", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            fprintf(stderr, "galaxy-test: no active window\n");
            XCloseDisplay(d);
            return 1;
        }
        Window w = *(Window *)data;
        XFree(data);
        XEvent ev = {0};
        ev.xclient.type = ClientMessage;
        ev.xclient.window = w;
        ev.xclient.message_type = fsmon;
        ev.xclient.format = 32;
        ev.xclient.data.l[0] = atol(argv[2]);
        ev.xclient.data.l[1] = atol(argv[3]);
        ev.xclient.data.l[2] = atol(argv[4]);
        ev.xclient.data.l[3] = atol(argv[5]);
        ev.xclient.data.l[4] = 1;           /* source: application */
        XSendEvent(d, root, False, SubstructureNotifyMask, &ev);
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--active-frame-geom") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            XCloseDisplay(d);
            return 1;
        }
        Window client = *(Window *)data;
        XFree(data);
        Window rret, parent, *children;
        unsigned nc;
        if (!XQueryTree(d, client, &rret, &parent, &children, &nc)) {
            XCloseDisplay(d);
            return 1;
        }
        if (children)
            XFree(children);
        XWindowAttributes wa;
        if (parent == root)                /* undecorated: the client */
            parent = client;
        if (!XGetWindowAttributes(d, parent, &wa)) {
            XCloseDisplay(d);
            return 1;
        }
        printf("%d %d %d %d\n", wa.x, wa.y, wa.width, wa.height);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--active-client-offset") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            XCloseDisplay(d);
            return 1;
        }
        Window client = *(Window *)data;
        XFree(data);
        XWindowAttributes wa;
        if (!XGetWindowAttributes(d, client, &wa)) {
            XCloseDisplay(d);
            return 1;
        }
        printf("%d %d %d %d\n", wa.x, wa.y, wa.width, wa.height);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 4 && strcmp(argv[1], "--move-active-client") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            XCloseDisplay(d);
            return 1;
        }
        Window client = *(Window *)data;
        XFree(data);
        XMoveWindow(d, client, atoi(argv[2]), atoi(argv[3]));
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 4 && strcmp(argv[1], "--ewmh-move-active") == 0) {
        Atom active = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
        Atom moveresize = XInternAtom(d, "_NET_WM_MOVERESIZE", False);
        Atom type = None;
        int fmt = 0;
        unsigned long n = 0, rest = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(d, root, active, 0, 1, False, XA_WINDOW,
                               &type, &fmt, &n, &rest,
                               &data) != Success || !data || n < 1) {
            XCloseDisplay(d);
            return 1;
        }
        Window client = *(Window *)data;
        XFree(data);
        XWindowAttributes wa;
        if (!XGetWindowAttributes(d, client, &wa)) {
            XCloseDisplay(d);
            return 1;
        }
        int px = 0, py = 0;
        Window child;
        if (!XTranslateCoordinates(d, client, root, 0, 0, &px, &py, &child)) {
            XCloseDisplay(d);
            return 1;
        }
        (void)wa;
        XClientMessageEvent request = {
            .type = ClientMessage, .display = d, .window = client,
            .message_type = moveresize, .format = 32,
            .data.l[0] = px, .data.l[1] = py,
            .data.l[2] = 8, .data.l[3] = Button1, .data.l[4] = 1
        };
        XSendEvent(d, root, False,
                   SubstructureRedirectMask | SubstructureNotifyMask,
                   (XEvent *)&request);
        XSync(d, False);
        usleep(50000);
        XMotionEvent motion = {
            .type = MotionNotify, .display = d, .window = root,
            .root = root, .time = CurrentTime,
            .x = px + atoi(argv[2]), .y = py + atoi(argv[3]),
            .x_root = px + atoi(argv[2]), .y_root = py + atoi(argv[3]),
            .same_screen = True, .state = Button1Mask,
            .is_hint = NotifyNormal
        };
        XSendEvent(d, root, False, PointerMotionMask, (XEvent *)&motion);
        XSync(d, False);
        XButtonEvent release = {
            .type = ButtonRelease, .display = d, .window = root,
            .root = root, .time = CurrentTime,
            .x = motion.x, .y = motion.y,
            .x_root = motion.x_root, .y_root = motion.y_root,
            .same_screen = True, .button = Button1, .state = Button1Mask
        };
        XSendEvent(d, root, False, ButtonReleaseMask, (XEvent *)&release);
        XSync(d, False);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--taskbar-geometry") == 0) {
        int H = DisplayHeight(d, DefaultScreen(d));
        XWarpPointer(d, None, root, 0, 0, 0, 0,
                     DisplayWidth(d, DefaultScreen(d)) / 2, H - 1);
        XFlush(d);
        usleep(500000);
        Window rret, pret, *children;
        unsigned n;
        Window best = None;
        XWindowAttributes found;
        memset(&found, 0, sizeof found);
        if (XQueryTree(d, root, &rret, &pret, &children, &n)) {
            for (unsigned i = 0; i < n; i++) {
                XWindowAttributes wa;
                if (!XGetWindowAttributes(d, children[i], &wa))
                    continue;
                if (wa.override_redirect && wa.class == InputOutput &&
                        wa.map_state == IsViewable &&
                        wa.y > H / 2 && wa.width >= 100 &&
                        (!best || wa.y > found.y)) {
                    best = children[i];
                    found = wa;
                }
            }
            XFree(children);
        }
        if (!best) {
            XCloseDisplay(d);
            return 1;
        }
        printf("%d %d %d %d\n", found.x, found.y, found.width, found.height);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --osd-window — print "x y w h" of the tallest small mapped
     * override-redirect window in the bottom-right corner: with an
     * action row, a notification bubble stands ~98 px tall, so the
     * test can locate (and click) its buttons without hardcoding
     * geometry.  Exits 1 when no candidate exists.
     */
    if (argc >= 2 && strcmp(argv[1], "--osd-window") == 0) {
        int sw = DisplayWidth(d, DefaultScreen(d));
        int sh = DisplayHeight(d, DefaultScreen(d));
        Window rret, pret, *children;
        unsigned n;
        Window best = None;
        int bw = 0, bh = 0, bx = 0, by = 0;
        if (XQueryTree(d, root, &rret, &pret, &children, &n)) {
            for (unsigned i = 0; i < n; i++) {
                XWindowAttributes wa;
                if (!XGetWindowAttributes(d, children[i], &wa))
                    continue;
                if (wa.override_redirect && wa.class == InputOutput &&
                        wa.map_state == IsViewable &&
                        wa.width < sw / 2 && wa.height >= 80 &&
                        wa.x + wa.width > sw - 60 &&
                        wa.y + wa.height < sh - 10) {
                    if (wa.height > bh) {
                        best = children[i];
                        bw = wa.width; bh = wa.height;
                        bx = wa.x; by = wa.y;
                    }
                }
            }
            XFree(children);
        }
        if (!best) {
            fprintf(stderr, "galaxy-test: no notification bubble found\n");
            XCloseDisplay(d);
            return 1;
        }
        printf("%d %d %d %d\n", bx, by, bw, bh);
        XCloseDisplay(d);
        return 0;
    }

    /*
     * --click-at X Y — click whichever small shell window contains the
     * screen point (X, Y): scans the root children for the smallest
     * visible override-redirect InputOutput window whose geometry
     * contains the point, so a tray icon click lands on the tray host
     * rather than the full-width panel that also contains it.
     */
    if (argc >= 4 && strcmp(argv[1], "--click-at") == 0) {
        int px = atoi(argv[2]), py = atoi(argv[3]);
        Window rret, pret, *children;
        unsigned n;
        Window target = None;
        long best_area = -1;
        if (XQueryTree(d, root, &rret, &pret, &children, &n)) {
            for (unsigned i = 0; i < n; i++) {
                XWindowAttributes wa;
                if (!XGetWindowAttributes(d, children[i], &wa))
                    continue;
                if (wa.override_redirect && wa.class == InputOutput &&
                        wa.map_state == IsViewable &&
                        px >= wa.x && px < wa.x + wa.width &&
                        py >= wa.y && py < wa.y + wa.height) {
                    long area = (long)wa.width * (long)wa.height;
                    if (best_area < 0 || area < best_area) {
                        best_area = area;
                        target = children[i];
                    }
                }
            }
            XFree(children);
        }
        if (!target) {
            fprintf(stderr, "galaxy-test: no shell window at %d,%d\n", px, py);
            XCloseDisplay(d);
            return 1;
        }
        XWindowAttributes wa;
        XGetWindowAttributes(d, target, &wa);
        XButtonEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = ButtonPress;
        ev.display = d;
        ev.window = target;
        ev.root = root;
        ev.subwindow = None;
        ev.time = CurrentTime;
        ev.x = px - wa.x;
        ev.y = py - wa.y;
        ev.x_root = px;
        ev.y_root = py;
        ev.same_screen = True;
        ev.button = Button1;
        ev.state = 0;
        XSendEvent(d, target, False, ButtonPressMask, (XEvent *)&ev);
        XFlush(d);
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
        int strip_x = 0, strip_y = 0;
        Window strip = find_shell_strip(d, root, at_top, px, py,
                                        &strip_x, &strip_y);
        if (!strip && !at_top) {
            XWarpPointer(d, None, root, 0, 0, 0, 0, px, H - 1);
            XFlush(d);
            usleep(500000);
            strip = find_shell_strip(d, root, false, px, py,
                                     &strip_x, &strip_y);
        }
        if (!strip) {
            fprintf(stderr, "galaxy-test: shell strip not found\n");
            XCloseDisplay(d);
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
        ev.x = px - strip_x; ev.y = py - strip_y;
        ev.x_root = px; ev.y_root = py;
        ev.same_screen = True;
        ev.button = (!at_top && argc >= 5)
            ? (unsigned)atoi(argv[4]) : Button1;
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

    /*
     * --bare-win CLASS TITLE — one window with WM_CLASS=<CLASS> and a
     * title, but NO _NET_WM_ICON (the sample clients above all set
     * one).  The titlebar-appicon test uses it: the titlebar must
     * fall back to the matching desktop entry's themed icon.
     */
    if (argc >= 4 && strcmp(argv[1], "--bare-win") == 0) {
        Atom wm_delete = XInternAtom(d, "WM_DELETE_WINDOW", False);
        Window w = XCreateSimpleWindow(d, root, 80, 90, 420, 300, 1,
                                       0x4d5ad8, 0x101830);
        XStoreName(d, w, argv[3]);
        XClassHint class_hint = { .res_name = argv[3],
                                  .res_class = argv[2] };
        XSetClassHint(d, w, &class_hint);
        XSetWMProtocols(d, w, &wm_delete, 1);
        XSizeHints sh;
        memset(&sh, 0, sizeof sh);
        sh.flags = PMinSize;
        sh.min_width = 220;
        sh.min_height = 140;
        XSetWMNormalHints(d, w, &sh);
        XSelectInput(d, w, ExposureMask | StructureNotifyMask);
        XMapWindow(d, w);
        XFlush(d);
        while (1) {                        /* alive until WM_DELETE */
            while (XPending(d)) {
                XEvent e;
                XNextEvent(d, &e);
                if (e.type == ClientMessage &&
                        (Atom)e.xclient.data.l[0] == wm_delete)
                    return 0;
            }
            usleep(50000);
        }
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
        XClassHint class_hint = { .res_name = (char *)"galaxy-test",
                                  .res_class = (char *)"galaxy-test" };
        XSetClassHint(d, wins[i], &class_hint);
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
