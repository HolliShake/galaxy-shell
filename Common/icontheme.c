/*
 * icontheme.c — freedesktop.org Icon Theme Specification support
 * (Common/): looks up application icons by name through the user's
 * icon theme and renders them as XRender pictures for the launcher.
 *
 * The lookup implements the spec's algorithm: search paths, per-theme
 * index.theme parsing (Directories, Inherits, per-directory Size /
 * Type / Threshold / MinSize / MaxSize), inheritance chains ending at
 * hicolor, and the unthemed fallback paths.  Raster formats are
 * decoded in-process: PNG through runtime-loaded zlib, XPM natively,
 * and other formats (including SVG) through optional runtime-loaded
 * GdkPixbuf. None adds a build dependency.
 *
 * Every decoded icon is cached as an XRender picture keyed by
 * "name:size", so the launcher's repaints cost nothing extra.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include <sys/stat.h>
#include <ctype.h>
#include <dlfcn.h>      /* runtime zlib loading, no build dependency */

#ifndef GALAXY_DATA_DIR
#define GALAXY_DATA_DIR "/usr/local/share"
#endif

/* Runtime zlib (only the three inflate entry points are needed). */
#ifdef __has_include
#  if __has_include(<zlib.h>)
#    include <zlib.h>
#    define GALAXY_HAVE_ZLIB_H 1
#  endif
#endif
#ifdef GALAXY_HAVE_ZLIB_H
typedef z_stream galaxy_zstream;           /* the real layout */
#else
/* Frozen zlib ABI (stable since 1995): inflate's z_stream layout. */
typedef struct {
    unsigned char *next_in;  unsigned avail_in;  unsigned long total_in;
    unsigned char *next_out; unsigned avail_out; unsigned long total_out;
    char *msg;  void *state;
    void *(*zalloc)(void *, unsigned, unsigned);
    void  (*zfree)(void *, void *);
    void *opaque;
    int data_type;  unsigned long adler;  unsigned long reserved;
} galaxy_zstream;
#endif
static int (*f_inflate)(galaxy_zstream *, int);
static int (*f_inflate_end)(galaxy_zstream *);
static int (*f_inflate_init)(galaxy_zstream *, const char *, int);
static bool zlib_tried = false;           /* dlopen attempted once */

/* Optional GdkPixbuf runtime: its installed loaders also rasterize SVGs. */
typedef void *(*FN_PixbufFromFileAtScale)(const char *, int, int, int, void **);
typedef int (*FN_PixbufDimension)(const void *);
typedef int (*FN_PixbufChannels)(const void *);
typedef int (*FN_PixbufRowstride)(const void *);
typedef unsigned char *(*FN_PixbufPixels)(const void *);
typedef void (*FN_ObjectUnref)(void *);

static FN_PixbufFromFileAtScale f_pixbuf_from_file_at_scale;
static FN_PixbufDimension f_pixbuf_width, f_pixbuf_height;
static FN_PixbufChannels f_pixbuf_channels;
static FN_PixbufRowstride f_pixbuf_rowstride;
static FN_PixbufPixels f_pixbuf_pixels;
static FN_ObjectUnref f_object_unref;
static bool pixbuf_tried;

/*
 * zlib_load() — resolve libz.so.1's inflate entry points once.
 * Returns false when zlib is unavailable (PNG icons then simply do
 * not render; XPM and letter tiles still work).
 */
static bool zlib_load(void)
{
    if (zlib_tried)
        return f_inflate != nullptr;
    zlib_tried = true;
    void *lib = dlopen("libz.so.1", RTLD_LAZY | RTLD_GLOBAL);
    if (!lib)
        return false;
    f_inflate       = (int (*)(galaxy_zstream *, int))dlsym(lib, "inflate");
    f_inflate_end   = (int (*)(galaxy_zstream *))dlsym(lib, "inflateEnd");
    f_inflate_init  = (int (*)(galaxy_zstream *, const char *, int))
                      dlsym(lib, "inflateInit_");
    return f_inflate && f_inflate_end && f_inflate_init;
}

/* ------------------------------------------------------------------ */
/* The picture cache                                                    */
/* ------------------------------------------------------------------ */

/* How many decoded icons to keep.  Beyond this the oldest entry
 * (lowest index) is evicted — enough for a launcher's worth of apps. */
#define ICON_CACHE 128

typedef struct {
    char    name[128];        /* icon name (or absolute path) key    */
    int     size;             /* requested pixel size, part of key   */
    Picture pic;              /* decoded, ready to composite         */
    int     wd, ht;           /* native icon dimensions              */
} IconEntry;

static IconEntry icons[ICON_CACHE];
static int n_icons = 0;                    /* entries in use          */
static char icon_theme[64] = "hicolor";    /* configured theme name   */
static int  icon_cfg_size = 24;            /* configured icon size px  */
static unsigned icon_gen;                  /* bumps on a theme flip    */

/* The spec's icon search paths, assembled by icons_init(). */
static char search_paths[8][1024];
static int n_search_paths = 0;

/*
 * icon_size() — the configured icon size (clamped by config_load).
 */
int icon_size(void)
{
    return icon_cfg_size;
}

/* ------------------------------------------------------------------ */
/* PNG decoding (zlib inflate + unfilter + palette)                     */
/* ------------------------------------------------------------------ */

/*
 * png_load() — decode a PNG file into a BGRA byte buffer.
 *
 * Supports the subset that icon themes actually ship: 8-bit
 * gray/RGB/gray+alpha/RGBA, and palettes (color type 3) at any depth
 * ≤ 8 with optional tRNS transparency; non-interlaced only.  The
 * zlib stream of the concatenated IDAT chunks is inflated through the
 * runtime-loaded zlib, then the per-scanline filters (None/Sub/Up/
 * Average/Paeth) are reversed and everything is normalized to BGRA.
 */
