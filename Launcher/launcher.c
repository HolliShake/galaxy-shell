/*
 * launcher.c — the app launcher (Launcher/): a full-screen overlay
 * with a run-dialog.
 *
 * It scans .desktop files from /usr/share/applications and
 * ~/.local/share/applications, lets you filter them by typing, shows
 * each app's icon (resolved through the freedesktop.org Icon Theme
 * Specification — Common/icontheme.c, theme and size from galaxy.conf
 * [icons]), and can also execute an arbitrary command via the "Run:"
 * row — that is how GalaxyShell opens any external app, with the
 * spawned process detached so it survives the shell (see
 * Common/util.c spawn()).
 *
 * Open with Super+Space (or Super+Return), or by clicking the GALAXY
 * logo applet (Applets/logo.c).  While open, the launcher grabs the
 * keyboard: plain typing filters, arrows navigate, Return launches,
 * Esc closes.
 */
#include "galaxy/galaxy.h"
#include "galaxy/cairo_draw.h"
#include "galaxy/draw.h"
#include <ctype.h>
#include <dirent.h>
#include <sys/stat.h>

/* Layout constants: dialog width, visible rows, header/footer heights. */
#define MAX_APPS     512                     /* .desktop entries we keep    */
#define MAX_VISIBLE  8                       /* rows shown at once          */
#define BOX_W        600                     /* dialog width               */
#define ROW_H        52                       /* one result row             */
#define HEAD_H       72                      /* query area above the rows */
#define FOOT_H       38                      /* hint bar below the rows   */

/* Up to this many desktop-entry actions (Actions=) render on a row. */
#define MAX_ACTIONS 3
#define ACTION_CHIP_H 24
#define ACTION_CHIP_PAD_X 10
#define ACTION_CHIP_GAP 6

/*
 * App — one parsed .desktop entry (only the fields the launcher uses).
 */
typedef struct App {
    char name[96];          /* Name=         shown in the row             */
    char generic[96];       /* GenericName=  extra match target            */
    char exec[384];         /* Exec=         command to run                */
    char icon[128];         /* Icon=         icon-theme name or path       */
    char id[96];            /* desktop-file id (frecency key)              */
    char startup_class[96]; /* StartupWMClass= for matching live windows   */
    bool terminal;          /* Terminal=     run via a terminal emulator  */
    char action_names[MAX_ACTIONS][48];    /* [Desktop Action …] Name=     */
    char action_execs[MAX_ACTIONS][384];  /* … and their Exec=            */
    int  n_actions;
    cairo_surface_t *icon_image;
    bool icon_checked;
    unsigned icon_gen;      /* icon_theme_generation() it resolved with  */
} App;

static App  apps[MAX_APPS];  /* the scanned catalog, sorted by name */
static int  n_apps = 0;      /* entries in apps                     */

/*
 * matches — the current filter result.  The special rows — calculator,
 * run-command and web-search — lead the list when their query applies;
 * the app rows follow.  sel is the selected index into this array,
 * offset is the first visible row (a window into the list).
 */
typedef enum { RK_APP, RK_RUN, RK_SEARCH, RK_CALC } RowKind;

static App    *matches[MAX_APPS + 3];  /* special rows + the catalog   */
static RowKind kinds[MAX_APPS + 3];
static int     n_matches = 0;
static double  calc_result;            /* RK_CALC: the evaluated value */
static char    calc_text[48];          /* "= 42" for display          */

static Window lwin = None;   /* the full-screen overlay window          */
static bool   open = false;  /* is the launcher currently shown         */
static char   query[128];    /* what the user typed                      */
static int    sel = 0;       /* selected match index                     */
static int    offset = 0;    /* first visible row (scroll position)      */

/*
 * launcher_is_open() — is the overlay currently shown?  wm_dispatch
 * routes button events here instead of the WM while true.
 */
bool launcher_is_open(void)   { return open; }

/*
 * launcher_is_window() — is <w> the launcher window?  Used to route
 * Expose events back to launcher_paint().
 */
bool launcher_is_window(GWindow w) { return open && w == lwin; }

/* ------------------------------------------------------------------ */
/* .desktop scanning                                                    */
/* ------------------------------------------------------------------ */

/*
 * parse_desktop_file() — read one .desktop file into the catalog.
 *
 * Only the [Desktop Entry] section matters.  The parser reads line by
 * line: Name= / GenericName= / Exec= / Icon= fill the App struct
 * (first value wins, as the spec says); NoDisplay=true and Hidden=true
 * entries are skipped; Terminal=true is remembered so launch can wrap
 * the command in a terminal emulator; only Type=Application entries
 * are real apps (Type=Link / Directory are dropped).  Icon= is an icon
 * theme name or an absolute path, resolved later through the Icon
 * Theme Specification (Common/icontheme.c).
 */
