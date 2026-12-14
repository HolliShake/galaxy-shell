/*
 * selbox-test.c — the translucent "selection box" client (Tests/).
 *
 * A 32-bit ARGB window (the visual GTK CSD clients and compositing
 * toolkits use) with a white background, into which a 50 %-alpha blue
 * rectangle is filled through XRender — exactly the shape of a file
 * manager's rubber band when selecting multiple files.  The smoke
 * suite screenshots the screen and asserts the band still composites
 * as a 50 % blend ((127,127,255)-ish), i.e. that neither the WM frame
 * nor the compositor turned the client's translucency opaque.
 *
 * Also draws the same band into a plain 24-bit window so both visual
 * depths are covered.  Lives on screen for two seconds.
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrender.h>
#include <unistd.h>

int main(void)
{
    Display *d = XOpenDisplay(NULL);
    if (!d)
        return 1;
    Window root = DefaultRootWindow(d);
    int scr = DefaultScreen(d);

    XVisualInfo v32;
    if (!XMatchVisualInfo(d, scr, 32, TrueColor, &v32))
        return 2;                    /* no ARGB visual: nothing to test */

    Window w32 = XCreateWindow(d, root, 100, 100, 300, 200, 0,
                               v32.depth, InputOutput, v32.visual,
                               CWBackPixel | CWBorderPixel | CWColormap,
                               &(XSetWindowAttributes){
                                   .background_pixel = 0xffffffff,
                                   .border_pixel = 0,
                                   .colormap = XCreateColormap(d, root,
                                               v32.visual, AllocNone),
                               });
    XStoreName(d, w32, "selection-argb");
    XMapWindow(d, w32);

    Window w24 = XCreateSimpleWindow(d, root, 500, 100, 300, 200, 0, 0,
                                     0xffffff);
    XStoreName(d, w24, "selection-rgb");
    XMapWindow(d, w24);
    XFlush(d);
    sleep(1);                        /* let the WM frame both windows */

    /* the rubber bands: 50 % blue over the white backgrounds */
    XRenderColor half = { .red = 0, .green = 0, .blue = 0xffff,
                          .alpha = 0x8000 };
    XRenderPictFormat *f32 = XRenderFindVisualFormat(d, v32.visual);
    if (f32) {
        Picture p = XRenderCreatePicture(d, w32, f32, 0, NULL);
        XRenderFillRectangle(d, PictOpOver, p, &half, 40, 40, 200, 100);
    }
    XRenderPictFormat *f24 =
        XRenderFindVisualFormat(d, DefaultVisual(d, scr));
    if (f24) {
        Picture p = XRenderCreatePicture(d, w24, f24, 0, NULL);
        XRenderFillRectangle(d, PictOpOver, p, &half, 40, 40, 200, 100);
    }
    XFlush(d);
    sleep(2);                        /* stay on screen for the shot */
    return 0;
}