static bool png_load(const char *path, uint8_t **bgra, int *ow, int *oh)
{
    if (!zlib_load())
        return false;                      /* no zlib: no PNG */

    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    static const uint8_t sig[8] = { 137, 'P', 'N', 'G', '\r', '\n', 26, '\n' };
    uint8_t hdr[8];
    if (fread(hdr, 1, 8, f) != 8 || memcmp(hdr, sig, 8) != 0) {
        fclose(f);
        return false;                      /* not a PNG */
    }

    /* header fields + palette + accumulated IDAT stream */
    int w = 0, h = 0, depth = 0, ctype = 0;
    uint8_t pal[256 * 3];                  /* RGB palette   */
    int pal_n = 0;
    uint8_t trns[256];                    /* per-index alpha */
    int trns_n = 0;
    uint8_t *idat = nullptr;
    size_t idat_len = 0, idat_cap = 0;
    uint8_t *cdata = nullptr;              /* scratch: one chunk's data */
    size_t cdata_cap = 0;

    for (;;) {                             /* walk the chunks */
        uint8_t ch[8];
        if (fread(ch, 1, 8, f) != 8)
            break;                         /* truncated: give up */
        unsigned len = ((unsigned)ch[0] << 24) | ((unsigned)ch[1] << 16) |
                       ((unsigned)ch[2] << 8) | ch[3];
        char type[5] = { ch[4], ch[5], ch[6], ch[7], 0 };
        if (len > (64u << 20))
            break;                         /* absurd: corrupt file */
        if (len > cdata_cap) {              /* grow the chunk buffer */
            cdata_cap = len + 4096;
            cdata = xrealloc(cdata, cdata_cap);
        }
        if (len && fread(cdata, 1, len, f) != len)
            break;                         /* truncated: give up */
        fseek(f, 4, SEEK_CUR);             /* skip the CRC */
        if (strcmp(type, "IHDR") == 0 && len == 13) {
            const uint8_t *d = cdata;
            w = (d[0] << 24) | (d[1] << 16) | (d[2] << 8) | d[3];
            h = (d[4] << 24) | (d[5] << 16) | (d[6] << 8) | d[7];
            depth = d[8];
            ctype = d[9];
            if (d[10] != 0 || d[11] != 0 || d[12] != 0) {
                free(cdata);
                fclose(f);                 /* compression/filter/interlace */
                return false;              /* must all be zero         */
            }
        } else if (strcmp(type, "PLTE") == 0) {
            int n = (int)(len / 3);
            if (n > 256)
                n = 256;                    /* extra entries ignored */
            memcpy(pal, cdata, (size_t)n * 3);
            pal_n = n;
        } else if (strcmp(type, "tRNS") == 0) {
            int n = (int)len;
            if (n > 256)
                n = 256;
            memcpy(trns, cdata, (size_t)n);
            trns_n = n;
        } else if (strcmp(type, "IDAT") == 0) {
            if (idat_len + len > idat_cap) {   /* grow the IDAT buffer */
                idat_cap = (idat_len + len + 4096) * 2;
                uint8_t *nd = xrealloc(idat, idat_cap);
                idat = nd;
            }
            memcpy(idat + idat_len, cdata, len);
            idat_len += len;
        } else if (strcmp(type, "IEND") == 0) {
            break;                         /* done */
        }
        /* every other chunk type is skipped (already consumed above) */
    }
    free(cdata);
    fclose(f);

    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || !idat || idat_len == 0) {
        free(idat);
        return false;                      /* unusable header */
    }

    /* which color types can we decode here? */
    bool ok = false;
    int channels = 0;
    switch (ctype) {
    case 0: channels = 1; ok = (depth == 8 || depth == 16); break;  /* gray    */
    case 2: channels = 3; ok = (depth == 8 || depth == 16); break;  /* RGB     */
    case 3: channels = 1; ok = (depth <= 8) && pal_n > 0;    break; /* palette */
    case 4: channels = 2; ok = (depth == 8 || depth == 16); break;  /* gray+A  */
    case 6: channels = 4; ok = (depth == 8 || depth == 16); break;  /* RGBA    */
    default: break;
    }
    if (!ok) {
        free(idat);
        return false;
    }

    /* inflate the zlib stream (PNG IDAT == plain zlib format) */
    size_t bpp = (size_t)channels * (depth == 16 ? 2 : 1);
    size_t stride = (size_t)w * bpp;
    size_t raw_len = h * (1 + stride);     /* +1 filter byte per row */
    uint8_t *raw = xmalloc(raw_len);
    galaxy_zstream zs;
    memset(&zs, 0, sizeof zs);
    zs.next_in = idat;
    zs.avail_in = (unsigned)idat_len;
    zs.next_out = raw;
    zs.avail_out = (unsigned)raw_len;
    if (f_inflate_init(&zs, "1", (int)sizeof zs) != 0 ||
        f_inflate(&zs, 1 /* Z_FINISH */) != 1 /* Z_STREAM_END */ ||
        zs.total_out != raw_len) {
        f_inflate_end(&zs);
        free(idat);
        free(raw);
        return false;                      /* corrupt or surprising */
    }
    f_inflate_end(&zs);
    free(idat);

    /* reverse the per-scanline filters */
    uint8_t *prev = xmalloc(stride);        /* row above, starts black */
    memset(prev, 0, stride);
    for (size_t y = 0; y < (size_t)h; y++) {        /* every scanline */
        uint8_t ft = raw[y * (1 + stride)];          /* filter type    */
        uint8_t *row = raw + y * (1 + stride) + 1;
        for (size_t i = 0; i < stride; i++) {        /* every byte     */
            int a = (i >= bpp) ? row[i - bpp] : 0;   /* left neighbor  */
            int b = prev[i];                          /* above          */
            int c = (i >= bpp) ? prev[i - bpp] : 0;  /* upper-left     */
            int v = row[i];
            switch (ft) {
            case 0: break;                            /* None  */
            case 1: v += a; break;                    /* Sub   */
            case 2: v += b; break;                    /* Up    */
            case 3: v += (a + b) / 2; break;          /* Average */
            case 4: {                                 /* Paeth */
                int pa = b - c, pb = a - c, pc = (a + b - 2 * c);
                pa = pa < 0 ? -pa : pa; pb = pb < 0 ? -pb : pb;
                pc = pc < 0 ? -pc : pc;
                v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                break;
            }
            default:                                 /* unknown: bail */
                free(prev); free(raw);
                return false;
            }
            row[i] = (uint8_t)v;
        }
        memcpy(prev, row, stride);                    /* becomes "above" */
    }
    free(prev);

    /* normalize to BGRA */
    uint8_t *out = xmalloc((size_t)w * h * 4);
    for (size_t y = 0; y < (size_t)h; y++) {
        uint8_t *row = raw + y * (1 + stride) + 1;
        for (size_t x = 0; x < (size_t)w; x++) {
            uint8_t *o = out + ((size_t)y * w + x) * 4;
            if (ctype == 3) {                 /* palette index */
                size_t idx = x;
                if (depth < 8) {              /* sub-byte indices:
                                              * big-endian bit packing */
                    size_t bitpos = x * (size_t)depth;
                    idx = 0;
                    for (int k = 0; k < depth; k++) {
                        size_t bp = bitpos + (size_t)k;
                        idx = (uint8_t)((idx << 1) |
                                ((row[bp / 8] >> (7 - (bp % 8))) & 1));
                    }
                } else {
                    idx = row[x];
                }
                if ((int)idx >= pal_n) {      /* out of range: black */
                    o[0] = o[1] = o[2] = 0; o[3] = 0xff;
                    continue;
                }
                o[0] = pal[idx * 3 + 2];      /* B */
                o[1] = pal[idx * 3 + 1];      /* G */
                o[2] = pal[idx * 3 + 0];      /* R */
                o[3] = ((int)idx < trns_n) ? trns[idx] : 0xff;
            } else if (depth == 16) {         /* take the low byte */
                size_t p = x * bpp;
                if (ctype == 0) { o[0] = o[1] = o[2] = row[p + 1]; o[3] = 0xff; }
                else if (ctype == 4) { o[0] = o[1] = o[2] = row[p + 1]; o[3] = row[p + 3]; }
                else { o[0] = row[p + 5]; o[1] = row[p + 3]; o[2] = row[p + 1];
                      o[3] = (ctype == 6) ? row[p + 7] : 0xff; }
            } else {                          /* 8-bit direct */
                size_t p = x * bpp;
                if (ctype == 0) { o[0] = o[1] = o[2] = row[p]; o[3] = 0xff; }
                else if (ctype == 4) { o[0] = o[1] = o[2] = row[p]; o[3] = row[p + 1]; }
                else { o[0] = row[p + 2]; o[1] = row[p + 1]; o[2] = row[p];
                      o[3] = (ctype == 6) ? row[p + 3] : 0xff; }
            }
        }
    }
    free(raw);
    *bgra = out;
    *ow = w;
    *oh = h;
    return true;
}

