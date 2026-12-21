/*
 * fdconf-test.c — freedesktop.org conformance assertions against the
 * running GalaxyShell (Tests/).
 *
 * One client, driven by Tests/fdconf-test.sh under Xvfb: verifies the
 * EWMH root hints a pager may rely on (_NET_SUPPORTED contents, the
 * desktop viewport/geometry format, the per-desktop _NET_WORKAREA),
 * the ICCCM WM_STATE / WM_CHANGE_STATE lifecycle, the _NET_WM_STATE
 * message semantics we advertise (HIDDEN, DEMANDS_ATTENTION), the
 * _NET_WM_STATE_SKIP_TASKBAR echo, _NET_RESTACK_WINDOW stacking and
 * _NET_WM_STRUT_PARTIAL work-area reservation of dock clients.
 *
 * Prints one "name: OK (detail)" per passing check and exits nonzero
 * on the first FAILED line.
 */
#define _POSIX_C_SOURCE 200809L /* nanosleep */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

static Display *dpy;
static Window root;
static int fails = 0;

static void ok(const char *name, const char *detail)
{
    printf("%s: OK (%s)\n", name, detail);
}

static void bad(const char *name, const char *detail)
{
    printf("%s: FAILED (%s)\n", name, detail);
    fails++;
}

static unsigned long get_longs(Window w, Atom a, Atom req_type, long *out,
                               unsigned long max);
static unsigned long get_cardinals(Window w, Atom a, long *out,
                                    unsigned long max)
{
    return get_longs(w, a, XA_CARDINAL, out, max);
}

/* read <win>/<atom> as 32-bit values of <req_type>; returns item count */
static unsigned long get_longs(Window w, Atom a, Atom req_type, long *out,
                               unsigned long max)
{
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *raw = NULL;
    if (XGetWindowProperty(dpy, w, a, 0, 1024, False, req_type,
                           &type, &fmt, &nitems, &bytes, &raw) != Success)
        return 0;
    if (!raw)
        return 0;
    unsigned long n = 0;
    if (fmt == 32) {
        long *v = (long *)raw;
        for (unsigned long i = 0; i < nitems && i < max; i++)
            out[n++] = v[i];
    }
    XFree(raw);
    return nitems;
}

static Atom get_atom(const char *name)
{
    return XInternAtom(dpy, name, False);
}

/* does the root's _NET_SUPPORTED contain <a>? */
static bool supported_has(Atom a)
{
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *raw = NULL;
    if (XGetWindowProperty(dpy, root, get_atom("_NET_SUPPORTED"), 0, 256,
                           False, XA_ATOM, &type, &fmt, &nitems, &bytes,
                           &raw) != Success || !raw)
        return false;
    bool found = false;
    Atom *atoms = (Atom *)raw;
    for (unsigned long i = 0; i < nitems; i++)
        if (atoms[i] == a)
            found = true;
    XFree(raw);
    return found;
}

/* does <win>'s _NET_WM_STATE contain <a>? */
static bool state_has(Window w, Atom a)
{
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *raw = NULL;
    if (XGetWindowProperty(dpy, w, get_atom("_NET_WM_STATE"), 0, 64,
                           False, XA_ATOM, &type, &fmt, &nitems, &bytes,
                           &raw) != Success || !raw)
        return false;
    bool found = false;
    Atom *atoms = (Atom *)raw;
    for (unsigned long i = 0; i < nitems; i++)
        if (atoms[i] == a)
            found = true;
    XFree(raw);
    return found;
}

/* the ICCCM WM_STATE { state, icon } pair */
static long wm_state_of(Window w)
{
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *raw = NULL;
    Atom a = get_atom("WM_STATE");
    if (XGetWindowProperty(dpy, w, a, 0, 2, False, a, &type, &fmt,
                           &nitems, &bytes, &raw) != Success || !raw)
        return -1;
    long v = (fmt == 32 && nitems >= 1) ? ((long *)raw)[0] : -1;
    XFree(raw);
    return v;
}

