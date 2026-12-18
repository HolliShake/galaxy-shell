/*
 * wallpaper.c — the galaxy backdrop (Compositor/): a procedurally
 * generated scene rendered once into a software buffer.
 *
 * [wallpaper] mode picks the static base:
 *   tech     supplied Gruvbox technical line-art wallpaper
 *   nebula   the full galaxy (deep-space gradient + nebula clouds +
 *            milky-way band + baked star glows) — the default
 *   gradient just the deep-space gradient, for very slow machines
 *   solid    a single flat color from [wallpaper] color (#rrggbb)
 *   image    a user picture from [wallpaper] image, fitted to the
 *            screen by [wallpaper] fit (cover / contain / fill / tile)
 *
 * [wallpaper] aurora toggles two static aurora curtains and
 * [wallpaper] stars (0..400) sizes the static starfield. Every parameter is live: the
 * Settings GUI calls wallpaper_reapply() and the next frame shows it.
 *
 * The static part is generated once at startup (or on reapply) and
 * uploaded as a pixmap; no wallpaper layer advances over time.
 */
#include "galaxy/galaxy.h"
#include <ctype.h>
#include <cairo/cairo.h>

/*
 * Star — one star of the static starfield. Phase gives it a fixed
 * deterministic brightness; tint
 * picks one of three colors (ice / white / pink).
 */
typedef struct Star {
    int    x, y;          /* position in screen pixels            */
    int    size;          /* 1-3 px squares                        */
    int    base, amp;      /* fixed brightness in 0..255            */
    double phase, speed;  /* deterministic phase; retained for ABI  */
    int    tint;            /* 0 = ice blue, 1 = white, 2 = pink   */
} Star;

#define MAX_STARS   400

static uint8_t  *neb          = nullptr;   /* BGRA scanlines */
static int       neb_w, neb_h;             /* buffer size     */
static Pixmap    neb_pix     = None;       /* uploaded base   */
static Picture   neb_pic     = None;       /* render source   */
static Star     *stars       = nullptr;    /* the starfield   */
static int       n_stars     = 0;          /* stars in use    */
/* perf counters shared with the compositor (GALAXY_PERF_DEBUG=1) */
extern unsigned long long dbg_ticks;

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
/* Config helpers                                                       */
/* ------------------------------------------------------------------ */

/*
 * wallpaper_mode() — 0 = nebula, 1 = gradient, 2 = solid; cached per
 * config generation so the Settings GUI can change it live.
 */
static int wallpaper_mode(void)
{
    static int mode = -1;
    static unsigned gen = 0;
    if (mode < 0 || gen != config_generation()) {
        const char *m = cfg_str("wallpaper.mode", DEFAULT_CONFIG_WALLPAPER_MODE);
        mode = strcmp(m, "tech") == 0 ? 3 :
               strcmp(m, "solid") == 0 ? 2 :
               strcmp(m, "image") == 0 ? 4 :
               strcmp(m, "gradient") == 0 ? 1 : 0;
        gen = config_generation();
    }
    return mode;
}

/* [wallpaper] image — an absolute path to a user picture (mode =
 * image).  [wallpaper] fit picks how it meets the screen:
 *   cover   scale up and crop to fill (the default)
 *   contain scale to fit inside, bars of [wallpaper] color around
 *   fill    stretch to the exact screen size
 *   tile    repeat at natural size, anchored top-left            */
enum { WP_FIT_COVER, WP_FIT_CONTAIN, WP_FIT_FILL, WP_FIT_TILE };

static int wallpaper_fit(void)
{
    static int fit = -1;
    static unsigned gen = 0;
    if (fit < 0 || gen != config_generation()) {
        const char *f = cfg_str("wallpaper.fit",
                                DEFAULT_CONFIG_WALLPAPER_FIT);
        fit = strcmp(f, "contain") == 0 ? WP_FIT_CONTAIN :
              strcmp(f, "fill") == 0 ? WP_FIT_FILL :
              strcmp(f, "tile") == 0 ? WP_FIT_TILE : WP_FIT_COVER;
        gen = config_generation();
    }
    return fit;
}

/*
 * gen_image_base() — the custom-image static base (mode = image):
 * decode [wallpaper] image through the icon loader (PNG/XPM/gdk-pixbuf
 * — whatever is compiled in), composite it over the [wallpaper] color
 * according to the fit mode, and hand the scanlines back in <neb>.
 * Returns false when the image is missing or undecodable — the caller
 * falls back to the solid color so a typo never leaves a black screen.
 */
