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

/*
 * App — one parsed .desktop entry (only the fields the launcher uses).
 */
typedef struct App {
    char name[96];          /* Name=         shown in the row             */
    char generic[96];       /* GenericName=  extra match target            */
    char exec[384];         /* Exec=         command to run                */
    char icon[128];         /* Icon=         icon-theme name or path       */
    bool terminal;          /* Terminal=     run via a terminal emulator  */
} App;

static App  apps[MAX_APPS];  /* the scanned catalog, sorted by name */
static int  n_apps = 0;      /* entries in apps                     */

/*
 * matches — the current filter result.  Entry 0 is the "Run: <query>"
 * row when the query is non-empty (stored as a null App*); the rest
 * point into apps.  sel is the selected index into this array, offset
 * is the first visible row (a window into the list).
 */
static App *matches[MAX_APPS + 1];      /* +1 for the run-command row  */
static int  n_matches = 0;
static bool has_run_row = false;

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
bool launcher_is_window(Window w) { return open && w == lwin; }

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

    while (fgets(line, sizeof line, f)) {      /* line by line */
        if (line[0] == '[') {                  /* section header */
            if (!in_main && strncmp(line, "[Desktop Entry]", 15) == 0)
                in_main = true;               /* the group we want */
            else if (in_main)
                break;                       /* next section: done */
            continue;
        }
        if (!in_main)
            continue;                         /* before our group */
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
        else if (strncmp(line, "NoDisplay=", 10) == 0)
            no_display = (strncmp(line + 10, "true", 4) == 0);
        else if (strncmp(line, "Hidden=", 7) == 0)
            no_display = no_display || (strncmp(line + 7, "true", 4) == 0);
        else if (strncmp(line, "Terminal=", 9) == 0)
            a.terminal = (strncmp(line + 9, "true", 4) == 0);
        else if (strncmp(line, "Type=", 5) == 0)
            is_app = (strncmp(line + 5, "Application", 11) == 0);
    }
    fclose(f);

    /* keep only usable, visible applications */
    if (a.name[0] && a.exec[0] && !no_display && is_app)
        apps[n_apps++] = a;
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
 * recompute_matches() — rebuild the match list for the current query
 * and fix up the selection/scroll position around it:
 *   - a non-empty query gets the "Run: <query>" row at index 0;
 *   - sel is clamped into range, then offset is nudged so the selected
 *     row is always inside the MAX_VISIBLE window.
 */
