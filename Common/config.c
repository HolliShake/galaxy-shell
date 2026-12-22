/*
 * config.c — the shell configuration (Common/).
 *
 * Reads INI-style config files from the XDG standard locations and
 * answers typed queries with defaults:
 *
 *   $XDG_CONFIG_DIRS/galaxyshell/galaxy.conf     (default: /etc/xdg/...)
 *   $XDG_CONFIG_HOME/galaxyshell/galaxy.conf     (default: ~/.config/...)
 *
 * Later files override earlier ones, so per-user settings win over the
 * system defaults.  Every key is "section.key" (sections flattened);
 * see galaxy.conf.example in the project root for all supported keys.
 *
 * The INI parser is also exported (ini_parse) so Common/icontheme.c can
 * read index.theme files, which use the same syntax.
 */
#include "galaxy/galaxy.h"
#include <sys/stat.h>

/* The flat config store: up to this many "section.key" = "value" pairs.
 * 128 keys covers galaxy.conf.example, every [rules] entry and every
 * runtime Settings write with room to spare. */
#define CFG_MAX 128

static struct {
    char key[48];          /* "section.key" (flattened)                 */
    char val[256];         /* raw value text, trimmed                   */
} cfg[CFG_MAX];
static int cfg_n = 0;      /* entries in use                            */

/* ------------------------------------------------------------------ */
/* INI parsing                                                         */
/* ------------------------------------------------------------------ */

/*
 * rstrip() — drop trailing whitespace of <s> in place and return its
 * new length.  Leading whitespace is handled by the caller advancing
 * the pointer.
 */
static size_t rstrip(char *s, size_t n)
{
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n'))
        n--;                               /* drop trailing blanks */
    s[n] = '\0';
    return n;
}

/*
 * ini_parse() — parse one INI file, calling <cb> for every
 * "section/key = value" triple found (comments with # or ; and blank
 * lines are skipped).  Returns true when the file was read at all.
 *
 * The syntax accepted: [section] headers, "key = value" lines, '#'
 * and ';' full-line or trailing comments.  This covers both
 * galaxy.conf and the icon themes' index.theme.
 */
bool ini_parse(const char *path, IniCallback cb, void *user)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return false;                      /* file absent: not an error */

    char line[512];
    char section[48] = "";
    while (fgets(line, sizeof line, f)) {  /* line by line */
        char *p = line;
        while (*p == ' ' || *p == '\t')    /* skip leading blanks */
            p++;
        size_t n = rstrip(p, strlen(p));
        if (n == 0 || p[0] == '#' || p[0] == ';')
            continue;                      /* blank or comment */
        if (p[0] == '[') {                 /* section header */
            char *end = strchr(p, ']');
            if (!end)
                continue;                  /* malformed: ignore */
            *end = '\0';
            snprintf(section, sizeof section, "%s", p + 1);
            continue;
        }
        char *eq = strchr(p, '=');         /* key = value split */
        if (!eq)
            continue;
        *eq = '\0';
        char *key = p;
        char *val = eq + 1;
        rstrip(key, strlen(key));          /* trim both sides */
        while (*val == ' ' || *val == '\t')
            val++;
        /* Strip inline comments after whitespace; a leading '#' is also
         * used by color values such as "#28323f". */
        for (char *c = val; *c; c++) {
            if ((*c == '#' || *c == ';') && c > val &&
                    (c[-1] == ' ' || c[-1] == '\t')) {
                *c = '\0';
                break;
            }
        }
        rstrip(val, strlen(val));
        cb(user, section, key, val);
    }
    fclose(f);
    return true;
}

/*
 * cfg_put() — store/replace one "section.key" = value in the flat
 * config store (IniCallback for galaxy.conf files).
 */
static void cfg_put(void *user, const char *section, const char *key,
                    const char *val)
{
    (void)user;
    char full[48];
    snprintf(full, sizeof full, "%s.%s", section, key);
    for (int i = 0; i < cfg_n; i++) {      /* override existing */
        if (strcmp(cfg[i].key, full) == 0) {
            snprintf(cfg[i].val, sizeof cfg[i].val, "%s", val);
            return;
        }
    }
    if (cfg_n >= CFG_MAX)                  /* store full: drop it */
        return;
    snprintf(cfg[cfg_n].key, sizeof cfg[cfg_n].key, "%s", full);
    snprintf(cfg[cfg_n].val, sizeof cfg[cfg_n].val, "%s", val);
    cfg_n++;
}

/* ------------------------------------------------------------------ */
/* Live updates (Settings GUI)                                         */
/* ------------------------------------------------------------------ */

/*
 * config generation — bumped by cfg_touch() whenever a value changes
 * at runtime.  Modules that cache a config-derived value once (frame
 * radius, dock icon size, blur switches, ...) compare the generation
 * they cached at against the current one and re-read when it moved,
 * which is what makes "apply while running" work for cached values.
 */
static unsigned s_generation = 1;

unsigned config_generation(void)
{
    return s_generation;
}

void cfg_touch(void)
{
    s_generation++;
}

/*
 * config_set_value() — set or replace one "section.key" = "value" in
 * the in-memory store, exactly as if the user file had contained it.
 * The Settings GUI uses this for every change so later cfg_* reads
 * (and cached readers honoring config_generation()) see the new value
 * immediately.  Returns false only when the key is too long or the
 * store is full and the key is new.
 */