static bool gen_image_base(int w, int h)
{
    const char *path = cfg_str("wallpaper.image",
                               DEFAULT_CONFIG_WALLPAPER_IMAGE);
    if (!path || !*path)
        return false;
    cairo_surface_t *img = icon_surface(path, 0);
    if (!img || cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) {
        if (img)
            cairo_surface_destroy(img);
        fprintf(stderr, GALAXY_NAME
                ": wallpaper image '%s' could not be decoded; "
                "using the solid color\n", path);
        return false;
    }
    int iw = cairo_image_surface_get_width(img);
    int ih = cairo_image_surface_get_height(img);
    if (iw <= 0 || ih <= 0) {
        cairo_surface_destroy(img);
        return false;
    }

    cairo_surface_t *target =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(target);

    /* the backing fill: the configured solid color, so contain/tile
     * bars match the theme instead of flashing black */
    unsigned r = 0x28, g = 0x32, b = 0x3f;
    const char *hex = cfg_str("wallpaper.color", "#28323f");
    if (hex[0] == '#' && strlen(hex) >= 7 &&
            isxdigit((unsigned char)hex[1])) {
        unsigned v = (unsigned)strtoul(hex + 1, nullptr, 16);
        r = (v >> 16) & 0xff;
        g = (v >> 8) & 0xff;
        b = v & 0xff;
    }
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgb(cr, r / 255.0, g / 255.0, b / 255.0);
    cairo_paint(cr);

    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    switch (wallpaper_fit()) {
    case WP_FIT_FILL:
        cairo_scale(cr, (double)w / iw, (double)h / ih);
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_paint(cr);
        break;
    case WP_FIT_TILE:
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_pattern_set_extend(cairo_get_source(cr),
                                 CAIRO_EXTEND_REPEAT);
        cairo_paint(cr);
        break;
    case WP_FIT_CONTAIN: {
        double scale = fmin((double)w / iw, (double)h / ih);
        cairo_translate(cr, (w - iw * scale) / 2.0,
                        (h - ih * scale) / 2.0);
        cairo_scale(cr, scale, scale);
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_paint(cr);
        break;
    }
    default: {                              /* cover */
        double scale = fmax((double)w / iw, (double)h / ih);
        cairo_translate(cr, (w - iw * scale) / 2.0,
                        (h - ih * scale) / 2.0);
        cairo_scale(cr, scale, scale);
        cairo_set_source_surface(cr, img, 0, 0);
        cairo_paint(cr);
        break;
    }
    }

    cairo_destroy(cr);
    cairo_surface_flush(target);
    neb = xmalloc((size_t)w * h * 4);
    unsigned char *pixels = cairo_image_surface_get_data(target);
    int stride = cairo_image_surface_get_stride(target);
    for (int y = 0; y < h; y++)
        memcpy(neb + (size_t)y * w * 4,
               pixels + (size_t)y * stride, (size_t)w * 4);
    cairo_surface_destroy(target);
    cairo_surface_destroy(img);
    return true;
}

static bool aurora_enabled(void)
{
    return cfg_bool("wallpaper.aurora", DEFAULT_CONFIG_WALLPAPER_AURORA);
}

static int star_count(void)
{
    return cfg_int("wallpaper.stars", DEFAULT_CONFIG_WALLPAPER_STARS, 0, 400);
}

/* ------------------------------------------------------------------ */
/* Static base generation                                               */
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
 * base_pixel() — the color of one pixel of the static base at
 * normalized (tx, ty): the gradient for mode nebula/gradient, the flat
 * color for mode solid (with a faint vertical vignette so it does not
 * look like a test card).
 */
static void base_pixel(double tx, double ty, int mode,
                       double *r, double *g, double *b)
{
    if (mode == 2) {                         /* flat color + vignette */
        /* parse the hex color once per config generation, not per pixel */
        static unsigned v = 0;
        static unsigned vgen = 0;
        if (!v || vgen != config_generation()) {
            v = 0x28323f;
            const char *hex = cfg_str("wallpaper.color", "#28323f");
            if (hex[0] == '#' && strlen(hex) >= 7 &&
                    isxdigit((unsigned char)hex[1]))
                v = (unsigned)strtoul(hex + 1, nullptr, 16);
            vgen = config_generation();
        }
        *r = (v >> 16) & 0xff;
        *g = (v >> 8) & 0xff;
        *b = v & 0xff;
        double d = sqrt((tx - 0.5) * (tx - 0.5) + (ty - 0.5) * (ty - 0.5)) * 1.5;
        double vv = 1.0 - 0.18 * fmin(1.0, d);
        *r *= vv; *g *= vv; *b *= vv;
        return;
    }

    /* deep-space vertical gradient: near black -> indigo -> violet */
    if (ty < 0.55) {                  /* upper half: darker */
        double t = ty / 0.55;
        *r = 0x03 + (0x0b - 0x03) * t;
        *g = 0x05 + (0x0a - 0x05) * t;
        *b = 0x12 + (0x28 - 0x12) * t;
    } else {                          /* lower half: lighter */
        double t = (ty - 0.55) / 0.45;
        *r = 0x0b + (0x15 - 0x0b) * t;
        *g = 0x0a + (0x0d - 0x0a) * t;
        *b = 0x28 + (0x3a - 0x28) * t;
    }

    if (mode != 0)
        return;                         /* gradient stops here */

    /* nebula clouds */
    for (size_t i = 0; i < sizeof clouds / sizeof clouds[0]; i++) {
        double dx = tx - clouds[i].cx, dy = ty - clouds[i].cy;
        double d = sqrt(dx * dx + dy * dy);   /* distance to core */
        double f = clouds[i].intensity * exp(-(d * d) / (clouds[i].r * clouds[i].r));
        *r += clouds[i].cr * f;                /* gaussian falloff */
        *g += clouds[i].cg * f;
        *b += clouds[i].cb * f;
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
        *r += f * 0.65; *g += f * 0.8; *b += f;
    }

    /* soft vignette */
    {
        double dx = tx - 0.5, dy = ty - 0.5;
        double d = sqrt(dx * dx + dy * dy) * 1.5;
        double v = 1.0 - 0.30 * fmin(1.0, d);    /* darken corners */
        *r *= v; *g *= v; *b *= v;
    }
}