/* ------------------------------------------------------------------ */
/* XPM decoding                                                         */
/* ------------------------------------------------------------------ */

/*
 * xpm_lookup() — find the color-table index whose pixel chars match
 * <px> (<cpp> characters) in the parsed table; -1 when unknown.
 */
static int xpm_lookup(char ckeys[][10], int nc, int cpp, const char *px)
{
    for (int i = 0; i < nc && i < 1024; i++)
        if (strncmp(ckeys[i], px, (size_t)cpp) == 0)
            return i;
    return -1;
}

/*
 * xpm_color() — parse one XPM color value: "#rgb"-style hex in any of
 * the spec's widths (3/4/6/8/9/12 digits) or the handful of named
 * colors icons actually use ("None" = transparent).  Unknown names
 * fall back to gray so the icon still renders.
 */
static void xpm_color(const char *val, uint8_t *rgba)
{
    if (strcasecmp(val, "none") == 0) {      /* transparent */
        rgba[0] = rgba[1] = rgba[2] = 0; rgba[3] = 0;
        return;
    }
    if (*val == '#') {
        val++;
        size_t n = strlen(val);
        unsigned long v = strtoul(val, nullptr, 16);
        unsigned r, g, b;
        if (n == 3) {                       /* #rgb 4-bit channels */
            r = (v >> 8) & 0xf; g = (v >> 4) & 0xf; b = v & 0xf;
            r = r * 17; g = g * 17; b = b * 17;
        } else if (n == 6) {                /* #rrggbb */
            r = (v >> 16) & 0xff; g = (v >> 8) & 0xff; b = v & 0xff;
        } else if (n == 12) {               /* #rrrrggggbbbb 16-bit */
            r = ((v >> 24) & 0xffff) >> 8; g = ((v >> 8) & 0xffff) >> 8;
            b = (v & 0xffff) >> 8;
        } else if (n == 9) {                 /* #rrrgggbbb 12-bit */
            r = ((v >> 16) & 0xfff) >> 4; g = ((v >> 8) & 0xfff) >> 4;
            b = (v & 0xfff) >> 4;
        } else if (n == 4) {                 /* #rgba 4-bit + gray */
            r = g = b = ((v >> 12) & 0xf) * 17;
        } else if (n == 8) {                /* #rrrrgggg gray */
            r = g = b = ((v >> 8) & 0xff);
        } else {                            /* unknown width: gray */
            r = g = b = 0x80;
        }
        rgba[0] = (uint8_t)r; rgba[1] = (uint8_t)g;
        rgba[2] = (uint8_t)b; rgba[3] = 0xff;
        return;
    }
    /* a few common named colors (icons rarely use more) */
    static const struct { const char *name; unsigned rgb; } names[] = {
        { "black", 0x000000 }, { "white", 0xffffff }, { "red", 0xff0000 },
        { "green", 0x00ff00 }, { "blue", 0x0000ff }, { "yellow", 0xffff00 },
        { "cyan", 0x00ffff }, { "magenta", 0xff00ff },
        { "gray", 0xbebebe }, { "grey", 0xbebebe },
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcasecmp(val, names[i].name) == 0) {
            rgba[0] = (uint8_t)(names[i].rgb & 0xff);
            rgba[1] = (uint8_t)((names[i].rgb >> 8) & 0xff);
            rgba[2] = (uint8_t)((names[i].rgb >> 16) & 0xff);
            rgba[3] = 0xff;
            return;
        }
    rgba[0] = rgba[1] = rgba[2] = 0x80; rgba[3] = 0xff;   /* unknown */
}