bool config_set_value(const char *key, const char *val)
{
    if (!key || !*key || !val)
        return false;
    if (strlen(key) >= sizeof cfg[0].key || strlen(val) >= sizeof cfg[0].val)
        return false;
    for (int i = 0; i < cfg_n; i++) {      /* override existing */
        if (strcmp(cfg[i].key, key) == 0) {
            snprintf(cfg[i].val, sizeof cfg[i].val, "%s", val);
            cfg_touch();
            return true;
        }
    }
    if (cfg_n >= CFG_MAX)
        return false;                      /* store full: drop it */
    snprintf(cfg[cfg_n].key, sizeof cfg[cfg_n].key, "%s", key);
    snprintf(cfg[cfg_n].val, sizeof cfg[cfg_n].val, "%s", val);
    cfg_n++;
    cfg_touch();
    return true;
}

/*
 * config_foreach() — visit every stored key/value in the flat store
 * (the Settings persistence writer uses it to know the full set of
 * live values when rewriting the user's galaxy.conf).
 */
void config_foreach(void (*fn)(const char *key, const char *val, void *user),
                    void *user)
{
    for (int i = 0; i < cfg_n; i++)
        fn(cfg[i].key, cfg[i].val, user);
}

/*
 * config_load() — read every XDG config location, in override order:
 * system-wide ($XDG_CONFIG_DIRS, default /etc/xdg) first, then the
 * per-user file ($XDG_CONFIG_HOME, default ~/.config).  Call once at
 * startup, before theme_init() builds the palette from it.
 */
void config_load(void)
{
    const char *dirs = getenv("XDG_CONFIG_DIRS");
    if (!dirs || !*dirs)
        dirs = "/etc/xdg";                 /* XDG default */

    char list[1024];
    snprintf(list, sizeof list, "%s", dirs);
    char *save = nullptr;
    /* each system dir: earlier files are overridden by later ones */
    for (char *d = strtok_r(list, ":", &save); d;
         d = strtok_r(nullptr, ":", &save)) {
        char path[1152];
        snprintf(path, sizeof path, "%s/galaxyshell/galaxy.conf", d);
        ini_parse(path, cfg_put, nullptr);
    }

    /* the user file wins over every system file */
    const char *home = getenv("XDG_CONFIG_HOME");
    char path[1152];
    if (home && *home == '/')
        snprintf(path, sizeof path, "%s/galaxyshell/galaxy.conf", home);
    else {
        const char *h = getenv("HOME");
        if (!h)
            h = "/";                       /* no HOME: root, best effort */
        snprintf(path, sizeof path, "%s/.config/galaxyshell/galaxy.conf", h);
    }
    ini_parse(path, cfg_put, nullptr);

    /* Bump the generation: readers that cache a config-derived value
     * against config_generation() (wallpaper_mode, the frame radius,
     * dock icon size, blur switches, ...) may have been called BEFORE
     * config_load — during backend init, wallpaper_init's first build
     * runs while outputs appear — and without this bump their cached
     * defaults survive the load forever (a configured "solid"
     * wallpaper mode stayed "tech"; the colour, read uncached, DID
     * switch — one screen, two sources of truth).  SIGHUP reloads run
     * through here too, so a reloaded mode is now honoured as well. */
    cfg_touch();
}

/* ------------------------------------------------------------------ */
/* Typed getters                                                        */
/* ------------------------------------------------------------------ */

/*
 * cfg_str() — a string value, or <def> when the key is unset/empty.
 * The pointer stays owned by the config store.
 */
const char *cfg_str(const char *key, const char *def)
{
    for (int i = 0; i < cfg_n; i++)
        if (strcmp(cfg[i].key, key) == 0 && cfg[i].val[0])
            return cfg[i].val;
    return def;
}

/*
 * cfg_int() — an integer value clamped into [<lo>, <hi>], or <def>
 * (also clamped) when unset or malformed.
 */
int cfg_int(const char *key, int def, int lo, int hi)
{
    if (def < lo) def = lo;                /* keep defaults sane too */
    if (def > hi) def = hi;
    for (int i = 0; i < cfg_n; i++) {
        if (strcmp(cfg[i].key, key) == 0 && cfg[i].val[0]) {
            char *end = nullptr;
            long v = strtol(cfg[i].val, &end, 10);
            if (end == cfg[i].val)
                break;                     /* not a number: default */
            if (v < lo) v = lo;
            if (v > hi) v = hi;
            return (int)v;
        }
    }
    return def;
}

/*
 * cfg_bool() — a boolean value ("1", "true", "yes", "on" — case
 * insensitive — mean true; anything else false), or <def> when unset.
 */
bool cfg_bool(const char *key, bool def)
{
    for (int i = 0; i < cfg_n; i++) {
        if (strcmp(cfg[i].key, key) == 0 && cfg[i].val[0]) {
            const char *t[] = { "1", "true", "yes", "on", nullptr };
            for (int j = 0; t[j]; j++)
                if (strcasecmp(cfg[i].val, t[j]) == 0)
                    return true;
            return false;
        }
    }
    return def;
}

