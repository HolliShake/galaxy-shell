/*
 * overlap-test.c — a plain, managed toplevel for the chrome z-order
 * regression test.  Creates a distinctive diagonal-striped window at a
 * caller-chosen geometry, maps it, and stays alive until killed.  The
 * shell's WM will decorate it (frame + title bar) exactly like any app.
 *
 * Usage: overlap-test X Y W H
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int x = argc > 1 ? atoi(argv[1]) : 100;
    int y = argc > 2 ? atoi(argv[2]) : 100;
    int w = argc > 3 ? atoi(argv[3]) : 400;
    int h = argc > 4 ? atoi(argv[4]) : 300;

    Display *d = XOpenDisplay(NULL);
    if (!d) { fprintf(stderr, "no display\n"); return 1; }

    Window win = XCreateSimpleWindow(d, DefaultRootWindow(d),
                                     x, y, (unsigned)w, (unsigned)h,
                                     0, 0, 0x4488cc);
    XStoreName(d, win, "overlap-test");
    XSelectInput(d, win, StructureNotifyMask);

    /* honor a USPosition-like placement so the WM adopts our geometry */
    XSizeHints sh = { 0 };
    sh.flags = USPosition | USSize;
    sh.x = x; sh.y = y; sh.width = w; sh.height = h;
    XSetWMNormalHints(d, win, &sh);

    XMapWindow(d, win);

    XFlush(d);
    /* keep the window alive; repaint nothing (the background is solid) */
    for (;;)
        pause();
    return 0;
}