/*
 * xpm_load() — decode an XPM1/XPM2/XPM3 file into a BGRA buffer.
 *
 * XPM is a C-array-of-strings format: the first string holds
 * "width height ncolors cpp", then ncolors color definitions
 * ("<pixel-chars> c #rrggbb" — several key letters may appear, 'c'
 * is the color, "None" is transparent), then one string per pixel
 * row.  The strings here are found between double quotes, in file
 * order, exactly like libXpm reads them.
 */
static bool xpm_load(const char *path, uint8_t **bgra, int *ow, int *oh)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    char buf[262144];                       /* icons are small */
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = '\0';
    if (!strstr(buf, "/* XPM */") && !strstr(buf, "XPM2"))
        return false;                       /* not XPM (XPM2 has no magic) */

    /* pull every quoted string out, in order */
    char *strs[4096];
    int nstr = 0;
    char *p = buf;
    while (nstr < 4096) {
        char *q = strchr(p, '"');           /* opening quote */
        if (!q)
            break;
        char *e = strchr(q + 1, '"');       /* closing quote  */
        if (!e)
            break;
        *e = '\0';
        strs[nstr++] = q + 1;
        p = e + 1;
    }

    int w = 0, h = 0, nc = 0, cpp = 0;
    if (nstr < 2 ||
        sscanf(strs[0], "%d %d %d %d", &w, &h, &nc, &cpp) != 4 ||
        w <= 0 || h <= 0 || nc <= 0 || cpp <= 0 || cpp > 8 ||
        nstr < 1 + nc + h) {
        return false;                       /* malformed */
    }

    /* parse the color table: chars[cpp] → RGBA */
    static uint8_t ctab[1024][4];
    char ckeys[1024][10];
    for (int i = 0; i < nc && i < 1024; i++) {
        char *s = strs[1 + i];
        snprintf(ckeys[i], sizeof ckeys[i], "%.*s", cpp, s);
        uint8_t rgba[4] = { 0x80, 0x80, 0x80, 0xff };
        /* scan "key value" pairs after the pixel chars */
        const char *v = s + cpp;
        uint8_t found[4] = { 0, 0, 0, 0 };
        while (*v) {
            while (*v == ' ' || *v == '\t')
                v++;                        /* skip blanks */
            char key = *v++;
            while (*v == ' ' || *v == '\t')
                v++;
            char word[64];
            int wl = 0;
            while (*v && *v != ' ' && *v != '\t' && wl < 63)
                word[wl++] = *v++;
            word[wl] = '\0';
            if (!key || !wl)
                break;
            if (key == 'c' || (key == 'g' && !found[3]) || key == 'm' ||
                key == 's')
                xpm_color(word, rgba);     /* color/symbolic/etc. */
            memcpy(found, rgba, 4);
        }
        memcpy(ctab[i], rgba, 4);
        (void)found;
    }

    /* emit BGRA per pixel */
    uint8_t *out = xmalloc((size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
        char *row = strs[1 + nc + y];
        for (int x = 0; x < w; x++) {
            const char *px = row + (size_t)x * cpp;
            uint8_t *o = out + ((size_t)y * w + x) * 4;
            int idx = xpm_lookup(ckeys, nc, cpp, px);
            if (idx < 0) {                  /* unknown pixel: transparent */
                o[0] = o[1] = o[2] = o[3] = 0;
                continue;
            }
            o[0] = ctab[idx][2]; o[1] = ctab[idx][1];
            o[2] = ctab[idx][0]; o[3] = ctab[idx][3];
        }
    }
    *bgra = out;
    *ow = w;
    *oh = h;
    return true;
}

/* ------------------------------------------------------------------ */
/* Icon Theme Specification lookup                                      */
/* ------------------------------------------------------------------ */

/* One theme directory's matching rules, from an index.theme section. */
typedef struct {
    char dir[256];          /* subdirectory name ("48x48", "scalable/...)  */
    int size;               /* the directory's nominal size            */
    int type;               /* 0 fixed, 1 scalable, 2 threshold          */
    int min_size, max_size; /* scalable bounds (default = size)          */
    int threshold;          /* threshold slack (default 2)              */
} ThemeDir;

/* Per-theme parse result: Directories + Inherits, kept compact. */
typedef struct {
    char theme[64];
    ThemeDir dirs[128];
    int n_dirs;
    char inherits[8][64];   /* Inherits= list, in order */
    int n_inherits;
} ThemeInfo;

/*
 * theme_info_cb() — ini_parse callback filling one ThemeInfo from an
 * index.theme: the [Icon Theme] section's Directories/Inherits lists
 * and each per-directory section's Size/Type/MinSize/MaxSize/
 * Threshold/Context rules.
 */
static void theme_info_cb(void *user, const char *section,
                          const char *key, const char *val)
{
    ThemeInfo *ti = user;
    if (strcmp(section, "Icon Theme") == 0) {
        if (strcmp(key, "Inherits") == 0) {
            /* comma-separated theme list */
            char buf[512];
            snprintf(buf, sizeof buf, "%s", val);
            char *save = nullptr;
            for (char *t = strtok_r(buf, ",", &save);
                 t && ti->n_inherits < 8; t = strtok_r(nullptr, ",", &save)) {
                while (*t == ' ')
                    t++;
                snprintf(ti->inherits[ti->n_inherits++], 64, "%s", t);
            }
        }
        return;                             /* Directories handled below */
    }
    /* a per-directory section: find or create its slot */
    int di = -1;
    for (int i = 0; i < ti->n_dirs; i++)
        if (strcmp(ti->dirs[i].dir, section) == 0) {
            di = i;
            break;
        }
    if (di < 0) {
        if (ti->n_dirs >= 128)
            return;
        di = ti->n_dirs++;
        memset(&ti->dirs[di], 0, sizeof ti->dirs[di]);
        snprintf(ti->dirs[di].dir, sizeof ti->dirs[di].dir, "%s", section);
        ti->dirs[di].size = -1;             /* unknown yet */
        ti->dirs[di].min_size = ti->dirs[di].max_size = -1;
        ti->dirs[di].threshold = 2;         /* spec default */
    }
    if (strcmp(key, "Size") == 0)
        ti->dirs[di].size = atoi(val);
    else if (strcmp(key, "Type") == 0)
        ti->dirs[di].type = strcmp(val, "Scalable") == 0 ? 1 :
                            (strcmp(val, "Fixed") == 0 ? 0 : 2);
    else if (strcmp(key, "MinSize") == 0)
        ti->dirs[di].min_size = atoi(val);
    else if (strcmp(key, "MaxSize") == 0)
        ti->dirs[di].max_size = atoi(val);
    else if (strcmp(key, "Threshold") == 0)
        ti->dirs[di].threshold = atoi(val);
}