/* the WM check window (EWMH: also proves a WM is running) */
static Window wm_check(void)
{
    long v[1] = { 0 };
    if (get_longs(root, get_atom("_NET_SUPPORTING_WM_CHECK"), XA_WINDOW,
                 v, 1) < 1)
        return None;
    return (Window)v[0];
}

/* root ClientMessage helper (EWMH shape) */
static void send_root_message(Window target, const char *type_name,
                              long l0, long l1, long l2)
{
    XEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = target;
    ev.xclient.message_type = get_atom(type_name);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = l0;
    ev.xclient.data.l[1] = l1;
    ev.xclient.data.l[2] = l2;
    XSendEvent(dpy, root, False, SubstructureNotifyMask, &ev);
    XFlush(dpy);
}

static void set_atoms_prop(Window w, const char *prop, const char **names,
                           int n)
{
    Atom atoms[8];
    for (int i = 0; i < n; i++)
        atoms[i] = get_atom(names[i]);
    XChangeProperty(dpy, w, get_atom(prop), XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)atoms, n);
}

static void set_cardinals(Window w, const char *prop, const long *v, int n)
{
    XChangeProperty(dpy, w, get_atom(prop), XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)v, n);
}

static Window map_toplevel(int x, int y, int width, int height)
{
    Window w = XCreateSimpleWindow(dpy, root, x, y, width, height, 1,
                                   BlackPixel(dpy, 0), WhitePixel(dpy, 0));
    XSelectInput(dpy, w, StructureNotifyMask);
    XMapWindow(dpy, w);
    XFlush(dpy);
    return w;
}

static Window frame_of(Window client)
{
    Window parent = root, *children = NULL;
    unsigned int n;
    if (XQueryTree(dpy, client, &root, &parent, &children, &n)) {
        if (children)
            XFree(children);
        return parent;
    }
    return None;
}

/* bottom-to-top index of <w> among the root's children (-1 = absent) */
static int stacking_index(Window w)
{
    Window r, p, *children = NULL;
    unsigned int n;
    if (!XQueryTree(dpy, root, &r, &p, &children, &n))
        return -1;
    int idx = -1;
    for (unsigned int i = 0; i < n; i++)
        if (children[i] == w) {
            idx = (int)i;
            break;
        }
    XFree(children);
    return idx;
}