static void parse_desktop_file(const char *path)
{
    if (n_apps >= MAX_APPS)                   /* catalog is full */
        return;
    FILE *f = fopen(path, "r");
    if (!f)
        return;

    App a;
    memset(&a, 0, sizeof a);                  /* zeroed App */
    bool in_main = false, no_display = false, is_app = false;
    char line[512];

    /* the desktop-file id (frecency key): the basename */
    const char *base = strrchr(path, '/');
    snprintf(a.id, sizeof a.id, "%.95s", base ? base + 1 : path);

    /* while reading [Desktop Action <id>] groups: which group index
     * (into the Actions= list) we are in, or -1 when in another */
    int action_slot = -1;
    char action_ids[MAX_ACTIONS][96];
    int n_action_ids = 0;

    while (fgets(line, sizeof line, f)) {      /* line by line */
        if (line[0] == '[') {                  /* section header */
            if (!in_main && strncmp(line, "[Desktop Entry]", 15) == 0) {
                in_main = true;               /* the group we want */
            } else if (in_main &&
                       strncmp(line, "[Desktop Action ", 16) == 0) {
                char group_id[96];
                action_slot = -1;
                if (sscanf(line + 16, "%95[^]]", group_id) == 1)
                    for (int i = 0; i < n_action_ids; i++)
                        if (strcmp(action_ids[i], group_id) == 0) {
                            action_slot = i;
                            break;
                        }
            } else if (in_main) {
                action_slot = -1;             /* unrelated section */
                if (line[0] != '[')
                    break;                   /* plain key: done */
            }
            continue;
        }
        if (!in_main)
            continue;                         /* before our group */

        if (action_slot >= 0) {               /* inside an action group */
            if (strncmp(line, "Name=", 5) == 0)
                sscanf(line + 5, "%47[^\n]", a.action_names[action_slot]);
            else if (strncmp(line, "Exec=", 5) == 0)
                sscanf(line + 5, "%383[^\n]", a.action_execs[action_slot]);
            continue;
        }
        if (!a.name[0] && strncmp(line, "Name=", 5) == 0)
            sscanf(line + 5, "%95[^\n]", a.name);
        else if (!a.generic[0] && strncmp(line, "GenericName=", 12) == 0)
            sscanf(line + 12, "%95[^\n]", a.generic);
        else if (!a.exec[0] && strncmp(line, "Exec=", 5) == 0)
            sscanf(line + 5, "%383[^\n]", a.exec);
        else if (!a.icon[0] && strncmp(line, "Icon=", 5) == 0) {
            sscanf(line + 5, "%127[^\n]", a.icon);
            size_t icon_len = strlen(a.icon);
            while (icon_len && (a.icon[icon_len - 1] == '\r' ||
                                a.icon[icon_len - 1] == ' ' ||
                                a.icon[icon_len - 1] == '\t'))
                a.icon[--icon_len] = '\0';
        }
        else if (!a.startup_class[0] &&
                 strncmp(line, "StartupWMClass=", 15) == 0)
            sscanf(line + 15, "%95[^\n]", a.startup_class);
        else if (strncmp(line, "NoDisplay=", 10) == 0)
            no_display = (strncmp(line + 10, "true", 4) == 0);
        else if (strncmp(line, "Hidden=", 7) == 0)
            no_display = no_display || (strncmp(line + 7, "true", 4) == 0);
        else if (strncmp(line, "Terminal=", 9) == 0)
            a.terminal = (strncmp(line + 9, "true", 4) == 0);
        else if (strncmp(line, "Type=", 5) == 0)
            is_app = (strncmp(line + 5, "Application", 11) == 0);
        else if (strncmp(line, "Actions=", 8) == 0) {
            /* pre-register the listed action ids so their groups can
             * be matched even if they appear after other sections */
            char ids[512];
            if (sscanf(line + 8, "%511[^\n]", ids) == 1) {
                char *save = nullptr;
                for (char *tok = strtok_r(ids, ",;", &save);
                        tok && n_action_ids < MAX_ACTIONS;
                        tok = strtok_r(nullptr, ",;", &save)) {
                    while (*tok && isspace((unsigned char)*tok))
                        tok++;
                    size_t id_len = strlen(tok);
                    while (id_len && isspace((unsigned char)tok[id_len - 1]))
                        tok[--id_len] = '\0';
                    if (!*tok)
                        continue;
                    snprintf(action_ids[n_action_ids],
                             sizeof action_ids[n_action_ids], "%s", tok);
                    n_action_ids++;
                }
            }
        }
    }
    fclose(f);

    /* Compact valid, declared actions so a missing group cannot leave
     * an empty chip between real actions. */
    a.n_actions = 0;
    for (int i = 0; i < n_action_ids; i++) {
        if (!a.action_execs[i][0] || !a.action_names[i][0])
            continue;
        if (a.n_actions != i) {
            memcpy(a.action_names[a.n_actions], a.action_names[i],
                   sizeof a.action_names[0]);
            memcpy(a.action_execs[a.n_actions], a.action_execs[i],
                   sizeof a.action_execs[0]);
        }
        a.n_actions++;
    }

    /* keep only usable, visible applications */
    int existing = -1;
    for (int i = 0; i < n_apps; i++) {
        if (strcmp(apps[i].id, a.id) == 0) {
            existing = i;
            break;
        }
    }
    if (a.name[0] && a.exec[0] && !no_display && is_app) {
        if (existing >= 0)
            apps[existing] = a;           /* later XDG directory wins */
        else
            apps[n_apps++] = a;
    } else if (existing >= 0) {
        /* A higher-priority Hidden=true / NoDisplay=true entry masks the
         * lower-priority desktop file with the same id. */
        memmove(&apps[existing], &apps[existing + 1],
                (size_t)(n_apps - existing - 1) * sizeof apps[0]);
        n_apps--;
    }
}

/*
 * scan_dir() — parse every *.desktop file of <dirpath> into the
 * catalog.  Files that vanish between readdir and fopen are skipped
 * by parse_desktop_file itself.
 */
static void scan_dir(const char *dirpath)
{
    DIR *d = opendir(dirpath);
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d)) != nullptr && n_apps < MAX_APPS) {
        size_t n = strlen(de->d_name);
        if (n < 9 || strcmp(de->d_name + n - 8, ".desktop") != 0)
            continue;                         /* not a desktop entry */
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dirpath, de->d_name);
        parse_desktop_file(path);
    }
    closedir(d);
}

/*
 * app_cmp() — qsort comparator: case-insensitive by app name, so the
 * catalog is alphabetical no matter how readdir ordered the files.
 */
static int app_cmp(const void *a, const void *b)
{
    const App *x = a, *y = b;
    return strcasecmp(x->name, y->name);
}

/* ------------------------------------------------------------------ */
/* Matching                                                             */
/* ------------------------------------------------------------------ */

/*
 * app_matches() — does app <a> match the (case-insensitive) query?
 * Hits count in the app name, the generic name or the exec line.
 */
/* ------------------------------------------------------------------ */
/* Frecency — launch-count ranking with recency decay                    */
/* ------------------------------------------------------------------ */

/*
 * The store persists in $XDG_CACHE_HOME/galaxyshell/frecency (default
 * ~/.cache/…): one "id count last_used_ms" triple per line.  The score
 * is the classic frequency / (1 + age_hours)^1.25, so heavy use wins
 * and old habits fade — the ordering GNOME Shell and Spotlight use.
 */
