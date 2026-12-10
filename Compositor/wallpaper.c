/*
 * wallpaper.c — the galaxy backdrop (Compositor/): a procedurally
 * generated scene rendered once into a software buffer, plus live
 * animated layers painted every frame with XRender.
 *
 * [wallpaper] mode picks the static base:
 *   tech     supplied Gruvbox technical line-art wallpaper
 *   nebula   the full galaxy (deep-space gradient + nebula clouds +
 *            milky-way band + baked star glows) — the default
 *   gradient just the deep-space gradient, for very slow machines
 *   solid    a single flat color from [wallpaper] color (#rrggbb)
 *
 * [wallpaper] aurora toggles the two drifting aurora curtains,
 * [wallpaper] stars (0..400) sizes the twinkling starfield (0 = none),
 * [wallpaper] shooting adds occasional shooting stars that streak
 * across the sky every few seconds.  Every parameter is live: the
 * Settings GUI calls wallpaper_reapply() and the next frame shows it.
 *
 * The static part is generated once at startup (or on reapply) and
 * uploaded as a pixmap; the animated parts stay cheap enough to
 * repaint at the compositor's frame rate.
 */
#include "galaxy/galaxy.h"
#include <ctype.h>
#include <cairo/cairo.h>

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

/*
 * Shooter — one shooting star: a bright head with a fading tail,
 * launched from a random edge point, living ~0.8 s.  At most two are
 * in flight at once; a new one is drawn (from the PRNG) roughly every
 * 4 s so the sky stays calm.
 */
typedef struct Shooter {
    double x, y;          /* head position, px                    */
    double vx, vy;        /* velocity, px/s                       */
    double t0;            /* paint clock at spawn (s)             */
    double life;          /* total lifetime (s)                   */
    bool   live;
} Shooter;

#define MAX_STARS   400
#define MAX_SHOOTERS 2

static uint8_t  *neb          = nullptr;   /* BGRA scanlines */
static int       neb_w, neb_h;             /* buffer size     */
static Pixmap    neb_pix     = None;       /* uploaded base   */
static Picture   neb_pic     = None;       /* render source   */
static Star     *stars       = nullptr;    /* the starfield   */
static int       n_stars     = 0;          /* stars in use    */
static Shooter   shooters[MAX_SHOOTERS];
/* perf counters shared with the compositor (GALAXY_PERF_DEBUG=1) */
extern unsigned long long dbg_ticks;

static double    cur_t;                    /* tick time currently on screen */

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
               strcmp(m, "gradient") == 0 ? 1 :
               strcmp(m, "solid") == 0 ? 2 : 0;
        gen = config_generation();
    }
    return mode;
}

static bool aurora_enabled(void)
{
    return cfg_bool("wallpaper.aurora", DEFAULT_CONFIG_WALLPAPER_AURORA);
}

static int star_count(void)
{
    return cfg_int("wallpaper.stars", DEFAULT_CONFIG_WALLPAPER_STARS, 0, 400);
}