/*
 * dir_matches() — does directory <d> satisfy the requested size per
 * its Type rules?  Fixed: exact.  Scalable: within [MinSize, MaxSize]
 * (both default to Size).  Threshold (the default type): within
 * Size ± Threshold.
 */
static bool dir_matches(const ThemeDir *d, int size)
{
    if (d->size <= 0)
        return false;
    switch (d->type) {
    case 0:                                  /* Fixed */
        return size == d->size;
    case 1: {                                /* Scalable */
        int lo = d->min_size > 0 ? d->min_size : d->size;
        int hi = d->max_size > 0 ? d->max_size : d->size;
        return size >= lo && size <= hi;
    }
    default:                                 /* Threshold */
        return size >= d->size - d->threshold && size <= d->size + d->threshold;
    }
}

/*
 * try_file() — does <base>/<dir>/<name>.<ext> exist?  Extensions are
 * tried in raster-first order: PNG, then XPM, then SVG.
 */
static bool try_file(const char *base, const char *dir, const char *name,
                     bool svg_ok, char *out, size_t outsz)
{
    static const char *exts[] = { ".png", ".xpm", ".svg", nullptr };
    char b[1024], n[128];                     /* bound the components */
    snprintf(b, sizeof b, "%s", base);
    snprintf(n, sizeof n, "%s", name);
    /* Desktop Entry Icon values may include the extension. */
    const char *suffix = strrchr(n, '.');
    if (suffix && suffix > n &&
            (!strcmp(suffix, ".png") || !strcmp(suffix, ".xpm") ||
             !strcmp(suffix, ".svg"))) {
        char path[1400];
        snprintf(path, sizeof path, "%s/%s/%s", b, dir, n);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(out, outsz, "%s", path);
            return true;
        }
        return false;
    }
    for (int i = 0; exts[i]; i++) {
        if (strcmp(exts[i], ".svg") == 0 && !svg_ok)
            continue;                       /* svg last resort */
        char path[1400];
        snprintf(path, sizeof path, "%s/%s/%s%s", b, dir, n, exts[i]);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(out, outsz, "%s", path);
            return true;
        }
    }
    return false;
}

/*
 * try_theme() — search one theme for <name> at <size>.
 *
 * Phase 1 (spec order): the theme's Directories in their listed
 * order, first directory whose rules match the size and that contains
 * the file wins.  SVG is allowed in phase 1 as well: the spec's type
 * preference is a SHOULD, not a MUST, and without an SVG rasterizer
 * fallback an SVG-only theme (the bundled MacTahoe-gruvbox ships its
 * 22px status icons only as .svg) would never resolve at its exact
 * size — only through the closest-size fallback below, which is not
 * the directory the spec's algorithm picks.  Phase 2 (spec fallback):
 * the closest nominal size among all directories.  Returns false
 * when the theme has nothing.
 */
static bool try_theme(const char *base, const char *theme, const char *name,
                      int size, bool exact, char *out, size_t outsz,
                      int depth);

/*
 * theme_base() — build "<searchpath>/<theme>" and return whether it
 * exists (stat on the directory itself).
 */