#define FREC_MAX 512
typedef struct {
    char id[96];
    unsigned count;
    unsigned long last_ms;
} FrecEntry;
static FrecEntry frec[FREC_MAX];
static int n_frec;

static FrecEntry *frec_find(const char *id)
{
    for (int i = 0; i < n_frec; i++)
        if (strcmp(frec[i].id, id) == 0)
            return &frec[i];
    return nullptr;
}

static double frec_score(const App *a)
{
    FrecEntry *e = frec_find(a->id);
    if (!e || !e->count)
        return 0.0;
    double hours = (double)(now_ms() - e->last_ms) / 3600000.0;
    return (double)e->count / pow(1.0 + hours, 1.25);
}

/* frecency_path() — the store's location, under XDG_CACHE_HOME. */
static void frecency_path(char *out, size_t cap)
{
    const char *cache = getenv("XDG_CACHE_HOME");
    if (!cache || !*cache) {
        const char *home = getenv("HOME");
        if (!home) home = "/tmp";
        snprintf(out, cap, "%s/.cache/galaxyshell/frecency", home);
    } else {
        snprintf(out, cap, "%s/galaxyshell/frecency", cache);
    }
}

static void frec_load(void)
{
    char path[512];
    frecency_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[256];
    while (n_frec < FREC_MAX && fgets(line, sizeof line, f)) {
        char id[96];
        unsigned count;
        unsigned long last;
        if (sscanf(line, "%95s %u %lu", id, &count, &last) == 3) {
            snprintf(frec[n_frec].id, sizeof frec[n_frec].id, "%s", id);
            frec[n_frec].count = count;
            frec[n_frec].last_ms = last;
            n_frec++;
        }
    }
    fclose(f);
}

static void frec_save(void)
{
    char path[512];
    frecency_path(path, sizeof path);
    char dir[512];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        mkdir(dir, 0700);            /* XDG cache dir; ignore failure */
    }
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    for (int i = 0; i < n_frec; i++)
        fprintf(f, "%s %u %lu\n", frec[i].id, frec[i].count, frec[i].last_ms);
    fclose(f);
}

/*
 * frec_record() — a launch happened: bump the count, stamp the time
 * and persist, so the ranking survives restarts.
 */
static void frec_record(const char *id)
{
    FrecEntry *e = frec_find(id);
    if (!e) {
        if (n_frec >= FREC_MAX)      /* full: drop the stalest entry */
            return;
        e = &frec[n_frec++];
        snprintf(e->id, sizeof e->id, "%s", id);
        e->count = 0;
    }
    e->count++;
    e->last_ms = now_ms();
    frec_save();
}

/* ------------------------------------------------------------------ */
/* Calculator — arithmetic queries                                       */
/* ------------------------------------------------------------------ */

/*
 * A tiny recursive-descent evaluator for + - * / % ^ ( ) and unary
 * minus over decimal numbers, written without strtod so the locale's
 * decimal-point setting can never surprise the grammar.  Returns true
 * when the WHOLE query is one expression; the result lands in *out.
 */
static const char *calc_p;               /* the cursor */

static void calc_skip(void)
{
    while (*calc_p == ' ' || *calc_p == '\t')
        calc_p++;
}

static bool calc_expr(double *out);

static bool calc_number(double *out)
{
    calc_skip();
    double v = 0.0;
    bool digits = false;
    while (*calc_p >= '0' && *calc_p <= '9') {
        v = v * 10.0 + (*calc_p - '0');
        calc_p++;
        digits = true;
    }
    if (*calc_p == '.') {                       /* fraction */
        calc_p++;
        double scale = 0.1;
        while (*calc_p >= '0' && *calc_p <= '9') {
            v += (*calc_p - '0') * scale;
            scale *= 0.1;
            calc_p++;
            digits = true;
        }
    }
    if (!digits)
        return false;
    *out = v;
    return true;
}

static bool calc_unary(double *out)
{
    calc_skip();
    if (*calc_p == '-') {
        calc_p++;
        if (!calc_unary(out))
            return false;
        *out = -*out;
        return true;
    }
    if (*calc_p == '(') {
        calc_p++;
        double v;
        if (!calc_expr(&v))
            return false;
        calc_skip();
        if (*calc_p != ')')
            return false;
        calc_p++;
        *out = v;
        return true;
    }
    return calc_number(out);
}

static bool calc_power(double *out)
{
    if (!calc_unary(out))
        return false;
    calc_skip();
    if (*calc_p == '^') {
        calc_p++;
        double rhs;
        if (!calc_power(&rhs))                  /* right-associative */
            return false;
        *out = pow(*out, rhs);
    }
    return true;
}

static bool calc_term(double *out)
{
    if (!calc_power(out))
        return false;
    for (;;) {
        calc_skip();
        char op = *calc_p;
        if (op != '*' && op != '/' && op != '%')
            return true;
        calc_p++;
        double rhs;
        if (!calc_power(&rhs))
            return false;
        if (op == '*')
            *out = *out * rhs;
        else {
            if (rhs == 0.0)
                return false;                   /* division by zero */
            *out = op == '/' ? *out / rhs : fmod(*out, rhs);
        }
    }
}

static bool calc_expr(double *out)
{
    if (!calc_term(out))
        return false;
    for (;;) {
        calc_skip();
        char op = *calc_p;
        if (op != '+' && op != '-')
            return true;
        calc_p++;
        double rhs;
        if (!calc_term(&rhs))
            return false;
        *out = op == '+' ? *out + rhs : *out - rhs;
    }
}

/* ------------------------------------------------------------------ */
/* Web search                                                            */
/* ------------------------------------------------------------------ */

/*
 * search_command() — build "xdg-open <engine>?q=<encoded query>" from
 * [launcher] search_url (default: DuckDuckGo).  The query is
 * percent-encoded so shell metacharacters and URLs stay intact.
 */
static void search_command(const char *q, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    char enc[320];
    size_t o = 0;
    for (const char *p = q; *p && o + 4 < sizeof enc; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            enc[o++] = (char)c;
        else {
            enc[o++] = '%';
            enc[o++] = hex[c >> 4];
            enc[o++] = hex[c & 15];
        }
    }
    enc[o] = '\0';
    const char *engine = cfg_str("launcher.search_url",
                                "https://duckduckgo.com/?q=");
    snprintf(out, cap, "xdg-open \"%s%s\"", engine, enc);
}