static bool shooting_enabled(void)
{
    return cfg_bool("wallpaper.shooting", DEFAULT_CONFIG_WALLPAPER_SHOOTING);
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
        s->amp = 50 + (int)(frand() * 70);    /* twinkle swing    */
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

/*
 * release_static() — free the current static base and its uploads.
 */
static void release_static(void)
{
    if (neb_pic)
        XRenderFreePicture(dpy, neb_pic);
    if (neb_pix)
        XFreePixmap(dpy, neb_pix);
    neb_pic = None;
    neb_pix = None;
    free(neb);
    neb = nullptr;
    for (int i = 0; i < MAX_SHOOTERS; i++)
        shooters[i].live = false;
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
    roll_starfield();

    if (g_composite) {
        upload(32, g_argb_visual, &neb_pix, &neb_pic);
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
/* Animated paint: curtains, twinkling stars, shooting stars            */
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
 * maybe_spawn_shooter() — with a gentle probability, launch one
 * shooting star from the upper third of the sky heading down-right
 * (mirrored sometimes for lefties).  Called once per wallpaper tick;
 * the chance scales with the tick rate so a new one leaves roughly
 * every four seconds whatever fps the backdrop runs at.
 */
static void maybe_spawn_shooter(double t, int fps)
{
    if (!shooting_enabled() || !sw)
        return;
    /* one new shooter per ~4 s at most MAX_SHOOTERS in flight */
    if (frand() > 1.0 / (4.0 * (double)fps))
        return;
    for (int i = 0; i < MAX_SHOOTERS; i++) {
        Shooter *s = &shooters[i];
        if (s->live)
            continue;
        bool leftward = frand() < 0.35;
        s->x = leftward ? sw * (0.55 + frand() * 0.4)
                        : sw * (0.05 + frand() * 0.4);
        s->y = sh * (0.05 + frand() * 0.25);
        double speed = 550 + frand() * 350;          /* px/s           */
        double angle = (18 + frand() * 14) * (M_PI / 180.0);
        s->vx = leftward ? -speed * cos(angle) : speed * cos(angle);
        s->vy = speed * sin(angle);
        s->t0 = t;
        s->life = 0.55 + frand() * 0.35;
        s->live = true;
        return;                                     /* one per frame */
    }
}

/*
 * draw_shooters() — paint every live shooting star as a gradient tail
 * of small segments behind a bright head, fading with its remaining
 * life.  Dead ones are dropped.
 */
static void draw_shooters(Picture onto, double t)
{
    for (int i = 0; i < MAX_SHOOTERS; i++) {
        Shooter *s = &shooters[i];
        if (!s->live)
            continue;
        double age = t - s->t0;
        if (age < 0.0 || age >= s->life) {
            s->live = false;
            continue;
        }
        double k = age / s->life;                    /* 0..1          */
        double fade = (1.0 - k) * (1.0 - k);         /* ease-out fade */
        double hx = s->x + s->vx * age;
        double hy = s->y + s->vy * age;

        /* tail: 7 segments trailing the head, each dimmer */
        for (int seg = 0; seg < 7; seg++) {
            double st = age - seg * 0.030;           /* when it was here */
            if (st < 0.0)
                continue;
            double px = s->x + s->vx * st;
            double py = s->y + s->vy * st;
            int a = (int)(210 * fade * (1.0 - seg / 7.0));
            if (a < 12)
                continue;
            XRenderColor c = rc8(0xd8, 0xee, 0xff, a);
            int sz = seg == 0 ? 3 : 2;
            XRenderFillRectangle(dpy, PictOpOver, onto, &c,
                                  (int)px, (int)py, sz, sz);
        }
        /* the head: one bright 3 px blob where "now" is */
        XRenderColor head = rc8(0xf5, 0xfb, 0xff, (int)(235 * fade));
        XRenderFillRectangle(dpy, PictOpOver, onto, &head,
                              (int)hx, (int)hy, 3, 3);
    }
}

/*
 * wallpaper_advance() — decide whether the animated backdrop moves this
 * frame, and if so mark what changes.  Called by the compositor before
 * it decides what to repaint.
 *
 * The backdrop animates on its own clock, quantized to [wallpaper] fps
 * (30 by default): between ticks every twinkle, ribbon and shooting
 * star is pixel-for-pixel identical, so the scene needs no work at all
 * — the wallpaper simply contributes no damage and the compositor can
 * skip the frame entirely.  A tick damages the curtain bands, every
 * twinkling star and both ends of each shooting star.
 */
void wallpaper_advance(double t)
{
    if (!g_composite)
        return;

    int fps = cfg_int("wallpaper.fps", DEFAULT_CONFIG_WALLPAPER_FPS, 10, 60);
    double q = floor(t * (double)fps + 1e-9) / (double)fps;
    static bool started;
    if (started && q == cur_t)
        return;                         /* between ticks: nothing moves */
    dbg_ticks++;
    double prev_t = started ? cur_t : q;
    cur_t = q;
    started = true;

    if (wallpaper_mode() == 3) {
        /* the tech backdrop redraws its line art each tick */
        if (neb_pic)
            XRenderFreePicture(dpy, neb_pic);
        if (neb_pix)
            XFreePixmap(dpy, neb_pix);
        neb_pic = None;
        neb_pix = None;
        free(neb);
        neb = nullptr;
        gen_base(sw, sh, 3, fmod(cur_t / 8.0, 1.0));
        if (neb)
            upload(32, g_argb_visual, &neb_pix, &neb_pic);
        compositor_damage_rect(0, 0, sw, sh);
        return;
    }

    if (aurora_enabled()) {
        /* the two curtain bands, amplitude and thickness included */
        compositor_damage_rect(0, (int)(sh * 0.24) - 64, sw,
                              130 + 30 + 64 + 64);
        compositor_damage_rect(0, (int)(sh * 0.13) - 80, sw,
                              95 + 30 + 80 + 80);
    }
    for (int i = 0; i < n_stars; i++) {       /* every twinkle */
        Star *s = &stars[i];
        compositor_damage_rect(s->x - 1, s->y - 1, s->size + 2, s->size + 2);
    }
    for (int i = 0; i < MAX_SHOOTERS; i++) {   /* old and new head */
        Shooter *s = &shooters[i];
        if (!s->live)
            continue;
        /* the head at both tick times, padded by the whole tail span:
         * speeds reach ~900 px/s and tails reach 0.21 s back */
        double ax = s->x + s->vx * (cur_t - s->t0);
        double ay = s->y + s->vy * (cur_t - s->t0);
        double bx = s->x + s->vx * (prev_t - s->t0);
        double by = s->y + s->vy * (prev_t - s->t0);
        int x0 = (int)floor(fmin(ax, bx)) - 200;
        int y0 = (int)floor(fmin(ay, by)) - 200;
        int x1 = (int)ceil(fmax(ax, bx)) + 200;
        int y1 = (int)ceil(fmax(ay, by)) + 200;
        compositor_damage_rect(x0, y0, x1 - x0, y1 - y0);
    }
    maybe_spawn_shooter(cur_t, fps);
}

/*
 * wallpaper_paint() — one animated frame of the backdrop onto the
 * scene picture <onto> at the tick time latched by wallpaper_advance()
 * (seconds): the static base, the aurora ribbons (if enabled), every
 * twinkling star and the shooting stars.  Called by the compositor on
 * every frame that repaints anything; drawing is confined to the
 * damaged region by the destination clip, which also restores the
 * backdrop under a window that just moved.
 */
void wallpaper_paint(Picture onto)
{
    if (neb_pic) {                            /* static base */
        XRenderComposite(dpy, PictOpSrc, neb_pic, None, onto,
                          0, 0, 0, 0, 0, 0, (unsigned)sw, (unsigned)sh);
    }

    if (wallpaper_mode() == 3) {
        return;
    }

    if (aurora_enabled()) {
        /* two drifting ribbons: violet->pink behind, cyan->violet front */
        curtain(onto, cur_t, sh * 0.24, 130,
                34, 0.0089, 0.55, 22, 0.0041, 0.33,
                0x7b, 0x4d, 0xff, 0xff, 0x4d, 0x9d, 34);
        curtain(onto, cur_t, sh * 0.13, 95,
                46, 0.0072, 0.71, 28, 0.0053, 0.47,
                0x00, 0xd4, 0xff, 0x7b, 0x4d, 0xff, 46);
    }

    for (int i = 0; i < n_stars; i++) {       /* every star, every frame */
        Star *s = &stars[i];
        int br = s->base + (int)(s->amp * sin(cur_t * s->speed + s->phase));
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

    draw_shooters(onto, cur_t);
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
