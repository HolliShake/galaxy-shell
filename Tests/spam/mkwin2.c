/*
 * mkwin2.c — a slow, realistic client: no background_pixel (nothing is
 * painted automatically by the server), it redraws its content only in
 * response to Expose events, after a small artificial delay — the way a
 * real application responds to being resized.  If the compositor loses
 * the damage notification for that redraw, the window stays blank.
 */
#define _POSIX_C_SOURCE 199309L
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void paint(Display *d, Window w, GC gc, int width, int height,
                  unsigned long color)
{
    /* simulate the app taking a moment to compose its frame */
    struct timespec ts = { 0, 90 * 1000 * 1000 };   /* 90 ms */
    nanosleep(&ts, NULL);
    XSetForeground(d, gc, color);
    XFillRectangle(d, w, gc, 0, 0, (unsigned)width, (unsigned)height);
    XSetForeground(d, gc, 0xffffff);
    for (int i = 8; i < width - 8 && i < height - 8; i += 24)
        XDrawLine(d, w, gc, i, 8, i, height - 8);
    XFlush(d);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr,
                "usage: %s CLASS TITLE COLOR(0xRRGGBB) [X Y W H] [DELAY_MS]\n",
                argv[0]);
        return 1;
    }
    Display *d = XOpenDisplay(NULL);
    if (!d)
        return 1;
    Window root = DefaultRootWindow(d);
    int x = argc >= 7 ? atoi(argv[4]) : 80;
    int y = argc >= 7 ? atoi(argv[5]) : 80;
    int w = argc >= 8 ? atoi(argv[6]) : 400;
    int h = argc >= 8 ? atoi(argv[7]) : 300;
    unsigned long color = strtoul(argv[3], NULL, 0);

    XSetWindowAttributes attrs;
    attrs.background_pixmap = None;      /* nothing painted for free */
    attrs.event_mask = StructureNotifyMask | ExposureMask;
    Window win = XCreateWindow(d, root, x, y, (unsigned)w, (unsigned)h,
                               0, CopyFromParent, InputOutput, CopyFromParent,
                               CWBackPixmap | CWEventMask, &attrs);
    XClassHint class = { .res_class = argv[1], .res_name = argv[1] };
    XSetClassHint(d, win, &class);
    XStoreName(d, win, argv[2]);
    Atom prot = XInternAtom(d, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(d, win, &prot, 1);
    GC gc = XCreateGC(d, win, 0, NULL);
    XMapWindow(d, win);
    XFlush(d);
    printf("mapped 0x%lx class=%s\n", win, argv[1]);
    fflush(stdout);

    for (;;) {
        XEvent e;
        while (XPending(d)) {
            XNextEvent(d, &e);
            if (e.type == ClientMessage) {
                XCloseDisplay(d);
                return 0;
            }
            if (e.type == Expose && e.xexpose.count == 0)
                paint(d, win, gc, e.xexpose.width, e.xexpose.height, color);
            if (e.type == ConfigureNotify)
                XClearArea(d, win, 0, 0, 1, 1, True);  /* ask for repaint */
        }
        struct timespec ts = { 0, 50000000 };
        nanosleep(&ts, NULL);
    }
}
