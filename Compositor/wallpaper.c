/*
 * wallpaper.c — the galaxy backdrop (Compositor/): a procedurally
 * generated nebula rendered once into a software buffer (deep-space
 * gradient + nebula clouds + milky-way band + bright stars), plus two
 * animated aurora curtains and a twinkling starfield painted live
 * every frame with XRender.
 *
 * The static part (nebula) is expensive — per-pixel gaussian sums — so
 * it is generated once at startup and uploaded as a pixmap; the
 * animated parts (curtains, ~170 twinkling stars) are cheap enough to
 * repaint at the compositor's frame rate.
 */
#include "galaxy/galaxy.h"

/*
 * Star — one twinkling star of the live starfield.  Brightness swings
 * between base−amp and base+amp with a per-star phase and speed; tint
 * picks one of three colors (ice / white / pink).
 */
typedef struct Star {
    int    x, y;          /* position in screen pixels            */
    int    size;          /* 1-3 px squares                        */
    int    base, amp;      /* twinkle brightness in 0..255         */
    double phase, speed;  /* animation phase and rate              */
    int    tint;            /* 0 = ice blue, 1 = white, 2 = pink   */
} Star;

static uint8_t  *neb          = nullptr;   /* BGRA scanlines */
static int       neb_w, neb_h;             /* nebula size    */
static Pixmap    neb_pix     = None;       /* uploaded nebula */
static Picture   neb_pic     = None;       /* render source   */
static Star      stars[170];                /* the starfield   */
static int       n_stars     = 0;           /* stars in use    */

/* deterministic PRNG so the galaxy is the same every launch */
static uint32_t rs = 0x6d2b79f5;
static uint32_t rnd(void)
{
    uint32_t x = rs;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;  /* xorshift32 round */
    return rs = x;
}
/*
 * frand() — one uniform double in [0,1) from the PRNG state; every
 * consumer (star placement, brightness, glow) draws through this so
 * the whole galaxy is reproducible run to run.
 */
static double frand(void) { return (double)rnd() / 4294972960.0; }

/* ------------------------------------------------------------------ */
/* Nebula generation                                                    */
/* ------------------------------------------------------------------ */

/*
 * Cloud — one gaussian nebula blob: center (cx, cy) in normalized
 * 0..1 coordinates, radius r, color (cr, cg, cb) and peak intensity.
 */
typedef struct Cloud { double cx, cy, r, cr, cg, cb, intensity; } Cloud;

/* The five nebula clouds that give the backdrop its structure. */
static const Cloud clouds[] = {
    { 0.22, 0.32, 0.30,  0x5a, 0x1f, 0xb0, 0.55 },   /* violet heart    */
    { 0.74, 0.22, 0.26,  0x00, 0x8f, 0xd8, 0.42 },   /* cyan cloud      */
    { 0.60, 0.72, 0.30,  0xc4, 0x2a, 0x8e, 0.40 },   /* magenta haze    */
    { 0.88, 0.66, 0.20,  0x0e, 0x7a, 0x8c, 0.30 },   /* teal wisp       */
    { 0.10, 0.82, 0.22,  0x3c, 0x18, 0x8c, 0.34 },   /* deep violet     */
};

/*
 * gen_nebula() — render the static nebula into the BGRA buffer <neb>
 * (w × h pixels).  Per pixel: the deep-space vertical gradient (near
 * black → indigo → violet), the sum of all gaussian clouds, the
 * milky-way diagonal band (distance to a fixed segment) and a soft
 * vignette.  Afterwards a handful of bright stars with baked-in glow
 * are sprinkled over it.
 */