static void recompute_matches(void)
{
    n_matches = 0;
    has_run_row = query[0] != '\0';
    if (has_run_row)
        matches[n_matches++] = nullptr;       /* run-command row */
    for (int i = 0; i < n_apps && n_matches < MAX_APPS; i++)
        if (app_matches(&apps[i], query))    /* filter the catalog */
            matches[n_matches++] = &apps[i];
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
 * launch_selection() — run the selected row.
 * The run row (matches[sel] == nullptr) executes the raw query;
 * an app row executes its Exec= (field codes stripped), wrapped in
 * "x-terminal-emulator -e" when the entry asked for a terminal.  The
 * overlay closes first — the launcher grabs the keyboard, and the
 * spawned app must receive its input — then spawn() detaches the
 * child so it outlives the shell.
 */
static void launch_selection(void)
{
    App *a = matches[sel];
    char cmd[512];
    if (!a) {                                /* run-command row */
        snprintf(cmd, sizeof cmd, "%s", query);
    } else {
        char exec[384];
        snprintf(exec, sizeof exec, "%s", a->exec);
        strip_field_codes(exec);
        if (a->terminal)
            snprintf(cmd, sizeof cmd, "x-terminal-emulator -e %s", exec);
        else
            snprintf(cmd, sizeof cmd, "%s", exec);
    }
    launcher_toggle();                       /* close first */
    spawn(cmd);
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
    XMapWindow(dpy, lwin);
    XRaiseWindow(dpy, lwin);     /* map alone does not restack    */
    if (XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync, CurrentTime)
            != GrabSuccess)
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
    XUngrabKeyboard(dpy, CurrentTime);
    XUnmapWindow(dpy, lwin);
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
 * Super-modified keys fall back to the WM (Super+Space closes us).
 * Handled here: Esc closes; Return launches the selection; Backspace
 * deletes the last query character; Up/Down/Home/End move the
 * selection (wrapping); every other printable character is appended to
 * the query.  Unknown keys are swallowed — no WM shortcut may leak
 * into a text field.
 */
bool launcher_key(XKeyEvent *e)
{
    if (!open)
        return false;

    KeySym sym = XLookupKeysym(e, (e->state & ShiftMask) ? 1 : 0);

    /* modifiers that belong to the WM: fall back to wm_key() */
    if (e->state & (ControlMask | Mod1Mask | Mod4Mask)) {
        if (sym == XK_space || sym == XK_Return || sym == XK_Escape)
            return false;                    /* let Super+Space close us */
    }

    switch (sym) {
    case XK_Escape:
        launcher_close();
        return true;
    case XK_Return:
        if (n_matches > 0)
            launch_selection();
        return true;
    case XK_BackSpace:
        if (query[0]) {                      /* delete the last char */
            query[strlen(query) - 1] = '\0';
            sel = 0;
            offset = 0;
            recompute_matches();
            launcher_paint();
        }
        return true;
    case XK_Up:
        if (n_matches) {                     /* previous, wrapping */
            sel = ((sel - 1) % n_matches + n_matches) % n_matches;
            recompute_matches();
            launcher_paint();
        }
        return true;
    case XK_Down:
        if (n_matches) {                     /* next, wrapping */
            sel = (sel + 1) % n_matches;
            recompute_matches();
            launcher_paint();
        }
        return true;
    case XK_Home:
        sel = 0;                             /* jump to the top */
        recompute_matches();
        launcher_paint();
        return true;
    case XK_End:
        sel = n_matches - 1;                 /* jump to the bottom */
        recompute_matches();
        launcher_paint();
        return true;
    default:
        break;
    }

    /* plain typing: append the character to the query */
    char buf[8];
    int len = XLookupString(e, buf, sizeof buf - 1, nullptr, nullptr);
    if (len == 1 && (unsigned char)buf[0] >= 32 && buf[0] != 127) {
        size_t ql = strlen(query);
        if (ql < sizeof query - 1) {          /* stay in the buffer */
            query[ql] = buf[0];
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

/*
 * launcher_button() — a click landed on the overlay (the overlay
 * window covers the whole screen, so every click while open arrives
 * here).  Left button: a row inside the dialog launches it; a click
 * anywhere else closes the launcher.
 */
void launcher_button(XButtonEvent *ev)
{
    if (!open)
        return;
    int x = ev->x, y = ev->y;
    int X, Y, W, bh;                            /* same rect as paint */
    launcher_dialog_rect(&X, &Y, &W, &bh);

    if (ev->button != 1)                      /* only the left button */
        return;

    if (x >= X && x <= X + W && y >= Y && y <= Y + bh) {
        /* inside the dialog: which visible row was clicked? */
        int row = (y - Y - HEAD_H) / ROW_H;
        if (row >= 0 && row < MAX_VISIBLE && offset + row < n_matches) {
            sel = offset + row;
            launch_selection();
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
 * letter tile whose background hue-rotates through the aurora
 * (golden-angle steps, so neighbors differ) — and the label: the app
 * name, or "Run: <query>" for the command row.  <index> feeds the hue
 * rotation.
 */
static void draw_row(Window w, int x, int y, int width, App *a, bool is_sel,
                     int index)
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
                                  pal_icon_fallback((unsigned)index),
                                  x + 14, ty, ts, ts, 10);
        galaxy_cairo_stroke_rounded(canvas.context,
                                    rc8(0x00, 0x00, 0x00, 0x30),
                                    x + 14, ty, ts, ts, 10, 1);
        galaxy_cairo_end(&canvas);
    }

    /* the icon tile: sized to the configured icon size (+ padding) */
    /* the tile content: themed icon when available, letter otherwise */
    Picture ipic = None;
    if (a && a->icon[0])
        ipic = icon_get(a->icon, icon_size());
    if (ipic) {
        /* composite the icon, scaled smoothly to the icon size */
        int isz = icon_size();
        XRenderComposite(dpy, PictOpOver, ipic, None, win_pic(w),
                         0, 0, 0, 0,
                         x + 14 + (ts - isz) / 2, ty + (ts - isz) / 2,
                         (unsigned)isz, (unsigned)isz);
    } else {
        char tile[8];                          /* the tile glyph */
        if (!a) {
            tile[0] = 0xc2;                     /* "»" UTF-8 */
            tile[1] = 0xbb;
            tile[2] = 0;
        } else {
            const char *p = a->name;           /* skip leading blanks */
            while (*p && *p == ' ')
                p++;
            tile[0] = (char)toupper((unsigned char)(*p ? *p : '?'));
            tile[1] = 0;
        }
        XftFont *tf = font_get(FONT_LAUNCH_BOLD);
        draw_text(w, tf, x + 14 + ts / 2 - text_width(tf, tile) / 2,
                  ty + ts / 2 + 5, tile, pal(PAL_BG));
    }

    /* the label: app name, or "Run: <query>" for the command row */
    const char *label;
    char runlabel[160];
    if (!a) {
        snprintf(runlabel, sizeof runlabel, "Run: %s", query);
        label = runlabel;
    } else {
        label = a->name;
    }

    XftFont *f = is_sel ? font_get(FONT_LAUNCH_BOLD) : font_get(FONT_LAUNCH);
    draw_text(w, f, x + 14 + ts + 16, y + ROW_H / 2 - 2, label,
              is_sel ? pal(PAL_ON_PRIMARY) : pal(PAL_TEXT_DIM));
}

/*
 * launcher_window() — the overlay window (the compositor blurs the
 * backdrop behind its dialog before painting it).
 */
Window launcher_window(void)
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
        draw_row(w, X + 12, rows_y + i * ROW_H, W - 24, matches[idx],
                 idx == sel, idx);
    }
    if (!n_matches) {                         /* empty result hint */
        draw_text(w, font_get(FONT_LAUNCH), X + 30, rows_y + ROW_H,
                  "No matching apps — press Esc", pal(PAL_TEXT_DIM));
    }

    /* footer hints */
    XftFont *ff = font_get(FONT_LAUNCH_TINY);
    draw_text(w, ff, X + 24, Y + bh - 14,
              "\xe2\x86\xb5 launch      esc close      \xe2\x86\x91\xe2\x86\x93 select",
              pal(PAL_TEXT_DIM));
    char count[32];
    snprintf(count, sizeof count, "%d apps", n_matches);
    draw_text(w, ff, X + W - 24 - text_width(ff, count), Y + bh - 14,
              count, rc8(0x6a, 0x74, 0xa0, 0xff));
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
    scan_dir("/usr/share/applications");
    const char *home = getenv("HOME");
    if (home) {                               /* user-local entries win */
        char path[1024];
        snprintf(path, sizeof path, "%s/.local/share/applications", home);
        scan_dir(path);
    }
    qsort(apps, (size_t)n_apps, sizeof apps[0], app_cmp);
    recompute_matches();

    XSetWindowAttributes attrs;
    attrs.override_redirect = True;            /* unmanaged overlay */
    attrs.event_mask = ExposureMask | ButtonPressMask;
    attrs.background_pixmap = None;      /* we paint every pixel ourselves */
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    if (g_composite && g_have_argb) {
        lwin = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, (unsigned)sh, 0,
                             32, InputOutput, g_argb_visual,
                             CWEventMask | CWBackPixmap | CWOverrideRedirect |
                             CWColormap | CWBorderPixel, &attrs);
    } else {
        lwin = XCreateWindow(dpy, root, 0, 0, (unsigned)sw, (unsigned)sh, 0,
                             CopyFromParent, InputOutput, CopyFromParent,
                             CWEventMask | CWBackPixmap | CWOverrideRedirect,
                             &attrs);
    }
}