/*
 * app_matches() — case-insensitive substring match against the app's
 * name, generic name and Exec= line.
 */
static bool app_matches(App *a, const char *q)
{
    if (strcasestr(a->name, q))
        return true;
    if (a->generic[0] && strcasestr(a->generic, q))
        return true;
    if (strcasestr(a->exec, q))
        return true;
    return false;
}

/*
 * calc_try() — is the query one arithmetic expression?  Requires at
 * least one operator (a bare "42" is a search, not a calculation) and
 * the whole string consumed; formats the result into calc_text.
 */
static bool calc_try(const char *q)
{
    bool any_op = false;
    for (const char *p = q; *p; p++)
        if (*p == '+' || *p == '-' || *p == '*' || *p == '/' ||
                *p == '%' || *p == '^')
            any_op = true;
    if (!any_op)
        return false;
    double v;
    calc_p = q;
    if (!calc_expr(&v))
        return false;
    calc_skip();
    if (*calc_p)
        return false;                          /* trailing junk */
    if (isnan(v) || isinf(v))
        return false;
    if (fabs(v - (double)(long long)v) < 1e-9 &&
            fabs(v) < 1e15)
        snprintf(calc_text, sizeof calc_text, "= %lld",
                 (long long)v);
    else
        snprintf(calc_text, sizeof calc_text, "= %.6g", v);
    calc_result = v;
    return true;
}

/* match_cmp() — qsort for app rows: frecency score first, name tie. */
static int match_cmp(const void *pa, const void *pb)
{
    App *a = *(App *const *)pa;
    App *b = *(App *const *)pb;
    double sa = frec_score(a), sb = frec_score(b);
    if (sa > sb)
        return -1;
    if (sb > sa)
        return 1;
    return strcasecmp(a->name, b->name);
}

/*
 * recompute_matches() — rebuild the match list for the current query
 * and fix up the selection/scroll position around it.  The special
 * rows lead when they apply — the calculator ("= result") for an
 * arithmetic query, "Run: <query>" for any non-empty query, the web
 * search row — then the matching apps, ordered by frecency (launch
 * count with recency decay) so what you launch most floats up.
 */
static void recompute_matches(void)
{
    n_matches = 0;

    if (query[0] && calc_try(query)) {
        matches[n_matches] = nullptr;
        kinds[n_matches++] = RK_CALC;
    }
    if (query[0]) {
        matches[n_matches] = nullptr;
        kinds[n_matches++] = RK_RUN;
        matches[n_matches] = nullptr;
        kinds[n_matches++] = RK_SEARCH;
    }

    int n_apps_matched = 0;
    for (int i = 0; i < n_apps; i++)
        if (!query[0] || app_matches(&apps[i], query))
            matches[n_matches + n_apps_matched++] = &apps[i];
    qsort(matches + n_matches, (size_t)n_apps_matched, sizeof matches[0],
          match_cmp);
    n_matches += n_apps_matched;

    if (sel >= n_matches)
        sel = n_matches - 1;
    if (sel < 0)
        sel = 0;
    if (sel < offset)                         /* keep sel visible... */
        offset = sel;
    if (sel >= offset + MAX_VISIBLE)
        offset = sel - MAX_VISIBLE + 1;
    if (offset < 0)
        offset = 0;
}

/* ------------------------------------------------------------------ */
/* Open / close / run                                                   */
/* ------------------------------------------------------------------ */

/*
 * strip_field_codes() — remove the %f %F %u %U %-style field codes
 * from an Exec= line in place: the desktop-entry spec lets apps put
 * placeholders in Exec= that only make sense with arguments, and the
 * shell spawns the command as-is.
 */
static void strip_field_codes(char *s)
{
    char *p = s;
    while (*p) {                               /* scan the whole string */
        if (p[0] == '%' && ((p[1] >= 'a' && p[1] <= 'z') ||
                            (p[1] >= 'A' && p[1] <= 'Z'))) {
            memmove(p, p + 2, strlen(p + 2) + 1);   /* drop "%x" */
        } else {
            p++;
        }
    }
}

/*
 * launch_app() — spawn one app row (or one of its desktop actions):
 * field codes stripped, wrapped in "x-terminal-emulator -e" when the
 * entry asked for a terminal.  Every launch bumps the frecency store.
 */
static void launch_app(App *a, int action)
{
    if (!a)
        return;
    char exec[384];
    snprintf(exec, sizeof exec, "%s", a->exec);
    if (action >= 0 && action < a->n_actions)
        snprintf(exec, sizeof exec, "%s", a->action_execs[action]);
    strip_field_codes(exec);
    char cmd[512];
    if (a->terminal)
        snprintf(cmd, sizeof cmd, "x-terminal-emulator -e %s", exec);
    else
        snprintf(cmd, sizeof cmd, "%s", exec);
    frec_record(a->id);                       /* the ranking remembers */
    if (launcher_is_open())
        launcher_toggle();                    /* close first */
    spawn(cmd);
}

/*
 * launch_selection() — run the selected row.  The calculator row puts
 * the result into the query (ready to reuse); the run row executes
 * the raw query; the search row opens the engine; an app row runs its
 * Exec= (field codes stripped) — or, with <action> >= 0, that desktop
 * action of the selected app.
 */
static void launch_selection(void)
{
    RowKind kind = kinds[sel];
    App *a = matches[sel];

    if (kind == RK_CALC) {
        /* keep the result in the query line: reusable, copyable */
        snprintf(query, sizeof query, "%.24g", calc_result);
        sel = 0;
        offset = 0;
        recompute_matches();
        launcher_paint();
        return;
    }
    if (kind == RK_RUN) {
        char cmd[512];
        snprintf(cmd, sizeof cmd, "%s", query);
        launcher_toggle();                   /* close first */
        spawn(cmd);
        return;
    }
    if (kind == RK_SEARCH) {
        char cmd[640];
        search_command(query, cmd, sizeof cmd);
        launcher_toggle();
        spawn(cmd);
        return;
    }
    launch_app(a, -1);
}