static void gen_nebula(int w, int h)
{
    neb = xmalloc((size_t)w * h * 4);          /* BGRA, 4 bytes/px */
    for (int y = 0; y < h; y++) {              /* every scanline */
        double ty = (double)y / (h - 1);       /* 0..1 top→bottom */
        for (int x = 0; x < w; x++) {          /* every pixel    */
            double tx = (double)x / (w - 1);  /* 0..1 left→right */

            /* deep-space vertical gradient: near black -> indigo -> violet */
            double r, g, b;
            if (ty < 0.55) {                  /* upper half: darker */
                double t = ty / 0.55;
                r = 0x03 + (0x0b - 0x03) * t;
                g = 0x05 + (0x0a - 0x05) * t;
                b = 0x12 + (0x28 - 0x12) * t;
            } else {                          /* lower half: lighter */
                double t = (ty - 0.55) / 0.45;
                r = 0x0b + (0x15 - 0x0b) * t;
                g = 0x0a + (0x0d - 0x0a) * t;
                b = 0x28 + (0x3a - 0x28) * t;
            }

            /* nebula clouds */
            for (size_t i = 0; i < sizeof clouds / sizeof clouds[0]; i++) {
                double dx = tx - clouds[i].cx, dy = ty - clouds[i].cy;
                double d = sqrt(dx * dx + dy * dy);   /* distance to core */
                double f = clouds[i].intensity * exp(-(d * d) / (clouds[i].r * clouds[i].r));
                r += clouds[i].cr * f;                /* gaussian falloff */
                g += clouds[i].cg * f;
                b += clouds[i].cb * f;
            }

            /* milky-way diagonal band */
            {
                /* distance to the segment (0.1,0.95) -> (0.9,0.1) */
                double px = 0.8, py = -0.85;              /* direction */
                double qx = tx - 0.1, qy = ty - 0.95;
                double u = qx * px + qy * py;             /* projection */
                u = fmax(0.0, fmin(1.0, u / (0.8 * 0.8 + 0.85 * 0.85)));
                double cx = 0.1 + px * u, cy = 0.95 + py * u;  /* nearest point */
                double dx = tx - cx, dy = ty - cy;
                double d = sqrt(dx * dx + dy * dy);
                double f = 12.0 * exp(-(d * d) / (0.00075));   /* thin bright line */
                r += f * 0.65; g += f * 0.8; b += f;
            }

            /* soft vignette */
            {
                double dx = tx - 0.5, dy = ty - 0.5;
                double d = sqrt(dx * dx + dy * dy) * 1.5;
                double v = 1.0 - 0.30 * fmin(1.0, d);    /* darken corners */
                r *= v; g *= v; b *= v;
            }

            uint8_t *px4 = &neb[((size_t)y * w + x) * 4];  /* BGRA out */
            px4[0] = (uint8_t)fmin(255.0, b);
            px4[1] = (uint8_t)fmin(255.0, g);
            px4[2] = (uint8_t)fmin(255.0, r);
            px4[3] = 0xff;                     /* fully opaque */
        }
    }

    /* a handful of bright stars with glow baked into the nebula */
    for (int i = 0; i < 7; i++) {
        int sx = (int)(frand() * w), sy = (int)(frand() * h * 0.9);
        double br = 110 + frand() * 90;        /* peak brightness */
        for (int dy = -9; dy <= 9; dy++) {     /* 19x19 glow patch */
            for (int dx = -9; dx <= 9; dx++) {
                int xx = sx + dx, yy = sy + dy;
                if (xx < 0 || yy < 0 || xx >= w || yy >= h)
                    continue;                   /* clip at the edges */
                double d = sqrt((double)(dx * dx + dy * dy));
                double f = br * exp(-(d * d) / 7.0);   /* glow falloff */
                uint8_t *p = &neb[((size_t)yy * w + xx) * 4];
                p[0] = (uint8_t)fmin(255, p[0] + f * 0.85);
                p[1] = (uint8_t)fmin(255, p[1] + f * 0.95);
                p[2] = (uint8_t)fmin(255, p[2] + f);
                p[3] = 0xff;
            }
        }
        /* the hot core itself */
        if (sx >= 0 && sy >= 0 && sx < w && sy < h) {
            uint8_t *p = &neb[((size_t)sy * w + sx) * 4];
            p[0] = p[1] = p[2] = 255;
        }
    }
}

/*
 * upload() — hand the software buffer to the server as a pixmap.
 *
 * Handles both server byte orders: LSB servers take our BGRA buffer
 * directly (XDestroyImage frees it), MSB servers get a byte-swapped
 * copy first.  Optionally wraps the pixmap in a Picture for XRender.
 */