/*
 * gen_base() — render the static base into the BGRA buffer <neb>
 * (w × h pixels).  In nebula mode a handful of bright stars with
 * baked-in glow are sprinkled over it afterwards.
 */
static void gen_base(int w, int h, int mode, double animation_time)
{
    if (mode == 4) {
        /* the custom user image; on failure degrade to the solid
         * color rather than a black screen */
        if (gen_image_base(w, h))
            return;
        mode = 2;
    }
    if (mode == 3) {
        cairo_surface_t *source = tech_wallpaper_render(animation_time);
        cairo_surface_t *target =
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        cairo_t *cr = cairo_create(target);
        if (source &&
                cairo_surface_status(source) == CAIRO_STATUS_SUCCESS) {
            int source_w = cairo_image_surface_get_width(source);
            int source_h = cairo_image_surface_get_height(source);
            double sx = (double)w / source_w;
            double sy = (double)h / source_h;
            double scale = fmax(sx, sy);
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
            cairo_translate(cr, (w - source_w * scale) / 2.0,
                            (h - source_h * scale) / 2.0);
            cairo_scale(cr, scale, scale);
            cairo_set_source_surface(cr, source, 0, 0);
            cairo_paint(cr);
        } else {
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
            cairo_set_source_rgb(cr, 0x1d / 255.0, 0x20 / 255.0,
                                 0x21 / 255.0);
            cairo_paint(cr);
        }
        cairo_destroy(cr);
        cairo_surface_destroy(source);
        cairo_surface_flush(target);
        neb = xmalloc((size_t)w * h * 4);
        unsigned char *pixels = cairo_image_surface_get_data(target);
        int stride = cairo_image_surface_get_stride(target);
        for (int y = 0; y < h; y++)
            memcpy(neb + (size_t)y * w * 4,
                   pixels + (size_t)y * stride, (size_t)w * 4);
        cairo_surface_destroy(target);
        return;
    }

    neb = xmalloc((size_t)w * h * 4);          /* BGRA, 4 bytes/px */
    for (int y = 0; y < h; y++) {              /* every scanline */
        double ty = (double)y / (h - 1);       /* 0..1 top→bottom */
        for (int x = 0; x < w; x++) {          /* every pixel    */
            double tx = (double)x / (w - 1);  /* 0..1 left→right */
            double r, g, b;
            base_pixel(tx, ty, mode, &r, &g, &b);
            uint8_t *px4 = &neb[((size_t)y * w + x) * 4];  /* BGRA out */
            px4[0] = (uint8_t)fmin(255.0, b);
            px4[1] = (uint8_t)fmin(255.0, g);
            px4[2] = (uint8_t)fmin(255.0, r);
            px4[3] = 0xff;                     /* fully opaque */
        }
    }

    if (mode != 0)
        return;                                /* glow stars: nebula only */

    /* a handful of bright stars with glow baked into the base */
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
 * roll_starfield() — (re)fill the starfield for the configured count.
 * The array is allocated once and grown on demand; shrinking only
 * lowers n_stars.
 */
static void roll_starfield(void)
{
    int want = star_count();
    if (want > 0) {
        Star *grown = realloc(stars, (size_t)want * sizeof *stars);
        if (grown)
            stars = grown;
        if (!stars)
            return;
    }
    n_stars = 0;
    while (n_stars < want && n_stars < MAX_STARS) {
        Star *s = &stars[n_stars];            /* fill the starfield */
        s->x = (int)(frand() * neb_w);
        s->y = (int)(frand() * neb_h);
        s->size = frand() < 0.80 ? 1 : (frand() < 0.7 ? 2 : 3);
        s->base = 90 + (int)(frand() * 100);  /* mid brightness   */
        s->amp = 50 + (int)(frand() * 70);    /* fixed variance   */
        s->phase = frand() * M_PI * 2.0;
        s->speed = 0.6 + frand() * 2.2;
        s->tint = (int)(frand() * 3.0);
        n_stars++;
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

static void bake_static_overlays(void);

/*
 * release_static() — free the current static base and its uploads.
 */
static void release_static(void)
{
    compositor_release_wallpaper_texture();
    if (neb_pic)
        XRenderFreePicture(dpy, neb_pic);
    if (neb_pix)
        XFreePixmap(dpy, neb_pix);
    neb_pic = None;
    neb_pix = None;
    free(neb);
    neb = nullptr;
}

Pixmap wallpaper_pixmap(void)
{
    return neb_pix;
}

/*
 * build_static() — (re)generate everything the current config asks
 * for: the base buffer at the exact screen size, the starfield, and
 * — on the composited path — the uploaded nebula picture.
 */
static void build_static(void)
{
    release_static();
    neb_w = sw;
    neb_h = sh;

    int mode = wallpaper_mode();
    gen_base(neb_w, neb_h, mode, 0.0);
    if (mode != 4)                        /* no stars over a user image */
        roll_starfield();

    if (g_composite) {
        upload(32, g_argb_visual, &neb_pix, &neb_pic);
        bake_static_overlays();
        /* a fresh backdrop means every pixel on screen is wrong */
        compositor_damage_rect(0, 0, sw, sh);
    }
}

/*
 * wallpaper_init() — one-time entry point from the compositor setup.
 */
void wallpaper_init(void)
{
    build_static();
    if (!g_composite)
        wallpaper_install_root_background();
}

/*
 * wallpaper_reapply() — the Settings GUI changed a [wallpaper] key:
 * regenerate the static base and, on the software path, reinstall it
 * as the root background.  On the composited path the next painted
 * frame simply uses the new pictures.
 */
void wallpaper_reapply(void)
{
    build_static();
    if (!g_composite)
        wallpaper_install_root_background();
}

/*
 * wallpaper_install_root_background() — software fallback: upload the
 * base in the screen's depth and make it the root background so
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
/* Static overlays: curtains and stars                                  */
/* ------------------------------------------------------------------ */

/*
 * curtain() — draw one aurora ribbon: a wavy horizontal band whose top
 * edge undulates (two fixed sine waves) and whose color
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

static void bake_static_overlays(void)
{
    /* tech and image modes own every pixel — no aurora or stars over
     * a user picture or the line-art wallpaper */
    if (!neb_pic || wallpaper_mode() == 3 || wallpaper_mode() == 4)
        return;
    if (aurora_enabled()) {
        curtain(neb_pic, 0.0, sh * 0.24, 130,
                34, 0.0089, 0.55, 22, 0.0041, 0.33,
                0x7b, 0x4d, 0xff, 0xff, 0x4d, 0x9d, 34);
        curtain(neb_pic, 0.0, sh * 0.13, 95,
                46, 0.0072, 0.71, 28, 0.0053, 0.47,
                0x00, 0xd4, 0xff, 0x7b, 0x4d, 0xff, 46);
    }
    for (int i = 0; i < n_stars; i++) {
        Star *s = &stars[i];
        int br = s->base + (int)(s->amp * sin(s->phase));
        if (br <= 24)
            continue;
        int r, g, b;
        switch (s->tint) {
        case 0:  r = br * 0.78; g = br * 0.90; b = br;        break;
        case 2:  r = br;        g = br * 0.78; b = br * 0.92; break;
        default: r = br;        g = br;        b = br;         break;
        }
        XRenderColor c = rc8(r, g, b, br);
        XRenderFillRectangle(dpy, PictOpOver, neb_pic, &c,
                             s->x, s->y, (unsigned)s->size,
                             (unsigned)s->size);
    }
    XFlush(dpy);
}

/*
 * wallpaper_paint() — redraw the static backdrop into damaged regions.
 */
void wallpaper_paint(Picture onto)
{
    if (neb_pic) {                            /* static base */
        XRenderComposite(dpy, PictOpSrc, neb_pic, None, onto,
                          0, 0, 0, 0, 0, 0, (unsigned)sw, (unsigned)sh);
    }
}

/*
 * wallpaper_shutdown() — free every pixel of the backdrop at exit.
 */
void wallpaper_shutdown(void)
{
    release_static();
    free(stars);
    stars = nullptr;
    n_stars = 0;
}