/*
 * launcher_open() — show the overlay: reset the query, recompute the
 * (empty-query) matches, paint before mapping (so the first visible
 * frame is complete), map the window (mapping raises it) and grab the
 * keyboard so all typing reaches the launcher.
 */
static void launcher_open(void)
{
    if (open)
        return;
    open = true;
    query[0] = '\0';                          /* fresh session */
    sel = 0;
    offset = 0;
    recompute_matches();
    launcher_paint();                     /* draw before mapping        */
    backend_surface_map(lwin);
    backend_surface_raise(lwin);     /* map alone does not restack    */
    if (!backend->grab_keyboard())
        fprintf(stderr, GALAXY_NAME ": launcher keyboard grab failed\n");
}

/*
 * launcher_close() — hide the overlay and release the keyboard grab
 * so the WM's shortcuts work again.
 */
static void launcher_close(void)
{
    if (!open)
        return;
    open = false;
    backend->ungrab_keyboard();
    backend_surface_unmap(lwin);
}

/*
 * launcher_toggle() — open/close switch, driven by Super+Space and the
 * logo applet click.
 */
void launcher_toggle(void)
{
    if (open)
        launcher_close();
    else
        launcher_open();
}

/* ------------------------------------------------------------------ */
/* Keyboard                                                             */
/* ------------------------------------------------------------------ */

/*
 * launcher_key() — one key event while the overlay is open.
 * Returns true when the event was consumed (the WM then ignores it).
 *
 * The event is the backend-neutral GalaxyKeyEvent: the backend has
 * already resolved the shift-aware keysym and the typed unicode
 * character, so this module owns no keymap code.
 *
 * Super-modified keys fall back to the WM (Super+Space closes us).
 * Handled here: Esc closes; Return launches the selection; Backspace
 * deletes the last query character; Up/Down/Home/End move the
 * selection (wrapping); every other printable character is appended to
 * the query.  Unknown keys are swallowed — no WM shortcut may leak
 * into a text field.
 */
bool launcher_key(const GalaxyKeyEvent *e)
{
    if (!open)
        return false;

    uint32_t sym = e->keysym;

    /* modifiers that belong to the WM: fall back to wm_key() */
    if (e->modifiers & (GMOD_CONTROL | GMOD_ALT | GMOD_SUPER)) {
        if (sym == ' ' || sym == GALAXY_KEY_Return ||
                sym == GALAXY_KEY_Escape)
            return false;                    /* let Super+Space close us */
    }

    switch (sym) {
    case GALAXY_KEY_Escape:
        launcher_close();
        return true;
    case GALAXY_KEY_Return:
        if (n_matches > 0)
            launch_selection();
        return true;
    case GALAXY_KEY_BackSpace:
        if (query[0]) {                      /* delete the last char */
            query[strlen(query) - 1] = '\0';
            sel = 0;
            offset = 0;
            recompute_matches();
            launcher_paint();
        }
        return true;
    case GALAXY_KEY_Up:
        if (n_matches) {                     /* previous, wrapping */
            sel = ((sel - 1) % n_matches + n_matches) % n_matches;
            recompute_matches();
            launcher_paint();
        }
        return true;
    case GALAXY_KEY_Down:
        if (n_matches) {                     /* next, wrapping */
            sel = (sel + 1) % n_matches;
            recompute_matches();
            launcher_paint();
        }
        return true;
    case GALAXY_KEY_Home:
        sel = 0;                             /* jump to the top */
        recompute_matches();
        launcher_paint();
        return true;
    case GALAXY_KEY_End:
        sel = n_matches ? n_matches - 1 : 0; /* jump to the bottom */
        recompute_matches();
        launcher_paint();
        return true;
    default:
        break;
    }

    /* Ctrl+1..3: run the selected app's n-th desktop action */
    if ((e->modifiers & GMOD_CONTROL) && e->unicode >= '1' && e->unicode <= '9') {
        int n = (int)(e->unicode - '1');
        if (n_matches && sel >= 0 && sel < n_matches &&
                kinds[sel] == RK_APP && matches[sel]) {
            App *a = matches[sel];
            if (n < a->n_actions) {
                launch_app(a, n);
                return true;
            }
        }
        return true;
    }

    /* plain typing: append the character to the query (the backend
     * resolved the unicode already — no keymap code here) */
    if (e->unicode >= 32 && e->unicode != 127) {
        size_t ql = strlen(query);
        if (ql < sizeof query - 1) {          /* stay in the buffer */
            query[ql] = (char)e->unicode;
            query[ql + 1] = '\0';
            sel = 0;                         /* restart at the top */
            offset = 0;
            recompute_matches();
            launcher_paint();
        }
        return true;
    }
    return true;                            /* swallowed: no WM shortcuts */
}

static int action_chip_at(App *a, int row_x, int row_y, int row_w,
                          int pointer_x, int pointer_y)
{
    if (!a || !a->n_actions)
        return -1;
    XftFont *font = font_get(FONT_LAUNCH_TINY);
    if (!font)
        return -1;
    int chip_y = row_y + (ROW_H - ACTION_CHIP_H) / 2;
    if (pointer_y < chip_y || pointer_y >= chip_y + ACTION_CHIP_H)
        return -1;

    int cx = row_x + row_w - 12;
    int ts = icon_size() + 12;
    for (int i = a->n_actions - 1; i >= 0; i--) {
        int chip_w = text_width(font, a->action_names[i]) +
                     2 * ACTION_CHIP_PAD_X;
        cx -= chip_w;
        if (cx < row_x + 14 + ts + 16)
            break;
        if (pointer_x >= cx && pointer_x < cx + chip_w)
            return i;
        cx -= ACTION_CHIP_GAP;
    }
    return -1;
}

/*
 * launcher_button() — a click landed on the overlay (the overlay
 * window covers the whole screen, so every click while open arrives
 * here).  Left button: a row inside the dialog launches it; a click
 * anywhere else closes the launcher.
 */
