/*
 * icon-test.c — fixture-theme checks of Common/icontheme.c (Tests/).
 *
 * The freedesktop.org lookup order is a TODO-item contract: names
 * must resolve in the SELECTED theme first, then its inherited themes,
 * then hicolor, then the pixmaps fallback.  A small fixture theme
 * tree (XPM tiles in distinct solid colors, one per theme) proves
 * each hop; a theme flip must drop the per-name picture cache (no
 * stale entries) and bump icon_theme_generation(); absolute Icon=
 * paths load directly; unknown names resolve to nothing (callers show
 * their generic fallback).  SNI clients publish bare IconNames the
 * theme ships with a "-panel" suffix, so the suffixed spelling must
 * resolve through the same lookup while the bare name stays null.
 *
 * Needs an X display (Xvfb is fine).  Run via `make check-icon`.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"   /* cairo_surface_t */
#include <sys/stat.h>
#include <errno.h>

static int checks = 0, failures = 0;

/* Defined in Common/icontheme.c (the prototype stays local because
 * galaxy.h is owned by the build and no shell code needs it): the
 * picture cache's generation, bumped when the configured theme flips
 * and the cache is dropped with it. */
unsigned icon_theme_generation(void);

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    if (!ok)
        failures++;
}

/* Minimal allocator shims (the real ones live in Common/util.c,
 * which also drags the WM's X error handler into the link). */
void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "icon-test: out of memory\n");
        exit(1);
    }
    return p;
}

void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        fprintf(stderr, "icon-test: out of memory\n");
        exit(1);
    }
    return q;
}

/* mkdir -p */
static void mkpath(const char *dir)
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", dir);
    for (char *p = buf + 1; *p; p++)
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    mkdir(buf, 0755);
}

/* write a tiny solid-color XPM icon */
static void write_xpm(const char *path, const char *hex)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "/* XPM */\n");
    fprintf(f, "static char *x[] = {\n");
    fprintf(f, "\"8 8 1 1\",\n");
    fprintf(f, "\"a c %s\",\n", hex);
    for (int y = 0; y < 8; y++)
        fprintf(f, "\"aaaaaaaa\",\n");
    fprintf(f, "};\n");
    fclose(f);
}

static void write_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fputs(content, f);
    fclose(f);
}

/* the RGB of a decoded surface's center pixel, as "RRGGBB" */
static void surface_color(cairo_surface_t *s, char *out, size_t outn)
{
    snprintf(out, outn, "no-surface");
    if (!s)
        return;
    cairo_surface_flush(s);
    int w = cairo_image_surface_get_width(s);
    int h = cairo_image_surface_get_height(s);
    const unsigned char *px = cairo_image_surface_get_data(s);
    if (!px || w < 1 || h < 1)
        return;
    const unsigned char *p = px + ((size_t)(h / 2) * w + w / 2) * 4;
    snprintf(out, outn, "%02x%02x%02x", p[2], p[1], p[0]);  /* BGRA */
}

static bool color_is(cairo_surface_t *s, const char *hex)
{
    char got[16];
    surface_color(s, got, sizeof got);
    return strcmp(got, hex) == 0;
}

