#define _POSIX_C_SOURCE 199309L
/*
 * wminfo.c — GalaxyShell debugging probe.
 *
 * Prints per-client state (title, WM_STATE, frame mapped, geometry),
 * _NET_ACTIVE_WINDOW, the dock strip geometry, and can deliver a
 * synthetic click to the dock strip at a screen point.
 */
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>
#include <time.h>
#define _POSIX_C_SOURCE 199309L

static Window active_window(Display *d)
{
    Atom a = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    Window w = None;
    if (XGetWindowProperty(d, DefaultRootWindow(d), a, 0, 1, False,
                           XA_WINDOW, &type, &fmt, &nitems, &bytes,
                           &data) == Success && data) {
        w = *(Window *)data;
        XFree(data);
    }
    return w;
}

static long wm_state_of(Display *d, Window w)
{
    Atom a = XInternAtom(d, "WM_STATE", False);
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    long state = -1;
    if (XGetWindowProperty(d, w, a, 0, 2, False, a, &type, &fmt,
                           &nitems, &bytes, &data) == Success && data &&
            nitems >= 1) {
        state = (long)*(unsigned long *)data;
        XFree(data);
    }
    return state;
}

static void print_title(Display *d, Window w)
{
    Atom utf8 = XInternAtom(d, "UTF8_STRING", False);
    Atom net_name = XInternAtom(d, "_NET_WM_NAME", False);
    Atom type;
    int fmt;
    unsigned long nitems, bytes;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(d, w, net_name, 0, 512, False, utf8,
                           &type, &fmt, &nitems, &bytes, &data) == Success &&
            data) {
        printf("%s", (char *)data);
        XFree(data);
        return;
    }
    XTextProperty tp;
    if (XGetWMName(d, w, &tp) && tp.value) {
        printf("%s", (char *)tp.value);
        XFree(tp.value);
    }
}

/* find the bottom override-redirect strip = the dock;
 * <reveal> warps the pointer to the bottom edge first (intellihide) */
static Window find_dock_ex(Display *d, int *ox, int *oy, int reveal)
{
    Window root = DefaultRootWindow(d), rret, pret, *children;
    unsigned n;
    int H = DisplayHeight(d, DefaultScreen(d));
    Window best = None;
    XWindowAttributes found;
    memset(&found, 0, sizeof found);
    XWindowAttributes wa;
    if (reveal) {
        /* reveal the dock like --taskbar-geometry does */
        XWarpPointer(d, None, root, 0, 0, 0, 0,
                     DisplayWidth(d, DefaultScreen(d)) / 2, H - 1);
        XFlush(d);
        { struct timespec ts = { 0, 500000000 }; nanosleep(&ts, nullptr); }
    }
    if (XQueryTree(d, root, &rret, &pret, &children, &n)) {
        for (unsigned i = 0; i < n; i++) {
            if (!XGetWindowAttributes(d, children[i], &wa))
                continue;
            if (wa.override_redirect && wa.class == InputOutput &&
                    wa.map_state == IsViewable && wa.y > H / 2 &&
                    wa.width >= 40 && (!best || wa.y > found.y)) {
                best = children[i];
                found = wa;
            }
        }
        XFree(children);
    }
    *ox = found.x;
    *oy = found.y;
    return best;
}