void launcher_button(const GalaxyPointerEvent *ev)
{
    if (!open)
        return;
    int x = ev->x, y = ev->y;
    int X, Y, W, bh;                            /* same rect as paint */
    launcher_dialog_rect(&X, &Y, &W, &bh);

    if (ev->button != GBUTTON_LEFT)          /* only the left button */
        return;

    if (x >= X && x <= X + W && y >= Y && y <= Y + bh) {
        /* inside the dialog: which visible row was clicked? */
        int row_y = y - Y - HEAD_H;
        if (row_y >= 0 && row_y < MAX_VISIBLE * ROW_H) {
            int row = row_y / ROW_H;
            int index = offset + row;
            if (index >= 0 && index < n_matches) {
                if (index == sel && kinds[index] == RK_APP &&
                        matches[index]) {
                    int action = action_chip_at(matches[index], X + 12,
                            Y + HEAD_H + row * ROW_H, W - 24, x, y);
                    if (action >= 0) {
                        launch_app(matches[index], action);
                        return;
                    }
                }
                sel = index;
                launch_selection();
            }
        }
        return;
    }
    launcher_close();                         /* scrim click = cancel */
}

/* ------------------------------------------------------------------ */
/* Painting                                                             */
/* ------------------------------------------------------------------ */

/*
 * draw_row() — paint one result row at (x, y): the Material selection
 * highlight (primaryContainer pill with a primary outline), the icon
 * tile — the app's icon from the icon theme when one exists, else a
 * a consistently styled surface behind the app's icon or fallback
 * glyph — and the label: the app name, or "Run: <query>" for the
 * command row.
 */
static void draw_row(Window w, int x, int y, int width, RowKind kind,
                     App *a, bool is_sel, int index)
{
    int ts = icon_size() + 12;                 /* tile size */
    int ty = y + (ROW_H - 6 - ts) / 2;
    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, w)) {
        if (is_sel) {
            galaxy_cairo_fill_rounded(
                canvas.context, pal_alpha(PAL_PRIMARY_CONTAINER, 0xd0),
                x, y, width, ROW_H - 6, 12);
            galaxy_cairo_stroke_rounded(canvas.context, pal(PAL_PRIMARY),
                                        x, y, width, ROW_H - 6, 12, 1);
        }
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal(PAL_FRAME_BG),
                                  x + 14, ty, ts, ts, 10);
        galaxy_cairo_stroke_rounded(canvas.context,
                                  pal_alpha(PAL_FRAME, 0x70),
                                  x + 14, ty, ts, ts, 10, 1);
        galaxy_cairo_end(&canvas);
    }

    /* The tile content: use Cairo's high-quality image filter for
     * themed icons, and the glyph fallback when no image is available.
     * A theme flip bumps icon_theme_generation(), so a row decoded under
     * the previous theme re-resolves instead of keeping its stale tile. */
    if (a && a->icon[0] && (!a->icon_checked ||
            a->icon_gen != icon_theme_generation())) {
        if (a->icon_image)
            cairo_surface_destroy(a->icon_image);
        a->icon_image = icon_surface(a->icon, icon_size());
        a->icon_checked = true;
        a->icon_gen = icon_theme_generation();
    }
    if (a && a->icon_image) {
        int isz = icon_size();
        int iw = cairo_image_surface_get_width(a->icon_image);
        int ih = cairo_image_surface_get_height(a->icon_image);
        if (iw > 0 && ih > 0) {
            double fit = fmin((double)isz / iw, (double)isz / ih);
            double dw = iw * fit, dh = ih * fit;
            double dx = x + 14 + (ts - dw) / 2.0;
            double dy = ty + (ts - dh) / 2.0;
            GalaxyCairo canvas;
            if (galaxy_cairo_begin(&canvas, w)) {
                cairo_save(canvas.context);
                cairo_translate(canvas.context, dx, dy);
                cairo_scale(canvas.context, fit, fit);
                cairo_set_source_surface(canvas.context, a->icon_image, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(canvas.context),
                                         CAIRO_FILTER_BEST);
                cairo_paint(canvas.context);
                cairo_restore(canvas.context);
                galaxy_cairo_end(&canvas);
            }
        }
    } else {
        char tile[8];                          /* the tile glyph */
        if (kind == RK_CALC) {
            tile[0] = '=';
            tile[1] = 0;
        } else if (kind == RK_SEARCH) {
            tile[0] = (char)0xe2;              /* "⌕" magnifier */
            tile[1] = (char)0x8c;
            tile[2] = (char)0x95;
            tile[3] = 0;
        } else if (kind == RK_RUN || !a) {
            tile[0] = (char)0xc2;               /* "»" */
            tile[1] = (char)0xbb;
            tile[2] = 0;
        } else {
            const char *p = a->name;
            while (*p && *p == ' ')
                p++;
            tile[0] = (char)toupper((unsigned char)(*p ? *p : '?'));
            tile[1] = 0;
        }
        XftFont *tf = font_get(FONT_LAUNCH_BOLD);
        draw_text(w, tf, x + 14 + ts / 2 - text_width(tf, tile) / 2,
                  ty + ts / 2 + 5, tile, pal(PAL_BG));
    }

    /* the label by row kind */
    const char *label;
    char runlabel[192];
    if (kind == RK_CALC) {
        label = calc_text;
    } else if (kind == RK_SEARCH) {
        snprintf(runlabel, sizeof runlabel, "Search the web for \"%s\"", query);
        label = runlabel;
    } else if (kind == RK_RUN) {
        snprintf(runlabel, sizeof runlabel, "Run: %s", query);
        label = runlabel;
    } else {
        label = a->name;
    }

    XftFont *f = is_sel ? font_get(FONT_LAUNCH_BOLD) : font_get(FONT_LAUNCH);
    draw_text(w, f, x + 14 + ts + 16, y + ROW_H / 2 - 2, label,
              is_sel ? pal(PAL_ON_PRIMARY) : pal(PAL_TEXT_DIM));

    /* selected app rows show their desktop actions as chips; Ctrl+1..3
     * runs them (section 8) */
    if (is_sel && kind == RK_APP && a && a->n_actions) {
        XftFont *ff = font_get(FONT_LAUNCH_TINY);
        if (ff) {
            int cx = x + width - 12;
            for (int i = a->n_actions - 1; i >= 0; i--) {
                int label_w = text_width(ff, a->action_names[i]);
                int cw = label_w + 2 * ACTION_CHIP_PAD_X;
                cx -= cw;
                if (cx < x + 14 + ts + 16)
                    break;                     /* no room: skip the rest */
                int chip_y = y + (ROW_H - ACTION_CHIP_H) / 2;
                win_rounded(w, pal_alpha(PAL_FRAME_BG, 0xc0),
                            pal_alpha(PAL_FRAME, 0xa0),
                            cx, chip_y, cw, ACTION_CHIP_H, ACTION_CHIP_H / 2);
                int text_y = chip_y +
                             (ACTION_CHIP_H - ff->ascent - ff->descent) / 2 +
                             ff->ascent;
                draw_text(w, ff, cx + (cw - label_w) / 2, text_y,
                          a->action_names[i], pal(PAL_TEXT));
                cx -= ACTION_CHIP_GAP;
            }
        }
    }
}

