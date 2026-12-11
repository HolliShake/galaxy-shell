/*
 * xshot.c — tiny screenshot tool (Tools/): dumps the root window to a
 * binary PPM (P6).  Used by Tests/smoke.sh to verify the shell visually.
 *
 * Usage: xshot [out.ppm]      (default: galaxy.ppm)
 *
 * Reads the whole root window with XGetImage and writes it row by row
 * as R,G,B bytes.  Works under both the composited and fallback paths:
 * in composited mode the root buffer already contains the fully
 * composited scene.
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdio.h>
#include <string.h>

/*
 * main() — connect, grab the root window pixels, write the PPM.
 * No arguments beyond the optional output path; failures exit(1) with
 * a message so smoke.sh reports them.
 */
int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(nullptr);
    if (!d) {
        fprintf(stderr, "xshot: cannot open display\n");
        return 1;
    }
    Window root = DefaultRootWindow(d);
    int scr = DefaultScreen(d);
    int w = DisplayWidth(d, scr);
    int h = DisplayHeight(d, scr);

    /* whole-screen read: AllPlanes, ZPixmap byte order */
    XImage *img = XGetImage(d, root, 0, 0, w, h, AllPlanes, ZPixmap);
    if (!img) {
        fprintf(stderr, "xshot: XGetImage failed\n");
        return 1;
    }

    const char *out = (argc > 1) ? argv[1] : "galaxy.ppm";
    FILE *f = fopen(out, "wb");
    if (!f) {
        perror("xshot: fopen");
        return 1;
    }
    /* P6 header: magic, dimensions, max channel value */
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; y++) {          /* every scanline... */
        for (int x = 0; x < w; x++) {      /* ...every pixel */
            unsigned long px = XGetPixel(img, x, y);
            unsigned char rgb[3] = {
                (unsigned char)((px >> 16) & 0xff),   /* red   */
                (unsigned char)((px >> 8) & 0xff),    /* green */
                (unsigned char)(px & 0xff),          /* blue  */
            };
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
    XDestroyImage(img);
    XCloseDisplay(d);
    return 0;
}