int main(void)
{
    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        printf("fdconf-test: FAILED (cannot open display)\n");
        return 1;
    }
    root = DefaultRootWindow(dpy);
    const int sw = DisplayWidth(dpy, DefaultScreen(dpy));
    const int sh = DisplayHeight(dpy, DefaultScreen(dpy));

    /* wait for the WM to claim its role (EWMH: _NET_SUPPORTING_WM_CHECK
     * appears only once a window manager is running) — a client that
     * maps before that gets its window placed directly by the server,
     * unmanaged, and every later EWMH request on it would fail. */
    for (int i = 0; i < 100 && wm_check() == None; i++) {
        const struct timespec nap = { 0, 100 * 1000 * 1000 };
        (void)nanosleep(&nap, NULL);
        XSync(dpy, False);
    }

    /* 1 — a WM is running and identifies itself (EWMH 1.3) */
    Window check = wm_check();
    if (check != None)
        ok("WM check", "the _NET_SUPPORTING_WM_CHECK window exists");
    else
        bad("WM check", "no _NET_SUPPORTING_WM_CHECK on the root");

    /* 2 — the capabilities list contains what we assert below */
    const char *need[] = {
        "_NET_SUPPORTED", "_NET_NUMBER_OF_DESKTOPS", "_NET_DESKTOP_NAMES",
        "_NET_CURRENT_DESKTOP", "_NET_ACTIVE_WINDOW", "_NET_CLIENT_LIST",
        "_NET_CLIENT_LIST_STACKING", "_NET_CLOSE_WINDOW",
        "_NET_DESKTOP_VIEWPORT", "_NET_DESKTOP_GEOMETRY",
        "_NET_RESTACK_WINDOW", "_NET_WM_STATE_HIDDEN",
        "_NET_WM_STATE_DEMANDS_ATTENTION", "_NET_WORKAREA",
        "_NET_WM_ALLOWED_ACTIONS", "_NET_FRAME_EXTENTS",
    };
    int missing = 0;
    for (size_t i = 0; i < sizeof need / sizeof need[0]; i++)
        if (!supported_has(get_atom(need[i])))
            missing++;
    if (!missing)
        ok("capabilities", "every required atom listed in _NET_SUPPORTED");
    else
        bad("capabilities", "atoms missing from _NET_SUPPORTED");

    /* 3 — desktop count + names */
    long v[64] = { 0 };
    unsigned long nd = get_cardinals(root,
            get_atom("_NET_NUMBER_OF_DESKTOPS"), v, 64);
    if (nd == 1 && v[0] >= 1) {
        char d[32];
        snprintf(d, sizeof d, "%ld desktops", v[0]);
        ok("desktop count", d);
    } else {
        bad("desktop count", "_NET_NUMBER_OF_DESKTOPS missing/zero");
    }
    const int desks = (nd == 1) ? (int)v[0] : 1;
    get_cardinals(root, get_atom("_NET_CURRENT_DESKTOP"), v, 64);
    const int start_desk = (int)v[0];   /* switch away AND back */

    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *raw = NULL;
    if (XGetWindowProperty(dpy, root, get_atom("_NET_DESKTOP_NAMES"), 0,
                           256, False, get_atom("UTF8_STRING"), &type, &fmt,
                           &nitems, &bytes, &raw) == Success && raw) {
        int nn = 0;
        for (unsigned long i = 0; i < nitems; i++)
            if (raw[i] == '\0')
                nn++;
        XFree(raw);
        if (nn >= desks)
            ok("desktop names", "NUL-separated UTF-8 names published");
        else
            bad("desktop names", "fewer names than desktops");
    } else {
        bad("desktop names", "property missing");
    }

    /* 4 — viewport: one x/y pair per desktop, all zero (no viewports) */
    unsigned long nvp = get_cardinals(root,
            get_atom("_NET_DESKTOP_VIEWPORT"), v, 64);
    bool vp_ok = nvp == (unsigned long)(2 * desks);
    for (unsigned long i = 0; vp_ok && i < nvp; i++)
        if (v[i] != 0)
            vp_ok = false;
    if (vp_ok)
        ok("desktop viewport", "2 zeros per desktop, no viewports");
    else
        bad("desktop viewport", "wrong shape or non-zero pairs");

    /* 5 — desktop geometry == the screen */
    unsigned long ng = get_cardinals(root,
            get_atom("_NET_DESKTOP_GEOMETRY"), v, 64);
    if (ng == 2 && v[0] == sw && v[1] == sh)
        ok("desktop geometry", "matches the screen size");
    else
        bad("desktop geometry", "missing or wrong size");

    /* 6 — work area: 4 values per desktop, below the panel, sane */
    unsigned long nw = get_cardinals(root, get_atom("_NET_WORKAREA"),
                                     v, 64);
    long wa_before[4] = { 0, 0, 0, 0 };
    if (nw == (unsigned long)(4 * desks) && v[2] > 0 && v[3] > 0 &&
            v[0] >= 0 && v[1] > 0) {
        wa_before[0] = v[0]; wa_before[1] = v[1];
        wa_before[2] = v[2]; wa_before[3] = v[3];
        char d[48];
        snprintf(d, sizeof d, "%ldx%ld+0+%ld, %lu quadruples",
                 v[2], v[3], v[1], nw / 4);
        ok("workarea", d);
    } else {
        bad("workarea", "wrong shape or values");
    }

    /* 7 — a normal toplevel: the ICCCM + EWMH per-client contract */
    Window a = map_toplevel(80, 100, 300, 200);
    sleep(1);                        /* manage + first layout */
    if (wm_state_of(a) == NormalState)
        ok("WM_STATE normal", "a mapped window carries NormalState");
    else
        bad("WM_STATE normal", "no/invalid WM_STATE after map");
    unsigned long na = get_longs(a, get_atom("_NET_WM_ALLOWED_ACTIONS"),
                                 XA_ATOM, v, 64);
    unsigned long nf = get_cardinals(a,
            get_atom("_NET_FRAME_EXTENTS"), v, 64);
    unsigned long ndsk = get_cardinals(a, get_atom("_NET_WM_DESKTOP"),
                                       v, 64);
    if (na >= 3 && nf == 4 && ndsk == 1)
        ok("client hints", "allowed actions + frame extents + desktop");
    else
        bad("client hints", "a per-client EWMH property is missing");

    /* 8 — ICCCM WM_CHANGE_STATE IconicState: the client iconifies,
     * WM_STATE flips Iconic and _NET_WM_STATE gains HIDDEN */
    send_root_message(a, "WM_CHANGE_STATE", IconicState, 0, 0);
    sleep(1);
    if (wm_state_of(a) == IconicState &&
            state_has(a, get_atom("_NET_WM_STATE_HIDDEN")))
        ok("iconic request", "WM_CHANGE_STATE iconified + HIDDEN set");
    else
        bad("iconic request", "WM_STATE or HIDDEN did not follow");

    /* 9 — an external taskbar restores it: REMOVE _NET_WM_STATE_HIDDEN */
    send_root_message(a, "_NET_WM_STATE", 0 /* REMOVE */,
                      (long)get_atom("_NET_WM_STATE_HIDDEN"), 0);
    sleep(1);
    if (wm_state_of(a) == NormalState &&
            !state_has(a, get_atom("_NET_WM_STATE_HIDDEN")))
        ok("restore request", "HIDDEN removed, back to NormalState");
    else
        bad("restore request", "the window did not come back");

    /* 10 — _NET_WM_STATE ADD/REMOVE DEMANDS_ATTENTION */
    send_root_message(a, "_NET_WM_STATE", 1 /* ADD */,
                      (long)get_atom("_NET_WM_STATE_DEMANDS_ATTENTION"), 0);
    sleep(1);
    if (state_has(a, get_atom("_NET_WM_STATE_DEMANDS_ATTENTION")))
        ok("urgent request", "DEMANDS_ATTENTION added");
    else
        bad("urgent request", "DEMANDS_ATTENTION not set");
    send_root_message(a, "_NET_WM_STATE", 0 /* REMOVE */,
                      (long)get_atom("_NET_WM_STATE_DEMANDS_ATTENTION"), 0);
    sleep(1);
    if (!state_has(a, get_atom("_NET_WM_STATE_DEMANDS_ATTENTION")))
        ok("urgent clear", "DEMANDS_ATTENTION removed");
    else
        bad("urgent clear", "DEMANDS_ATTENTION stayed set");

    /* 11 — a window mapping with SKIP_TASKBAR keeps the request */
    Window s = XCreateSimpleWindow(dpy, root, 90, 110, 200, 150, 1,
                                   BlackPixel(dpy, 0), WhitePixel(dpy, 0));
    const char *skip_states[] = { "_NET_WM_STATE_SKIP_TASKBAR" };
    set_atoms_prop(s, "_NET_WM_STATE", skip_states, 1);
    XSelectInput(dpy, s, StructureNotifyMask);
    XMapWindow(dpy, s);
    XFlush(dpy);
    sleep(1);
    if (state_has(s, get_atom("_NET_WM_STATE_SKIP_TASKBAR")))
        ok("skip taskbar", "the mapped-with state is kept and echoed");
    else
        bad("skip taskbar", "SKIP_TASKBAR was lost on manage");

    /* 12 — _NET_RESTACK_WINDOW: restack <a> above everything */
    Window b = map_toplevel(400, 150, 260, 180);
    (void)b;                                  /* stacking witness */
    Window c = map_toplevel(700, 300, 220, 160);
    sleep(1);
    Window fa = frame_of(a), fc = frame_of(c);
    int ia = stacking_index(fa), ic = stacking_index(fc);
    send_root_message(a, "_NET_RESTACK_WINDOW", 2 /* source: old pager */,
                      0 /* no sibling */, Above);
    sleep(1);
    int ia2 = stacking_index(fa);
    if (ia >= 0 && ic >= 0 && ia2 > ic && ia2 > ia)
        ok("restack window", "the client's frame was raised");
    else
        bad("restack window", "stacking did not change");

    /* 13 — a dock client reserves the bottom edge through struts */
    long work0[4] = { wa_before[0], wa_before[1], wa_before[2],
                      wa_before[3] };
    get_cardinals(root, get_atom("_NET_WORKAREA"), v, 64);
    work0[2] = v[2]; work0[3] = v[3];
    Window dock = XCreateSimpleWindow(dpy, root, 0, sh - 96, sw, 96, 0,
                                      BlackPixel(dpy, 0), 0);
    const char *dock_type[] = { "_NET_WM_WINDOW_TYPE_DOCK" };
    set_atoms_prop(dock, "_NET_WM_WINDOW_TYPE", dock_type, 1);
    long strut[12] = { 0, 0, 0, 96, 0, 0, 0, 0, 0, 0, 0, 0 };
    set_cardinals(dock, "_NET_WM_STRUT_PARTIAL", strut, 12);
    XSelectInput(dpy, dock, StructureNotifyMask);
    XMapWindow(dpy, dock);
    XFlush(dpy);
    sleep(1);
    unsigned long n2 = get_cardinals(root, get_atom("_NET_WORKAREA"),
                                     v, 64);
    bool shrunk = n2 == (unsigned long)(4 * desks) && work0[3] > v[3] &&
                   work0[3] - v[3] >= 96 - 2 && work0[3] - v[3] <= 96 + 2;
    if (shrunk)
        ok("strut reserve", "_NET_WORKAREA shrank by the strut");
    else
        bad("strut reserve", "the strut did not reserve the edge");
    XDestroyWindow(dpy, dock);
    XFlush(dpy);
    sleep(1);
    unsigned long n3 = get_cardinals(root, get_atom("_NET_WORKAREA"),
                                     v, 64);
    if (n3 == (unsigned long)(4 * desks) &&
            labs(v[3] - work0[3]) <= 2)
        ok("strut release", "work area restored after the dock left");
    else
        bad("strut release", "the reservation stayed behind");

    /* 14 — a desktop switch via message: windows left behind go HIDDEN */
    const int away = (start_desk + 1) % desks;
    send_root_message(root, "_NET_CURRENT_DESKTOP", away, 0, 0);
    sleep(1);
    unsigned long cur = get_cardinals(root,
            get_atom("_NET_CURRENT_DESKTOP"), v, 64);
    if (cur == 1 && v[0] == away && state_has(a, get_atom("_NET_WM_STATE_HIDDEN")))
        ok("desktop switch", "_NET_CURRENT_DESKTOP moved, A HIDDEN");
    else
        bad("desktop switch", "property or HIDDEN state wrong");
    send_root_message(root, "_NET_CURRENT_DESKTOP", start_desk, 0, 0);
    sleep(1);
    if (!state_has(a, get_atom("_NET_WM_STATE_HIDDEN")))
        ok("desktop return", "back on the starting desktop, HIDDEN cleared");
    else
        bad("desktop return", "HIDDEN survived the switch back");

    /* 15 — the shell survived all of it */
    unsigned long ncl = get_longs(root, get_atom("_NET_CLIENT_LIST"),
                                  XA_WINDOW, v, 64);
    if (wm_check() != None && ncl >= 4)
        ok("shell alive", "WM check present, client list populated");
    else
        bad("shell alive", "the WM stopped answering");

    XCloseDisplay(dpy);
    if (fails) {
        printf("fdconf-test: %d FAILED check(s)\n", fails);
        return 1;
    }
    printf("fdconf-test: OK (EWMH + ICCCM conformance asserted)\n");
    return 0;
}