/*
 * launcher_window() — the overlay window (the compositor blurs the
 * backdrop behind its dialog before painting it).
 */
GWindow launcher_window(void)
{
    return lwin;
}

/*
 * launcher_dialog_rect() — the dialog's on-screen rectangle, the
 * single source of truth for paint, clicks and the backdrop blur.
 */
void launcher_dialog_rect(int *x, int *y, int *w, int *h)
{
    *w = BOX_W;
    *x = (sw - BOX_W) / 2;
    *h = HEAD_H + MAX_VISIBLE * ROW_H + FOOT_H;
    *y = sh / 2 - *h / 2;
}

/*
 * launcher_paint() — draw the whole overlay: the dark scrim, the
 * rounded dialog, the header (prompt glyph,
 * query text and a caret), the visible result rows (or the "no
 * matches" hint), and the footer with key hints and the match count.
 */
void launcher_paint(void)
{
    if (!open || !lwin)
        return;
    Window w = lwin;

    /* scrim: the background tone at ~37% — frosted under the blur */
    win_fill(w, pal_alpha(PAL_BG, 0x60), 0, 0, sw, sh);

    /* dialog geometry (the single source: launcher_dialog_rect) */
    int X, Y, W, bh;
    launcher_dialog_rect(&X, &Y, &W, &bh);

    /* box: surfaceContainerHigh glass with a subtle outline */
    win_rounded(w, pal_alpha(PAL_FRAME_BG, 0xd0), pal_alpha(PAL_FRAME, 0x80),
                X, Y, W, bh, 16);

    /* header: prompt + query + caret */
    XftFont *qf = font_get(FONT_LAUNCH_QUERY);
    draw_text(w, qf, X + 28, Y + 44, "\xc2\xbb", pal(PAL_PRIMARY));
    int tx = X + 28 + text_width(qf, "\xc2\xbb") + 12;
    int maxqw = W - 60 - (tx - X);            /* query never leaves the box */
    char shown[128];
    snprintf(shown, sizeof shown, "%s", query);
    while (shown[0] && text_width(qf, shown) > maxqw)
        shown[strlen(shown) - 1] = '\0';      /* truncate from the right */
    if (shown[0])
        draw_text(w, qf, tx, Y + 44, shown, pal(PAL_TEXT));
    win_fill(w, pal(PAL_PRIMARY), tx + text_width(qf, shown) + 4, Y + 30, 2, 20);

    /* rows */
    int rows_y = Y + HEAD_H;
    int n_vis = n_matches < MAX_VISIBLE ? n_matches : MAX_VISIBLE;
    for (int i = 0; i < n_vis; i++) {         /* the visible window */
        int idx = offset + i;
        draw_row(w, X + 12, rows_y + i * ROW_H, W - 24, kinds[idx],
                 matches[idx], idx == sel, idx);
    }
    if (!n_matches) {                         /* empty result hint */
        draw_text(w, font_get(FONT_LAUNCH), X + 30, rows_y + ROW_H,
                  "No matching apps — press Esc", pal(PAL_TEXT_DIM));
    }

    /* footer hints */
    XftFont *ff = font_get(FONT_LAUNCH_TINY);
    draw_text(w, ff, X + 24, Y + bh - 14,
              "\xe2\x86\xb5 launch      esc close      \xe2\x86\x91\xe2\x86\x93 select      ctrl+1-3 action",
              pal(PAL_TEXT_DIM));
    char count[32];
    snprintf(count, sizeof count, "%d apps", n_matches);
    draw_text(w, ff, X + W - 24 - text_width(ff, count), Y + bh - 14,
              count, pal(PAL_TEXT_DIM));
}

/*
 * launcher_init() — build the catalog and the overlay window.
 * Scans both .desktop directories, sorts the result alphabetically and
 * precomputes the empty-query match list.  The overlay itself is a
 * full-screen override-redirect ARGB window (glass when the
 * compositor runs), unmapped until first opened.
 */
void launcher_init(void)
{
    frec_load();                    /* the launch-count ranking (Sec 8) */
    const char *data_dirs = getenv("XDG_DATA_DIRS");
    if (!data_dirs || !*data_dirs)
        data_dirs = "/usr/local/share:/usr/share";
    char dirs[1024];
    snprintf(dirs, sizeof dirs, "%s", data_dirs);
    char paths[16][1024];
    int path_n = 0;
    char *save = nullptr;
    for (char *dir = strtok_r(dirs, ":", &save);
         dir && path_n < 16;
         dir = strtok_r(nullptr, ":", &save)) {
        snprintf(paths[path_n++], sizeof paths[0], "%s", dir);
    }
    /* System directories have ascending XDG priority, so scan them in
     * reverse: /usr/share entries are replaced by /usr/local/share. */
    for (int i = path_n - 1; i >= 0; i--) {
        char path[1152];
        snprintf(path, sizeof path, "%s/applications", paths[i]);
        scan_dir(path);
    }
    const char *data_home = getenv("XDG_DATA_HOME");
    if (data_home && *data_home == '/') {
        char path[1024];
        snprintf(path, sizeof path, "%s/applications", data_home);
        scan_dir(path);
    }
    const char *home = getenv("HOME");
    if (home) {                               /* user-local entries win */
        char path[1024];
        snprintf(path, sizeof path, "%s/.local/share/applications", home);
        scan_dir(path);
    }
    qsort(apps, (size_t)n_apps, sizeof apps[0], app_cmp);
    recompute_matches();

    /* full-screen unmanaged glass surface via the backend interface */
    GalaxySurfaceDesc desc = surface_desc(0, 0, sw, sh,
                                          GEM_EXPOSE | GEM_PRESS,
                                          true, true);
    lwin = backend_surface_create(&desc);
}