int main(void)
{
    char base[1024], path[1400];
    if (getenv("ICON_TEST_TMP") && *getenv("ICON_TEST_TMP"))
        snprintf(base, sizeof base, "%s", getenv("ICON_TEST_TMP"));
    else
        snprintf(base, sizeof base, "/tmp/galaxy-icon-test");
    char cmd[1100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", base, base);
    if (system(cmd) != 0) {
        printf("FAIL  could not prepare %s\n", base);
        return 1;
    }

    /* ---- fixture tree -------------------------------------------
     * FixMain inherits FixParent; FixParent inherits hicolor.
     * Each layer contributes one differently colored XPM tile.   */
    struct { const char *theme, *inherits; } themes[] = {
        { "FixMain",   "FixParent" },
        { "FixParent", "hicolor"   },
        { "hicolor",   nullptr     },
    };
    for (size_t t = 0; t < sizeof themes / sizeof themes[0]; t++) {
        char dir[1200], index[1400], content[512];
        snprintf(dir, sizeof dir, "%s/data/icons/%s/16x16/apps",
                 base, themes[t].theme);
        mkpath(dir);
        snprintf(index, sizeof index, "%s/data/icons/%s/index.theme",
                 base, themes[t].theme);
        if (themes[t].inherits)
            snprintf(content, sizeof content,
                     "[Icon Theme]\nName=%s\nInherits=%s\n"
                     "Directories=16x16/apps\n\n"
                     "[16x16/apps]\nSize=16\nType=Fixed\n",
                     themes[t].theme, themes[t].inherits);
        else
            snprintf(content, sizeof content,
                     "[Icon Theme]\nName=%s\n"
                     "Directories=16x16/apps\n\n"
                     "[16x16/apps]\nSize=16\nType=Fixed\n",
                     themes[t].theme);
        write_file(index, content);
    }
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/data/pixmaps", base);
    mkpath(dir);
    snprintf(dir, sizeof dir, "%s/home", base);
    mkpath(dir);

    snprintf(path, sizeof path,
             "%s/data/icons/FixMain/16x16/apps/testicon.xpm", base);
    write_xpm(path, "#ff0000");                /* selected theme: RED   */
    snprintf(path, sizeof path,
             "%s/data/icons/hicolor/16x16/apps/testicon.xpm", base);
    write_xpm(path, "#00ff00");                /* hicolor: GREEN        */
    snprintf(path, sizeof path,
             "%s/data/icons/FixParent/16x16/apps/onlyparent.xpm", base);
    write_xpm(path, "#0000ff");                /* inherited: BLUE       */
    snprintf(path, sizeof path,
             "%s/data/icons/hicolor/16x16/apps/onlyparent.xpm", base);
    write_xpm(path, "#00ff00");                /* hicolor's green copy  */
    snprintf(path, sizeof path,
             "%s/data/icons/hicolor/16x16/apps/onlyhicolor.xpm", base);
    write_xpm(path, "#00ff00");                /* hicolor-only          */
    snprintf(path, sizeof path, "%s/data/pixmaps/onlypixmaps.xpm", base);
    write_xpm(path, "#ffff00");                /* pixmaps: YELLOW       */
    snprintf(path, sizeof path,
             "%s/data/icons/FixMain/16x16/apps/audio-volume-muted-panel.xpm",
             base);
    write_xpm(path, "#ff00ff");        /* pasystray's -panel spelling */

    /* ---- environment: only the fixture is searched -------------- */
    char env[2200];
    snprintf(env, sizeof env, "HOME=%s/home", base);
    putenv(strdup(env));
    snprintf(env, sizeof env, "XDG_DATA_HOME=%s/data", base);
    putenv(strdup(env));
    snprintf(env, sizeof env, "XDG_DATA_DIRS=%s/data", base);
    putenv(strdup(env));
    snprintf(env, sizeof env, "XDG_CONFIG_HOME=%s/cfg", base);
    putenv(strdup(env));
    snprintf(env, sizeof env, "XDG_CACHE_HOME=%s/home/.cache", base);
    putenv(strdup(env));

    dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        printf("FAIL  icon-test needs an X display (run under Xvfb)\n");
        return 1;
    }
    root = DefaultRootWindow(dpy);      /* icon_get uploads need root */

    /* config: start on FixMain */
    snprintf(dir, sizeof dir, "%s/cfg/galaxyshell", base);
    mkpath(dir);
    snprintf(path, sizeof path, "%s/cfg/galaxyshell/galaxy.conf", base);
    write_file(path, "[icons]\ntheme = FixMain\nsize = 16\n");
    config_load();
    icons_init();

    /* 1. the selected theme wins over hicolor */
    cairo_surface_t *s = icon_surface("testicon", 16);
    check(color_is(s, "ff0000"), "order: selected theme beats hicolor");
    cairo_surface_destroy(s);

    /* 2. a name the selected theme lacks comes from its INHERITED
     * theme, before hicolor (FixParent blue, hicolor has a copy) */
    s = icon_surface("onlyparent", 16);
    check(color_is(s, "0000ff"), "order: inherited theme beats hicolor");
    cairo_surface_destroy(s);

    /* 3. hicolor itself, when nothing else has the name */
    s = icon_surface("onlyhicolor", 16);
    check(color_is(s, "00ff00"), "order: hicolor fallback");
    cairo_surface_destroy(s);

    /* 4. pixmaps: the unthemed spec fallback */
    s = icon_surface("onlypixmaps", 16);
    check(color_is(s, "ffff00"), "order: pixmaps fallback");
    cairo_surface_destroy(s);

    /* 5. absolute paths load directly (Icon=/path in .desktop) */
    snprintf(path, sizeof path, "%s/data/pixmaps/onlypixmaps.xpm", base);
    s = icon_surface(path, 16);
    check(color_is(s, "ffff00"), "absolute Icon= path loads");
    cairo_surface_destroy(s);

    /* 6. missing names resolve to nothing (callers paint the generic
     * fallback tile) */
    s = icon_surface("no-such-icon-anywhere", 16);
    check(s == nullptr, "missing icon resolves to null");
    if (s)
        cairo_surface_destroy(s);

    /* 7. SNI name variants: pasystray publishes the bare IconName
     * "audio-volume-muted" while the theme ships the "-panel"
     * spelling — the SNI host probes the suffixed names through this
     * same lookup, and the bare name must stay null (no accidental
     * hit that would mask the variant logic) */
    s = icon_surface("audio-volume-muted", 16);
    check(s == nullptr, "sni: bare pasystray IconName resolves to null");
    if (s)
        cairo_surface_destroy(s);
    s = icon_surface("audio-volume-muted-panel", 16);
    check(color_is(s, "ff00ff"), "sni: -panel variant resolves in the theme");
    cairo_surface_destroy(s);

    /* 8. a theme flip bumps the generation and drops the picture
     * cache: the same name must decode to the new theme's picture,
     * not the stale entry from the previous theme */
    unsigned gen_before = icon_theme_generation();
    Picture p1 = icon_get("testicon", 16);          /* FixMain: cached */
    Picture p1_again = icon_get("testicon", 16);
    check(p1 != None && p1 == p1_again, "cache: repeat lookup is a hit");

    snprintf(path, sizeof path, "%s/cfg/galaxyshell/galaxy.conf", base);
    write_file(path, "[icons]\ntheme = FixParent\nsize = 16\n");
    config_load();                                  /* bumps generation */
    Picture p2 = icon_get("testicon", 16);
    check(icon_theme_generation() != gen_before,
          "cache: theme flip bumps the generation");
    check(p2 != None && p2 != p1,
          "cache: no stale entry after the theme flip");

    /* the flip really changed the resolution: FixParent has no
     * testicon of its own — its chain reaches hicolor's GREEN */
    s = icon_surface("testicon", 16);
    check(color_is(s, "00ff00"),
          "resolution: flipped theme resolves through its own chain");
    cairo_surface_destroy(s);

    XCloseDisplay(dpy);
    dpy = nullptr;
    printf("%d checks, %d failed\n", checks, failures);
    printf("icon-test: %s\n", failures ? "FAIL" : "all checks passed");
    return failures ? 1 : 0;
}
