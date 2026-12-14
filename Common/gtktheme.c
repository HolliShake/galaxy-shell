/*
 * gtktheme.c — read a GTK3 theme's colors for the shell palette
 * (Common/, section 4).
 *
 * The shell draws every one of its own surfaces (panel, OSD, popovers,
 * the DBusMenu fallback) from the palette in Common/theme.c.  That
 * palette used to be the fixed Gruvbox dark scheme, which is exactly
 * why a shell-drawn tray popover could never match what the GTK apps
 * themselves show: the applets' own windows follow the active GTK
 * theme, the shell did not.  This module reads that theme's
 * gtk-3.0/gtk.css @define-color block — no GTK link, no CSS engine, a
 * plain text scan of the few lines that matter — and
 * palette_apply_gtk() in Common/theme.c maps the result onto the
 * shell's semantic color roles.
 *
 * Lookup order for a theme named <name> (first hit wins):
 *   $GTK_THEME_PATH (colon-separated; the test suite points this at
 *     fixture themes)
 *   ~/.themes and ~/.local/share/themes
 *   every XDG_DATA_DIRS entry + /themes (Backend/backend_x11.c
 *     prepends GALAXY_DATA_DIR to it, so the bundled theme resolves)
 *   /usr/share/themes and /usr/local/share/themes
 * Inside the theme directory the file read is gtk-3.0/gtk.css;
 * @import statements inside it are followed (the bundled Gruvbox css
 * is one @import of gtk-dark.css) to a small depth, each file once.
 *
 * Parsing is deliberately forgiving: a line it does not understand is
 * skipped, a color it cannot parse is skipped, and a theme with no
 * usable @define-color at all makes gtktheme_load() return false so the
 * caller keeps the Gruvbox palette.  Supported color syntax: #rrggbb,
 * #rgb, rgb()/rgba() (ints or percentages), and the handful of named
 * colors GTK's base themes use.
 */
#include "galaxy/galaxy.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define GTKTHEME_MAX_FILES 8            /* main css + its imports       */

/* ------------------------------------------------------------------ */
/* Color syntax                                                        */
/* ------------------------------------------------------------------ */

/* The named colors GTK's own base themes define; anything rarer is
 * treated as unparsed (the caller sees the entry as absent). */
static const struct { const char *name; uint32_t rgb; } named_colors[] = {
    { "white",   0xffffff }, { "black",   0x000000 },
    { "red",     0xff0000 }, { "green",   0x008000 },
    { "blue",    0x0000ff }, { "yellow",  0xffff00 },
    { "gray",    0xbebebe }, { "grey",    0xbebebe },
    { "orange",  0xffa500 }, { "purple",  0x800080 },
    { "pink",    0xffc0cb }, { "brown",   0xa52a2a },
    { "cyan",    0x00ffff }, { "magenta", 0xff00ff },
};

static bool scan_u8(const char **p, int *out)
{
    while (isspace((unsigned char)**p))
        (*p)++;
    if (!isdigit((unsigned char)**p))
        return false;
    int v = 0;
    while (isdigit((unsigned char)**p)) {
        v = v * 10 + (**p - '0');
        if (v > 255)
            v = 255;
        (*p)++;
    }
    if (**p == '%') {                     /* percentage: scale onto 0..255 */
        (*p)++;
        v = v * 255 / 100;
    }
    *out = v;
    return true;
}

/*
 * parse_color() — one CSS color value into <out> (0xRRGGBB).
 * Handles #rrggbb, #rgb, rgb()/rgba() and the table of names above.
 */