static bool theme_base(int si, const char *theme, char *out, size_t outsz)
{
    char t[64];
    snprintf(t, sizeof t, "%s", theme);        /* bound the theme name */
    snprintf(out, outsz, "%s/%s", search_paths[si], t);
    struct stat st;
    return stat(out, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool try_theme(const char *base, const char *theme, const char *name,
                      int size, bool exact, char *out, size_t outsz,
                      int depth)
{
    char index[2048];
    snprintf(index, sizeof index, "%s/index.theme", base);
    ThemeInfo ti;
    memset(&ti, 0, sizeof ti);
    snprintf(ti.theme, sizeof ti.theme, "%s", theme);
    if (!ini_parse(index, theme_info_cb, &ti))
        return false;                       /* no/broken index.theme */

    if (exact) {
        for (int i = 0; i < ti.n_dirs; i++) {  /* phase 1: in order */
            if (!dir_matches(&ti.dirs[i], size))
                continue;
            if (try_file(base, ti.dirs[i].dir, name, true, out, outsz))
                return true;                  /* svg ok: see above */
        }
    } else {
        /* phase 2: closest nominal size; svg allowed as last resort */
        int best = -1;
        int best_d = 1 << 30;
        for (int i = 0; i < ti.n_dirs; i++) {
            if (ti.dirs[i].size <= 0)
                continue;
            int d = ti.dirs[i].size - size;
            if (d < 0)
                d = -d;
            if (d < best_d) {
                best_d = d;
                best = i;
            }
        }
        if (best >= 0 &&
            try_file(base, ti.dirs[best].dir, name, true, out, outsz))
            return true;
        return false;                       /* nothing in this theme */
    }

    /* follow Inherits, in order, with a depth guard against cycles */
    if (depth < 8) {
        for (int i = 0; i < ti.n_inherits; i++) {
            for (int si = 0; si < n_search_paths; si++) {
                char ib[2048];
                if (theme_base(si, ti.inherits[i], ib, sizeof ib) &&
                    try_theme(ib, ti.inherits[i], name, size, exact,
                              out, outsz, depth + 1))
                    return true;
            }
        }
    }
    return false;
}

/*
 * icon_find() — the full spec lookup for <name> at <size>:
 *   1. the configured theme (its whole inheritance chain),
 *   2. the hicolor fallback theme,
 *   3. unthemed fallbacks: every search path directly, then
 *      /usr/share/pixmaps/<name>.<ext>.
 * Returns the file path, or nullptr when nothing exists anywhere.
 */
static const char *icon_find(const char *name, int size)
{
    static char found[2048];

    /* absolute icon paths (allowed in .desktop Icon=) load directly */
    if (name[0] == '/') {
        struct stat st;
        if (stat(name, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(found, sizeof found, "%s", name);
            return found;
        }
        return nullptr;
    }

    /* 1+2: the configured theme, then hicolor, exact then closest */
    const char *chain[] = { icon_theme, "hicolor", nullptr };
    for (int pass = 0; pass < 2; pass++) {   /* exact, then closest */
        for (int c = 0; chain[c]; c++) {
            for (int si = 0; si < n_search_paths; si++) {
                char base[2048];
                if (!theme_base(si, chain[c], base, sizeof base))
                    continue;
                if (try_theme(base, chain[c], name, size, pass == 0,
                              found, sizeof found, 0))
                    return found;
            }
        }
    }

    /* 3: unthemed <path>/<name>.<ext> in every search dir */
    for (int si = 0; si < n_search_paths; si++) {
        if (try_file(search_paths[si], ".", name, true, found, sizeof found))
            return found;
    }
    const char *data_dirs = getenv("XDG_DATA_DIRS");
    if (!data_dirs || !*data_dirs)
        data_dirs = "/usr/local/share:/usr/share";
    char dirs[1024];
    snprintf(dirs, sizeof dirs, "%s", data_dirs);
    char *save = nullptr;
    for (char *dir = strtok_r(dirs, ":", &save);
         dir; dir = strtok_r(nullptr, ":", &save)) {
        char pixmaps[1152];
        snprintf(pixmaps, sizeof pixmaps, "%s/pixmaps", dir);
        if (try_file(pixmaps, ".", name, true, found, sizeof found))
            return found;
    }
    return nullptr;
}

/* ------------------------------------------------------------------ */
/* Init / cache / public API                                            */
/* ------------------------------------------------------------------ */

/*
 * icons_init() — remember the configured theme and size, and assemble
 * the spec's search paths in order: ~/.icons, $XDG_DATA_HOME/icons,
 * then every $XDG_DATA_DIRS/icons.
 */
void icons_init(void)
{
    /* theme + size come from galaxy.conf ([icons] theme =, size =) */
    const char *session = getenv("GALAXY_SESSION");
    const char *t = session && strcmp(session, "1") == 0
                    ? DEFAULT_CONFIG_ICONS_THEME
                    : cfg_str("icons.theme", DEFAULT_CONFIG_ICONS_THEME);
    snprintf(icon_theme, sizeof icon_theme, "%s", t);
    icon_cfg_size = cfg_int("icons.size", DEFAULT_CONFIG_ICONS_SIZE, 16, 48);

    n_search_paths = 0;
    const char *home = getenv("HOME");
    if (home && n_search_paths < 8)         /* 1. $HOME/.icons */
        snprintf(search_paths[n_search_paths++], 1024,
                 "%s/.icons", home);
    const char *dh = getenv("XDG_DATA_HOME");
    if (dh && *dh == '/' && n_search_paths < 8)   /* 2. XDG_DATA_HOME */
        snprintf(search_paths[n_search_paths++], 1024, "%s/icons", dh);
    else if (home && n_search_paths < 8)
        snprintf(search_paths[n_search_paths++], 1024,
                 "%s/.local/share/icons", home);
    if (n_search_paths < 8)
        snprintf(search_paths[n_search_paths++], 1024,
                 "%s/icons", GALAXY_DATA_DIR);
    const char *dd = getenv("XDG_DATA_DIRS");     /* 3. XDG_DATA_DIRS */
    if (!dd || !*dd)
        dd = "/usr/local/share:/usr/share";
    char list[1024];
    snprintf(list, sizeof list, "%s", dd);
    char *save = nullptr;
    for (char *d = strtok_r(list, ":", &save);
         d && n_search_paths < 8; d = strtok_r(nullptr, ":", &save))
        snprintf(search_paths[n_search_paths++], 1024, "%s/icons", d);
}

/*
 * icon_forget() — evict cache entry <i> (free its picture).
 */
static void icon_forget(int i)
{
    if (icons[i].pic)
        XRenderFreePicture(dpy, icons[i].pic);
    memmove(&icons[i], &icons[i + 1],
            (n_icons - i - 1) * sizeof icons[0]);
    n_icons--;
}

/*
 * icon_upload_argb() — wrap a decoded BGRA buffer in an XRender
 * picture (32-bit ARGB so translucency works wherever pictures
 * composite).  Takes ownership of <bgra> and frees it.  Shared with
 * the taskbar, which uploads _NET_WM_ICON pixels the same way.
 */
Picture icon_upload_argb(uint8_t *bgra, int w, int h)
{
    Visual *v = g_argb_visual ? g_argb_visual : DefaultVisual(dpy, nscreen);
    XImage *img = XCreateImage(dpy, v, 32, ZPixmap, 0, (char *)bgra,
                               (unsigned)w, (unsigned)h, 32, (unsigned)w * 4);
    if (!img) {
        free(bgra);
        return None;
    }
    img->byte_order = LSBFirst;             /* we built BGRA little-endian */
    Pixmap pm = XCreatePixmap(dpy, root, (unsigned)w, (unsigned)h, 32);
    GC gc = XCreateGC(dpy, pm, 0, nullptr);
    XPutImage(dpy, pm, gc, img, 0, 0, 0, 0, (unsigned)w, (unsigned)h);
    XFreeGC(dpy, gc);
    XDestroyImage(img);                     /* frees bgra */
    XRenderPictFormat *fmt =
        XRenderFindStandardFormat(dpy, PictStandardARGB32);
    Picture pic = None;
    if (fmt)
        pic = XRenderCreatePicture(dpy, pm, fmt, 0, nullptr);
    XFreePixmap(dpy, pm);
    return pic;
}

/*
 * pixbuf_load() — rasterize an icon with GdkPixbuf's installed image
 * loaders, including SVG, into the decoder's BGRA buffer format.
 */
static bool pixbuf_load(const char *path, int size, uint8_t **bgra,
                        int *ow, int *oh)
{
    if (!pixbuf_tried) {
        pixbuf_tried = true;
        /* Distros ship either or both of the versioned (.so.0) and
         * unversioned (.so) sonames; try the versioned first, then
         * the plain name, so an SVG-capable loader is found wherever
         * only one form is installed. */
        static const char *pixbuf_sos[] = {
            "libgdk_pixbuf-2.0.so.0", "libgdk_pixbuf-2.0.so",
        };
        static const char *gobject_sos[] = {
            "libgobject-2.0.so.0", "libgobject-2.0.so",
        };
        void *pixbuf = nullptr, *gobject = nullptr;
        for (int i = 0; i < 2 && !pixbuf; i++)
            pixbuf = dlopen(pixbuf_sos[i], RTLD_LAZY | RTLD_GLOBAL);
        for (int i = 0; i < 2 && !gobject; i++)
            gobject = dlopen(gobject_sos[i], RTLD_LAZY | RTLD_GLOBAL);
        if (pixbuf && gobject) {
            f_pixbuf_from_file_at_scale =
                (FN_PixbufFromFileAtScale)dlsym(pixbuf, "gdk_pixbuf_new_from_file_at_scale");
            f_pixbuf_width =
                (FN_PixbufDimension)dlsym(pixbuf, "gdk_pixbuf_get_width");
            f_pixbuf_height =
                (FN_PixbufDimension)dlsym(pixbuf, "gdk_pixbuf_get_height");
            f_pixbuf_channels =
                (FN_PixbufChannels)dlsym(pixbuf, "gdk_pixbuf_get_n_channels");
            f_pixbuf_rowstride =
                (FN_PixbufRowstride)dlsym(pixbuf, "gdk_pixbuf_get_rowstride");
            f_pixbuf_pixels =
                (FN_PixbufPixels)dlsym(pixbuf, "gdk_pixbuf_get_pixels");
            f_object_unref = (FN_ObjectUnref)dlsym(gobject, "g_object_unref");
        }
        /* one line, once: without GdkPixbuf every non-PNG/XPM icon —
         * all bundled SVGs among them — is undecodable, which is
         * exactly the "only the fallback icon shows" state worth
         * being able to diagnose from the log */
        if (!f_pixbuf_from_file_at_scale || !f_pixbuf_width ||
                !f_pixbuf_height || !f_pixbuf_channels || !f_pixbuf_rowstride ||
                !f_pixbuf_pixels || !f_object_unref)
            fprintf(stderr,
                    "%s: GdkPixbuf unavailable; SVG and other non-PNG/XPM icons will not decode\n",
                    GALAXY_NAME);
    }
    if (!f_pixbuf_from_file_at_scale || !f_pixbuf_width || !f_pixbuf_height ||
            !f_pixbuf_channels || !f_pixbuf_rowstride || !f_pixbuf_pixels ||
            !f_object_unref || size <= 0)
        return false;

    void *pixbuf = f_pixbuf_from_file_at_scale(path, size, size, 1, nullptr);
    if (!pixbuf)
        return false;
    int w = f_pixbuf_width(pixbuf), h = f_pixbuf_height(pixbuf);
    int channels = f_pixbuf_channels(pixbuf);
    int stride = f_pixbuf_rowstride(pixbuf);
    unsigned char *pixels = f_pixbuf_pixels(pixbuf);
    if (w <= 0 || h <= 0 || w > size || h > size ||
            (channels != 3 && channels != 4) || stride < w * channels || !pixels) {
        f_object_unref(pixbuf);
        return false;
    }

    uint8_t *out = xmalloc((size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
        const unsigned char *src = pixels + (size_t)y * stride;
        uint8_t *dst = out + (size_t)y * w * 4;
        for (int x = 0; x < w; x++) {
            dst[x * 4 + 0] = src[x * channels + 2];
            dst[x * 4 + 1] = src[x * channels + 1];
            dst[x * 4 + 2] = src[x * channels + 0];
            dst[x * 4 + 3] = channels == 4 ? src[x * channels + 3] : 0xff;
        }
    }
    f_object_unref(pixbuf);
    *bgra = out;
    *ow = w;
    *oh = h;
    return true;
}

/*
 * icon_fit_picture() — normalize any decoded icon to a centered,
 * aspect-preserving <size> square so callers can composite it directly.
 */
static Picture icon_fit_picture(Picture source, int w, int h, int size)
{
    if (w == size && h == size)
        return source;

    double scale = fmin((double)size / w, (double)size / h);
    int fit_w = (int)(w * scale + 0.5);
    int fit_h = (int)(h * scale + 0.5);
    if (fit_w < 1) fit_w = 1;
    if (fit_h < 1) fit_h = 1;

    Pixmap pm = XCreatePixmap(dpy, root, (unsigned)size, (unsigned)size, 32);
    XRenderPictFormat *fmt = XRenderFindStandardFormat(dpy, PictStandardARGB32);
    Picture fitted = pm && fmt
        ? XRenderCreatePicture(dpy, pm, fmt, 0, nullptr) : None;
    if (!fitted) {
        if (pm)
            XFreePixmap(dpy, pm);
        XRenderFreePicture(dpy, source);
        return None;
    }

    XRenderColor clear = { 0, 0, 0, 0 };
    XRenderFillRectangle(dpy, PictOpSrc, fitted, &clear, 0, 0,
                         (unsigned)size, (unsigned)size);
    XTransform transform = {{
        { XDoubleToFixed((double)w / fit_w), 0, 0 },
        { 0, XDoubleToFixed((double)h / fit_h), 0 },
        { 0, 0, XDoubleToFixed(1) },
    }};
    XRenderSetPictureFilter(dpy, source, FilterBest, nullptr, 0);
    XRenderSetPictureTransform(dpy, source, &transform);
    XRenderComposite(dpy, PictOpSrc, source, None, fitted,
                     0, 0, 0, 0, (size - fit_w) / 2, (size - fit_h) / 2,
                     (unsigned)fit_w, (unsigned)fit_h);
    XTransform identity = {{
        { XDoubleToFixed(1), 0, 0 },
        { 0, XDoubleToFixed(1), 0 },
        { 0, 0, XDoubleToFixed(1) },
    }};
    XRenderSetPictureTransform(dpy, source, &identity);
    XRenderFreePicture(dpy, source);
    XFreePixmap(dpy, pm);
    return fitted;
}

/*
 * icon_theme_generation() — the picture cache's generation.  It moves
 * exactly when the configured theme moved and the cache was dropped
 * with it, so a caller can tell "same theme, cached pictures are
 * valid" from "the theme flipped, re-resolve" — which is what the
 * icon tests assert.  The prototype lives here rather than in
 * galaxy.h because only test and tooling consumers need it.
 */
unsigned icon_theme_generation(void)
{
    return icon_gen;
}

/*
 * icon_get() — fetch an icon by name at <size> as a composite-ready
 * square picture. Returns None when no file
 * exists, nothing decodes, or the name is empty.  Results are cached
 * by "name:size"; the caller must not free the picture.
 */
Picture icon_get(const char *name, int size)
{
    if (!name || !*name)
        return None;

    /* The theme can be reconfigured under a live shell (a rewritten
     * galaxy.conf or the Settings GUI): compare what the config says
     * now against what the cache was built with and, when it moved,
     * re-read it and drop the whole cache — every cached picture is a
     * decode of the old theme's file and would otherwise stay on the
     * screen until evicted by traffic.  This is the same
     * cached-readers-honor-config_generation() pattern the rest of
     * the shell uses for live config. */
    const char *session = getenv("GALAXY_SESSION");
    const char *t = session && strcmp(session, "1") == 0
                    ? DEFAULT_CONFIG_ICONS_THEME
                    : cfg_str("icons.theme", DEFAULT_CONFIG_ICONS_THEME);
    if (strcmp(t, icon_theme) != 0) {
        snprintf(icon_theme, sizeof icon_theme, "%s", t);
        while (n_icons > 0)
            icon_forget(n_icons - 1);
        icon_gen++;
    }

    /* cache hit? */
    for (int i = 0; i < n_icons; i++)
        if (icons[i].size == size && strcmp(icons[i].name, name) == 0)
            return icons[i].pic;

    /* resolve + decode */
    const char *path = icon_find(name, size);
    if (!path)
        return None;
    uint8_t *bgra = nullptr;
    int w = 0, h = 0;
    bool ok = png_load(path, &bgra, &w, &h);
    if (!ok)
        ok = xpm_load(path, &bgra, &w, &h);
    if (!ok)
        ok = pixbuf_load(path, size, &bgra, &w, &h);
    if (!ok)
        return None;
    Picture pic = icon_upload_argb(bgra, w, h);
    if (!pic)
        return None;
    pic = icon_fit_picture(pic, w, h, size);
    if (!pic)
        return None;

    /* remember it, evicting the oldest when full */
    if (n_icons == ICON_CACHE)
        icon_forget(0);
    snprintf(icons[n_icons].name, sizeof icons[n_icons].name, "%s", name);
    icons[n_icons].size = size;
    icons[n_icons].pic = pic;
    icons[n_icons].wd = w;
    icons[n_icons].ht = h;
    n_icons++;

    /* smooth scaling when the launcher stretches it to tile size */
    XRenderSetPictureFilter(dpy, pic, FilterBest, nullptr, 0);
    return pic;
}

/*
 * icon_surface() — the Cairo counterpart of icon_get(): resolve an
 * icon by name (or load an absolute file path) and return it as a
 * PREMULTIPLIED ARGB32 Cairo image surface the caller owns.  Used by
 * the notification service for app_icon / image-path hints; gdraw_
 * blit_surface scales it at paint time, so no pre-scaling here.
 * Returns null when the icon cannot be found or decoded.
 */
cairo_surface_t *icon_surface(const char *name, int size)
{
    if (!name || !*name || !dpy)
        return nullptr;
    const char *path = name[0] == '/' ? name : icon_find(name, size);
    if (!path)
        return nullptr;

    uint8_t *bgra = nullptr;
    int w = 0, h = 0;
    if (!png_load(path, &bgra, &w, &h) &&
            !xpm_load(path, &bgra, &w, &h) &&
            !pixbuf_load(path, size, &bgra, &w, &h))
        return nullptr;

    /* png_load/xpm_load emit straight-alpha BGRA; Cairo's ARGB32 is
     * premultiplied, and BGRA byte order on little-endian already
     * matches Cairo's native word layout — only the scaling is needed */
    for (int p = 0; p < w * h; p++) {
        uint8_t b = bgra[p * 4], g = bgra[p * 4 + 1],
                r = bgra[p * 4 + 2], a = bgra[p * 4 + 3];
        bgra[p * 4]     = (uint8_t)((unsigned)b * a / 255);
        bgra[p * 4 + 1] = (uint8_t)((unsigned)g * a / 255);
        bgra[p * 4 + 2] = (uint8_t)((unsigned)r * a / 255);
        bgra[p * 4 + 3] = a;
    }
    cairo_surface_t *surface = cairo_image_surface_create_for_data(
        bgra, CAIRO_FORMAT_ARGB32, w, h, w * 4);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        free(bgra);
        return nullptr;
    }
    cairo_surface_set_user_data(surface, nullptr, bgra, free);
    return surface;
}

/*
 * icon_surface_in_dir() — the IconThemePath lookup: applications that
 * ship their tray icon outside every theme point at a directory of
 * their own.  It is probed the way apps lay such directories out —
 * flat, in a pixmaps/ subdirectory, or as a hicolor theme tree — and
 * whatever exists loads through icon_surface() (an absolute path).
 */
cairo_surface_t *icon_surface_in_dir(const char *dir, const char *name,
                                     int size)
{
    if (!dir || !*dir || !name || !*name || name[0] == '/')
        return nullptr;
    char found[2048];
    if (!try_file(dir, ".", name, true, found, sizeof found) &&
            !try_file(dir, "pixmaps", name, true, found, sizeof found) &&
            !try_file(dir, "hicolor/scalable/apps", name, true,
                      found, sizeof found) &&
            !try_file(dir, "hicolor/scalable/status", name, true,
                      found, sizeof found))
        return nullptr;
    return icon_surface(found, size);
}

/*
 * icons_shutdown() — free every cached picture (called from the
 * orderly shutdown path in main.c).
 */
void icons_shutdown(void)
{
    while (n_icons > 0)
        icon_forget(n_icons - 1);
}