int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(nullptr);
    if (!d) {
        fprintf(stderr, "no display\n");
        return 1;
    }
    Window root = DefaultRootWindow(d);

    if (argc >= 2 && strcmp(argv[1], "--list") == 0) {
        Atom list = XInternAtom(d, "_NET_CLIENT_LIST", False);
        Atom type;
        int fmt;
        unsigned long nitems, bytes;
        unsigned char *data = nullptr;
        Window act = active_window(d);
        if (XGetWindowProperty(d, root, list, 0, 64, False, XA_WINDOW,
                                &type, &fmt, &nitems, &bytes,
                                &data) != Success || !data) {
            printf("no clients\n");
            return 0;
        }
        Window *clients = (Window *)data;
        printf("active: 0x%lx\n", act);
        for (unsigned long i = 0; i < nitems; i++) {
            Window w = clients[i];
            Window parent = None, rret, *kids;
            unsigned nk;
            if (XQueryTree(d, w, &rret, &parent, &kids, &nk)) {
                if (kids) XFree(kids);
            }
            XWindowAttributes fwa;
            bool frame_mapped = false;
            int fx = 0, fy = 0, fw = 0, fh = 0;
            if (parent != None &&
                    XGetWindowAttributes(d, parent, &fwa)) {
                frame_mapped = (fwa.map_state == IsViewable);
                fx = fwa.x; fy = fwa.y; fw = fwa.width; fh = fwa.height;
            }
            printf("client 0x%lx frame 0x%lx mapped=%d geom=%d,%d %dx%d "
                   "state=%ld active=%s title=\"",
                   w, parent, frame_mapped ? 1 : 0, fx, fy, fw, fh,
                   wm_state_of(d, w), (w == act) ? "YES" : "no");
            print_title(d, w);
            printf("\"\n");
        }
        XFree(data);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--active") == 0) {
        Window act = active_window(d);
        printf("0x%lx ", act);
        if (act != None)
            print_title(d, act);
        printf("\n");
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--dock") == 0) {
        int ox, oy;
        Window dock = find_dock_ex(d, &ox, &oy, 1);
        if (!dock) {
            printf("no dock\n");
            return 1;
        }
        XWindowAttributes wa;
        XGetWindowAttributes(d, dock, &wa);
        printf("dock 0x%lx %d %d %d %d\n", dock, wa.x, wa.y,
               wa.width, wa.height);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 4 && strcmp(argv[1], "--click-dock") == 0) {
        int px = atoi(argv[2]);
        int py = atoi(argv[3]);
        int ox, oy;
        int reveal = !(argc >= 5 && strcmp(argv[4], "fast") == 0);
        Window dock = find_dock_ex(d, &ox, &oy, reveal);
        if (!dock) {
            fprintf(stderr, "no dock\n");
            return 1;
        }
        XButtonEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = ButtonPress;
        ev.display = d;
        ev.window = dock;
        ev.root = root;
        ev.subwindow = None;
        ev.time = CurrentTime;
        ev.x = px - ox;
        ev.y = py - oy;
        ev.x_root = px;
        ev.y_root = py;
        ev.same_screen = True;
        ev.button = Button1;
        ev.state = 0;
        XSendEvent(d, dock, False, ButtonPressMask, (XEvent *)&ev);
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--warp") == 0 && argc >= 4) {
        XWarpPointer(d, None, root, 0, 0, 0, 0, atoi(argv[2]), atoi(argv[3]));
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    /* send a synthetic MotionNotify to the dock strip */
    if (argc >= 4 && strcmp(argv[1], "--motion-dock") == 0) {
        int px = atoi(argv[2]), py = atoi(argv[3]);
        int ox, oy;
        Window dock = find_dock_ex(d, &ox, &oy, 0);
        if (!dock) {
            fprintf(stderr, "no dock\n");
            return 1;
        }
        XMotionEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = MotionNotify;
        ev.display = d;
        ev.window = dock;
        ev.root = root;
        ev.subwindow = None;
        ev.time = CurrentTime;
        ev.x = px - ox;
        ev.y = py - oy;
        ev.x_root = px;
        ev.y_root = py;
        ev.same_screen = True;
        ev.is_hint = NotifyNormal;
        ev.state = 0;
        XSendEvent(d, dock, False, PointerMotionMask, (XEvent *)&ev);
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    /* find the preview popup: small OR strip above the dock */
    if (argc >= 2 && strcmp(argv[1], "--preview") == 0) {
        Window rret, pret, *children;
        unsigned n;
        int H = DisplayHeight(d, DefaultScreen(d));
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
                        wa.y < H - 100 && wa.y > 100 &&
                        wa.width >= 120 && wa.width < 1000 &&
                        wa.height >= 60 && wa.height < 250 &&
                        (!best || wa.y > found.y)) {
                    best = children[i];
                    found = wa;
                }
            }
            XFree(children);
        }
        if (!best) {
            printf("no preview\n");
            return 1;
        }
        printf("preview 0x%lx %d %d %d %d\n", best, found.x, found.y,
               found.width, found.height);
        XCloseDisplay(d);
        return 0;
    }

    /* click the preview window at a screen point */
    if (argc >= 4 && strcmp(argv[1], "--click-preview") == 0) {
        int px = atoi(argv[2]), py = atoi(argv[3]);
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
                        px >= wa.x && px < wa.x + wa.width &&
                        py >= wa.y && py < wa.y + wa.height &&
                        wa.width >= 120 && wa.width < 1000 &&
                        wa.height >= 60 && wa.height < 250) {
                    best = children[i];
                    found = wa;
                }
            }
            XFree(children);
        }
        if (!best) {
            fprintf(stderr, "no preview at %d,%d\n", px, py);
            return 1;
        }
        XButtonEvent ev;
        memset(&ev, 0, sizeof ev);
        ev.type = ButtonPress;
        ev.display = d;
        ev.window = best;
        ev.root = root;
        ev.subwindow = None;
        ev.time = CurrentTime;
        ev.x = px - found.x;
        ev.y = py - found.y;
        ev.x_root = px;
        ev.y_root = py;
        ev.same_screen = True;
        ev.button = Button1;
        ev.state = 0;
        XSendEvent(d, best, False, ButtonPressMask, (XEvent *)&ev);
        XFlush(d);
        XCloseDisplay(d);
        return 0;
    }

    fprintf(stderr,
            "usage: %s --list | --active | --dock | --click-dock X Y |"
            " --warp X Y | --motion-dock X Y | --preview |"
            " --click-preview X Y\n",
            argv[0]);
    XCloseDisplay(d);
    return 1;
}