static void upload(int depth, Visual *visual, Pixmap *pm_out, Picture *pic_out)
{
    bool msb = (ImageByteOrder(dpy) == MSBFirst);
    XImage *img;
    void *data;

    if (!msb) {
        data = neb;                           /* native order already */
        img = XCreateImage(dpy, visual, depth, ZPixmap, 0, (char *)data,
                           neb_w, neb_h, 32, neb_w * 4);
    } else {
        data = xmalloc((size_t)neb_w * neb_h * 4);   /* swapped copy */
        uint8_t *src = neb, *dst = data;
        for (size_t i = 0; i < (size_t)neb_w * neb_h; i++) {   /* every px */
            dst[i * 4 + 0] = src[i * 4 + 2];   /* B */
            dst[i * 4 + 1] = src[i * 4 + 1];   /* G */
            dst[i * 4 + 2] = src[i * 4 + 0];   /* R */
            dst[i * 4 + 3] = 0xff;            /* A */
        }
        img = XCreateImage(dpy, visual, depth, ZPixmap, 0, (char *)data,
                           neb_w, neb_h, 32, neb_w * 4);
    }
    if (!img)
        return;
    img->byte_order = ImageByteOrder(dpy);

    Pixmap pm = XCreatePixmap(dpy, root, (unsigned)neb_w, (unsigned)neb_h,
                              (unsigned)depth);
    GC gc = XCreateGC(dpy, pm, 0, nullptr);
    XPutImage(dpy, pm, gc, img, 0, 0, 0, 0, (unsigned)neb_w, (unsigned)neb_h);
    XFreeGC(dpy, gc);
    XDestroyImage(img);              /* frees data (our buffer for LSB) */
    if (msb) {
        free(neb);
        neb = nullptr;
    } else {
        neb = nullptr;               /* ownership moved to the XImage */
    }

    if (pic_out) {                  /* optional XRender wrapper */
        XRenderPictFormat *fmt;
        if (depth == 32)
            fmt = XRenderFindStandardFormat(dpy, PictStandardARGB32);
        else
            fmt = XRenderFindVisualFormat(dpy, visual);
        if (fmt)
            *pic_out = XRenderCreatePicture(dpy, pm, fmt, 0, nullptr);
    }
    *pm_out = pm;
}

/*
 * wallpaper_init() — build the static parts once: generate the nebula
 * at the exact screen size and roll the starfield (positions, twinkle
 * parameters, tints).  Only the composited path uploads the nebula
 * now; the software path uploads it in
 * wallpaper_install_root_background().
 */
void wallpaper_init(void)
{
    neb_w = sw;
    neb_h = sh;

    gen_nebula(neb_w, neb_h);

    n_stars = 0;
    while (n_stars < (int)(sizeof stars / sizeof stars[0])) {
        Star *s = &stars[n_stars];            /* fill the starfield */
        s->x = (int)(frand() * neb_w);
        s->y = (int)(frand() * neb_h);
        s->size = frand() < 0.80 ? 1 : (frand() < 0.7 ? 2 : 3);
        s->base = 90 + (int)(frand() * 100);  /* mid brightness   */
        s->amp = 50 + (int)(frand() * 70);    /* twinkle swing    */
        s->phase = frand() * M_PI * 2.0;
        s->speed = 0.6 + frand() * 2.2;
        s->tint = (int)(frand() * 3.0);
        n_stars++;
    }

    if (g_composite)
        upload(32, g_argb_visual, &neb_pix, &neb_pic);
}

/*
 * wallpaper_install_root_background() — software fallback: upload the
 * nebula in the screen's depth and make it the root background so
 * something galaxy-colored shows behind uncomposited windows.
 */
void wallpaper_install_root_background(void)
{
    if (neb)
        upload(24, DefaultVisual(dpy, nscreen), &neb_pix, nullptr);
    if (neb_pix) {
        XSetWindowBackgroundPixmap(dpy, root, neb_pix);
        XClearWindow(dpy, root);
    }
}