static bool parse_color(const char *text, uint32_t *out)
{
    while (isspace((unsigned char)*text))
        text++;
    if (!*text)
        return false;

    if (*text == '#') {                   /* hex form */
        text++;
        int hex[6];
        int n = 0;
        while (text[n] && n < 6 && isxdigit((unsigned char)text[n])) {
            char c = text[n];
            hex[n] = isdigit((unsigned char)c) ? c - '0'
                     : (tolower((unsigned char)c) - 'a' + 10);
            n++;
        }
        if (n != 3 && n != 6)
            return false;
        if (n == 3)
            *out = (uint32_t)(((hex[0] << 4) | hex[0]) << 16 |
                              (((hex[1] << 4) | hex[1]) << 8) |
                              ((hex[2] << 4) | hex[2]));
        else
            *out = (uint32_t)(((hex[0] << 4) | hex[1]) << 16 |
                              (((hex[2] << 4) | hex[3]) << 8) |
                              ((hex[4] << 4) | hex[5]));
        return true;
    }

    if (strncmp(text, "rgb", 3) == 0) {  /* rgb()/rgba() */
        const char *p = text + 3;
        if (*p == 'a')
            p++;
        if (*p != '(')
            return false;
        p++;
        int r, g, b;
        if (!scan_u8(&p, &r) || *p != ',')
            return false;
        p++;
        if (!scan_u8(&p, &g) || *p != ',')
            return false;
        p++;
        if (!scan_u8(&p, &b))
            return false;
        *out = (uint32_t)((r & 0xff) << 16 | (g & 0xff) << 8 | (b & 0xff));
        return true;
    }

    for (size_t i = 0; i < sizeof named_colors / sizeof named_colors[0];
            i++) {
        size_t len = strlen(named_colors[i].name);
        if (strncmp(text, named_colors[i].name, len) == 0 &&
                !isalnum((unsigned char)text[len])) {
            *out = named_colors[i].rgb;
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* @define-color scanning                                              */
/* ------------------------------------------------------------------ */

/* Store one scanned value; unknown names are ignored on purpose —
 * the shell only needs the structural colors of a theme. */
static void gtktheme_store(GtkThemeColors *out, const char *name,
                           uint32_t value)
{
    if (strcmp(name, "theme_bg_color") == 0)
        out->bg = value;
    else if (strcmp(name, "theme_fg_color") == 0)
        out->fg = value;
    else if (strcmp(name, "theme_base_color") == 0)
        out->base = value;
    else if (strcmp(name, "theme_selected_bg_color") == 0)
        out->selected_bg = value;
    else if (strcmp(name, "theme_selected_fg_color") == 0)
        out->selected_fg = value;
    else if (strcmp(name, "borders") == 0)
        out->borders = value;
    else if (strcmp(name, "insensitive_fg_color") == 0)
        out->insensitive_fg = value;
}

/*
 * scan_css() — read one css file: pull its @define-color lines into
 * <out> and append its @import targets to <imports>.  An @import is
 * resolved relative to the DIRECTORY OF THE FILE that names it (the
 * gtk-3.0 directory for the main css, its own directory for a file
 * that was itself imported).
 */
static void scan_css(const char *path, GtkThemeColors *out,
                     char imports[][PATH_MAX * 2], int *imports_n)
{
    char own_dir[PATH_MAX * 2];
    snprintf(own_dir, sizeof own_dir, "%s", path);
    char *slash = strrchr(own_dir, '/');
    if (slash)
        *slash = '\0';
    else
        own_dir[0] = '\0';

    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (isspace((unsigned char)*p))
            p++;

        if (strncmp(p, "@import", 7) == 0) {
            /* @import "gtk-dark.css"; — relative to the same dir */
            p += 7;
            while (*p && *p != '"')
                p++;
            if (*p != '"')
                continue;
            char *name = p + 1;
            char *end = strchr(name, '"');
            if (!end)
                continue;
            *end = '\0';
            if (*imports_n < GTKTHEME_MAX_FILES && *name && own_dir[0] &&
                    strchr(name, '/') == nullptr)   /* simple file name only */
                snprintf(imports[(*imports_n)++], PATH_MAX * 2,
                         "%s/%s", own_dir, name);
            continue;
        }

        if (strncmp(p, "@define-color", 13) != 0)
            continue;
        p += 13;
        while (isspace((unsigned char)*p))
            p++;
        char name[64];
        size_t n = 0;
        while (*p && !isspace((unsigned char)*p) && n < sizeof name - 1)
            name[n++] = *p++;
        name[n] = '\0';
        if (!n)
            continue;
        uint32_t value;
        if (parse_color(p, &value))
            gtktheme_store(out, name, value);
    }
    fclose(f);
}

/* ------------------------------------------------------------------ */
/* Theme lookup                                                        */
/* ------------------------------------------------------------------ */

/*
 * try_theme_dir() — scan <base>/<name>/gtk-3.0/gtk.css and its imports.
 */
static bool try_theme_dir(const char *base, const char *name,
                          GtkThemeColors *out)
{
    char dir[PATH_MAX * 2], css[PATH_MAX * 2];
    if (snprintf(dir, sizeof dir, "%s/%s", base, name) >= (int)sizeof dir)
        return false;
    if (snprintf(css, sizeof css, "%s/gtk-3.0/gtk.css", dir) >=
            (int)sizeof css)
        return false;

    FILE *probe = fopen(css, "r");
    if (!probe)
        return false;
    fclose(probe);

    /* the main file plus its (deduplicated) imports, breadth-first */
    char files[GTKTHEME_MAX_FILES][PATH_MAX * 2];
    char imports[GTKTHEME_MAX_FILES][PATH_MAX * 2];
    int files_n = 0, imports_n = 0;
    snprintf(files[files_n++], PATH_MAX * 2, "%s", css);
    scan_css(css, out, imports, &imports_n);

    while (imports_n > 0 && files_n < GTKTHEME_MAX_FILES) {
        char next[PATH_MAX * 2];
        snprintf(next, sizeof next, "%s", imports[--imports_n]);
        bool seen = false;
        for (int i = 0; i < files_n; i++)
            if (strcmp(files[i], next) == 0)
                seen = true;
        if (seen || access(next, R_OK) != 0)
            continue;
        snprintf(files[files_n++], PATH_MAX * 2, "%s", next);
        scan_css(next, out, imports, &imports_n);
    }
    return true;
}

static bool search_colon_list(const char *list, const char *name,
                              GtkThemeColors *out)
{
    if (!list || !*list)
        return false;
    char copy[4096];
    snprintf(copy, sizeof copy, "%s", list);
    char *dir = copy;
    while (dir) {
        char *colon = strchr(dir, ':');
        if (colon)
            *colon = '\0';
        if (*dir && try_theme_dir(dir, name, out))
            return true;
        dir = colon ? colon + 1 : nullptr;
    }
    return false;
}

/*
 * gtktheme_load() — resolve the theme named <theme> and fill <out>
 * with its structural colors.  False when no gtk-3.0/gtk.css was found
 * (the caller then keeps its Gruvbox palette); a found theme whose css
 * defines none of the colors we need still counts as loaded — the
 * caller keeps whichever roles it could not map.
 */
bool gtktheme_load(const char *theme, GtkThemeColors *out)
{
    if (!theme || !*theme)
        return false;
    *out = (GtkThemeColors){
        .bg = 0x0, .fg = 0x0, .base = 0x0,
        .selected_bg = 0x0, .selected_fg = 0x0,
        .borders = 0x0, .insensitive_fg = 0x0,
    };

    /* 1. $GTK_THEME_PATH — the explicit override list (tests use it) */
    if (search_colon_list(getenv("GTK_THEME_PATH"), theme, out))
        return true;

    /* 2. the user theme directories */
    const char *home = getenv("HOME");
    char user[PATH_MAX * 2];
    if (home && *home) {
        if (snprintf(user, sizeof user, "%s/.themes", home) <
                (int)sizeof user &&
                try_theme_dir(user, theme, out))
            return true;
        if (snprintf(user, sizeof user, "%s/.local/share/themes", home) <
                (int)sizeof user &&
                try_theme_dir(user, theme, out))
            return true;
    }

    /* 3. every XDG_DATA_DIRS entry + /themes (GALAXY_DATA_DIR is
     * prepended by the backend, so the bundled theme resolves here) */
    if (search_colon_list(getenv("XDG_DATA_DIRS"), theme, out))
        return true;

    /* 4. the classic system locations */
    if (try_theme_dir("/usr/share/themes", theme, out))
        return true;
    if (try_theme_dir("/usr/local/share/themes", theme, out))
        return true;
    return false;
}