void launcher_shutdown(void)
{
    launcher_close();
    for (int i = 0; i < n_apps; i++) {
        if (apps[i].icon_image)
            cairo_surface_destroy(apps[i].icon_image);
        apps[i].icon_image = nullptr;
    }
    if (lwin != None) {
        galaxy_cairo_forget(lwin);
        gdraw_forget(lwin);
        backend_surface_destroy(lwin);
        lwin = None;
    }
    n_apps = 0;
    n_matches = 0;
}

static App *app_find_id(const char *id)
{
    if (!id || !*id)
        return nullptr;
    for (int i = 0; i < n_apps; i++)
        if (strcmp(apps[i].id, id) == 0)
            return &apps[i];
    return nullptr;
}

bool launcher_app_info(const char *id, char *name, int name_size)
{
    App *a = app_find_id(id);
    if (!a)
        return false;
    if (name && name_size > 0)
        snprintf(name, (size_t)name_size, "%s", a->name);
    return true;
}

cairo_surface_t *launcher_app_icon_surface(const char *id, int size)
{
    App *a = app_find_id(id);
    if (!a || !a->icon[0] || size < 1)
        return nullptr;
    return icon_surface(a->icon, size);
}

/*
 * launcher_client_icon_surface() — the ONE app-icon resolution shared
 * by the launcher rows, the dock buttons and window titlebars:
 * the client's own icon when it set _NETWM_ICON, otherwise the
 * matching desktop entry's themed icon (matched through the window
 * class / StartupWMClass, the same way the dock pins apps).
 *
 * Returns a REFERENCED surface the caller must destroy (it may be
 * null when the window has neither an icon nor a desktop entry — the
 * caller then shows its generic fallback tile).  The desktop-entry
 * image is cached per app entry and keyed on the icon-theme
 * generation, so a theme change re-resolves it and the titlebar
 * updates with the launcher.
 */
cairo_surface_t *launcher_client_icon_surface(Client *c, int size)
{
    if (!c || size < 1)
        return nullptr;
    cairo_surface_t *win = taskbar_client_icon(c, size);
    if (win)
        return win;                     /* the window's own _NET_WM_ICON */
    char id[96];
    if (!launcher_app_id_for_client(c, id, sizeof id)) {
            return nullptr;
    }
    App *a = app_find_id(id);
    if (!a || !a->icon[0])
        return nullptr;
    if (a->icon_image && a->icon_checked &&
            a->icon_gen == icon_theme_generation())
        return cairo_surface_reference(a->icon_image);
    if (a->icon_image)
        cairo_surface_destroy(a->icon_image);
    a->icon_image = icon_surface(a->icon, size);
    a->icon_checked = true;
    a->icon_gen = icon_theme_generation();
    /* the cache owns the decoded surface; hand out a reference */
    return a->icon_image
        ? cairo_surface_reference(a->icon_image) : nullptr;
}

bool launcher_app_id_for_client(Client *c, char *id, int id_size)
{
    if (!c || !id || id_size < 1)
        return false;
    XClassHint hint = { 0 };
    XGetClassHint(dpy, c->win, &hint);
    const char *classes[] = { hint.res_class, hint.res_name };
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n_apps; i++) {
            App *a = &apps[i];
            char base[96];
            snprintf(base, sizeof base, "%s", a->id);
            char *dot = strrchr(base, '.');
            if (dot)
                *dot = '\0';
            for (int j = 0; j < 2; j++) {
                const char *candidate = classes[j];
                if (!candidate || !*candidate)
                    continue;
                bool matched = pass == 0
                    ? a->startup_class[0] &&
                      strcasecmp(candidate, a->startup_class) == 0
                    : strcasecmp(candidate, base) == 0 ||
                      strcasecmp(candidate, a->name) == 0;
                if (matched) {
                    snprintf(id, (size_t)id_size, "%s", a->id);
                    if (hint.res_name)
                        XFree(hint.res_name);
                    if (hint.res_class)
                        XFree(hint.res_class);
                    return true;
                }
            }
        }
    }
    if (hint.res_name)
        XFree(hint.res_name);
    if (hint.res_class)
        XFree(hint.res_class);
    return false;
}

bool launcher_launch_id(const char *id)
{
    App *a = app_find_id(id);
    if (!a)
        return false;
    launch_app(a, -1);
    return true;
}

bool launcher_draw_app_icon(Window w, const char *id, int x, int y, int size)
{
    App *a = app_find_id(id);
    if (!a || !a->icon[0] || size < 1)
        return false;
    /* resolve through the generation-aware App cache (a theme flip
     * re-resolves), paint through the Cairo canvas like the rows do */
    if (a->icon_image && a->icon_checked &&
            a->icon_gen != icon_theme_generation()) {
        cairo_surface_destroy(a->icon_image);
        a->icon_image = nullptr;
        a->icon_checked = false;
    }
    if (!a->icon_checked) {
        a->icon_image = icon_surface(a->icon, size);
        a->icon_checked = true;
        a->icon_gen = icon_theme_generation();
    }
    if (!a->icon_image)
        return false;
    GalaxyCairo canvas;
    if (!galaxy_cairo_begin(&canvas, w))
        return false;
    cairo_save(canvas.context);
    cairo_translate(canvas.context, x, y);
    cairo_scale(canvas.context, (double)size, (double)size);
    cairo_set_source_surface(canvas.context, a->icon_image, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(canvas.context),
                             CAIRO_FILTER_BEST);
    cairo_paint(canvas.context);
    cairo_restore(canvas.context);
    galaxy_cairo_end(&canvas);
    return true;
}