/* ------------------------------------------------------------------ */
/* Animated paint: curtains + twinkling stars                           */
/* ------------------------------------------------------------------ */

/*
 * curtain() — draw one aurora ribbon: a wavy horizontal band whose top
 * edge undulates (two sine waves drifting with time) and whose color
 * lerps from (r0,g0,b0) to (r1,g1,b1) across the screen.  Drawn as 4 px
 * wide slices, PictOpOver the backdrop, alpha <alpha> breathing with a
 * slow sine.  Called twice by wallpaper_paint: violet/pink behind,
 * cyan/violet in front.
 */
static void curtain(Picture onto, double t, double ybase, double band,
                    double a1, double f1, double s1,
                    double a2, double f2, double s2,
                    int r0, int g0, int b0,     /* curtain color start (RGB)  */
                    int r1, int g1, int b1,     /* curtain color end   (RGB)  */
                    int alpha)
{
    for (int x = 0; x < sw; x += 4) {         /* 4 px slices, left to right */
        double top = ybase
                   + a1 * sin(x * f1 + t * s1)     /* primary wave   */
                   + a2 * sin(x * f2 - t * s2);    /* secondary wave */
        double hh = band + 30.0 * sin(x * 0.017 + t * 1.35);   /* thickness */
        double mix = (double)x / sw;          /* 0..1 across the screen */
        int a = alpha + (int)(16.0 * sin(x * 0.011 + t * 0.7));   /* breathe */
        if (a < 8)
            a = 8;                            /* keep a visible floor */
        XRenderColor c = rc8(
            (int)(r0 + (r1 - r0) * mix),
            (int)(g0 + (g1 - g0) * mix),
            (int)(b0 + (b1 - b0) * mix),
            a);                             /* rc8 premultiplies by alpha */
        if (top < -hh) top = -hh;             /* keep a minimal band */
        XRenderFillRectangle(dpy, PictOpOver, onto, &c, x, (int)top, 4,
                             (unsigned)(hh > 12 ? hh : 12));
    }
}

/*
 * wallpaper_paint() — one animated frame of the backdrop onto the
 * scene picture <onto> at animation time <t> (seconds): the static
 * nebula, two drifting aurora ribbons, then every twinkling star
 * brightened by its own sine.  Called by the compositor every frame
 * and skipped entirely on the software path.
 */
void wallpaper_paint(Picture onto, double t)
{
    if (neb_pic) {                            /* static nebula base */
        XRenderComposite(dpy, PictOpSrc, neb_pic, None, onto,
                          0, 0, 0, 0, 0, 0, (unsigned)sw, (unsigned)sh);
    }

    /* two drifting aurora ribbons: violet->pink behind, cyan->violet front */
    curtain(onto, t, sh * 0.24, 130,
            34, 0.0089, 0.55, 22, 0.0041, 0.33,
            0x7b, 0x4d, 0xff, 0xff, 0x4d, 0x9d, 34);
    curtain(onto, t, sh * 0.13, 95,
            46, 0.0072, 0.71, 28, 0.0053, 0.47,
            0x00, 0xd4, 0xff, 0x7b, 0x4d, 0xff, 46);

    /* twinkling stars */
    for (int i = 0; i < n_stars; i++) {       /* every star, every frame */
        Star *s = &stars[i];
        int br = s->base + (int)(s->amp * sin(t * s->speed + s->phase));
        if (br <= 24)
            continue;                         /* below visibility floor */
        int r, g, b;
        switch (s->tint) {                    /* pick the star color */
        case 0:  r = br * 0.78; g = br * 0.90; b = br;        break; /* ice  */
        case 2:  r = br;        g = br * 0.78; b = br * 0.92; break; /* pink */
        default: r = br;        g = br;        b = br;        break; /* white*/
        }
        XRenderColor c = rc8(r, g, b, br);
        XRenderFillRectangle(dpy, PictOpOver, onto, &c,
                              s->x, s->y, (unsigned)s->size, (unsigned)s->size);
    }
}
