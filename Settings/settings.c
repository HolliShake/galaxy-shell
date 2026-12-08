/*
 * settings.c — the Settings GUI (Settings/): an in-shell configuration
 * window for everything galaxy.conf controls.
 *
 * Design, in one paragraph: a table of rows (s_rows below) describes
 * every managed key — its label, widget kind (toggle / stepper /
 * choice chips), bounds and, where needed, an on-change hook.
 * Drawing, hit-testing, click handling and persistence all walk that
 * one table, so adding a setting is a one-line change and nothing can
 * drift between what is shown, what is clickable and what is saved.
 *
 * Changes are applied the moment they are made: the value goes into
 * the live config store (config_set_value), cached readers re-read on
 * the bumped generation, and the row's hook repaints / re-derives
 * whatever it drives (wallpaper, theme, panel height, ...).  "Save"
 * persists the managed keys to the user's galaxy.conf (existing
 * unrelated content and comments are preserved verbatim); "Reset"
 * restores factory values for the managed keys only.
 *
 * Open with Super+S, the galaxyshell-settings .desktop entry (which
 * runs tools/galaxy-settings), or any launcher.  Esc closes.
 */
#include "galaxy/galaxy.h"
#include "galaxy/cairo_draw.h"
#include <ctype.h>

#define SET_WIDTH   720                /* dialog width                */
#define ROW_H        34                /* one setting row             */
#define HEAD_H       26                /* one section header          */
#define TOP_H        56                /* title strip                 */
#define BOTTOM_H     74                /* footer buttons + hint       */

/* ------------------------------------------------------------------ */
/* Row table                                                            */
/* ------------------------------------------------------------------ */

typedef enum { SET_TOGGLE, SET_STEPPER, SET_CHOICE } SetKind;

typedef struct {
    SetKind kind;
    const char *label;                /* left-side row label          */
    const char *key;                  /* "section.key" in the store   */
    /* toggle: */
    bool def_bool;
    /* stepper: */
    int def, lo, hi, step;
    const char *unit;                 /* optional, e.g. "ms"          */
    /* choice: label[i] shown, value[i] stored: */
    const char *const *labels;
    const char *const *values;
    int n_choices;
    /* fired after the value changed (repaint / re-derive): */
    void (*on_change)(void);
} SettingRow;

/* choice label/value tables */
static const char *const c_theme_labels[] = { "Dark", "Light" };
static const char *const c_theme_values[] = { "true", "false" };
static const char *const c_wp_labels[]    = { "Nebula", "Gradient", "Solid" };
static const char *const c_wp_values[]    = { "nebula", "gradient", "solid" };
static const char *const c_clock_labels[] = { "24 h", "12 h" };
static const char *const c_clock_values[] = { "%H:%M", "%l:%M %p" };

/* on-change hooks (defined below the table) */
static void hook_theme(void);
static void hook_wallpaper(void);
static void hook_panel(void);
static void hook_generic(void);

/*
 * s_rows — the single source of truth.  Order == display order; the
 * layout code also inserts the section headers between groups.
 */
static const SettingRow s_rows[] = {
    /* Appearance */
    { .kind = SET_CHOICE,  .label = "Theme",  .key = "theme.dark",
      .labels = c_theme_labels, .values = c_theme_values,
      .n_choices = 2, .on_change = hook_theme },
    { .kind = SET_STEPPER, .label = "Panel height", .key = "panel.height",
      .def = 36, .lo = 28, .hi = 56, .step = 4, .unit = "px",
      .on_change = hook_panel },
    { .kind = SET_TOGGLE,  .label = "Frosted blur", .key = "material.blur",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_STEPPER, .label = "Blur strength",
      .key = "material.blur_strength",
      .def = 12, .lo = 0, .hi = 16, .step = 1, .unit = "px",
      .on_change = hook_generic },
    { .kind = SET_STEPPER, .label = "Corner radius",
      .key = "material.corner_radius",
      .def = 16, .lo = 0, .hi = 24, .step = 1, .unit = "px",
      .on_change = hook_generic },

    /* Dock */
    { .kind = SET_STEPPER, .label = "Dock icon size", .key = "taskbar.icon_size",
      .def = 44, .lo = 35, .hi = 100, .step = 2, .unit = "px",
      .on_change = hook_generic },

    /* Wallpaper */
    { .kind = SET_CHOICE,  .label = "Backdrop", .key = "wallpaper.mode",
      .labels = c_wp_labels, .values = c_wp_values,
      .n_choices = 3, .on_change = hook_wallpaper },
    { .kind = SET_TOGGLE,  .label = "Aurora curtains", .key = "wallpaper.aurora",
      .def_bool = true, .on_change = hook_wallpaper },
    { .kind = SET_STEPPER, .label = "Twinkling stars", .key = "wallpaper.stars",
      .def = 170, .lo = 0, .hi = 400, .step = 10,
      .on_change = hook_wallpaper },
    { .kind = SET_TOGGLE,  .label = "Shooting stars", .key = "wallpaper.shooting",
      .def_bool = true, .on_change = hook_wallpaper },

    /* Animation */
    { .kind = SET_TOGGLE,  .label = "Animations", .key = "animation.enabled",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_STEPPER, .label = "Genie duration", .key = "animation.genie_ms",
      .def = 280, .lo = 120, .hi = 600, .step = 20, .unit = "ms",
      .on_change = hook_generic },
    { .kind = SET_STEPPER, .label = "Genie bands", .key = "animation.genie_bands",
      .def = 96, .lo = 32, .hi = 192, .step = 8,
      .on_change = hook_generic },

    /* Compositor */
    { .kind = SET_STEPPER, .label = "FPS cap (0 = auto)",
      .key = "compositor.fps_cap",
      .def = 0, .lo = 0, .hi = 120, .step = 5, .unit = "fps",
      .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Window shadows", .key = "compositor.shadows",
      .def_bool = true, .on_change = hook_generic },

    /* Panel applets */
    { .kind = SET_TOGGLE,  .label = "System monitor", .key = "applets.sysmon",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Volume applet", .key = "applets.audio",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Battery applet", .key = "applets.battery",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_STEPPER, .label = "Volume step", .key = "audio.step",
      .def = 5, .lo = 1, .hi = 20, .step = 1, .unit = "%",
      .on_change = hook_generic },

    /* Clock */
    { .kind = SET_CHOICE,  .label = "Time format", .key = "clock.time_format",
      .labels = c_clock_labels, .values = c_clock_values,
      .n_choices = 2, .on_change = hook_generic },
};

/* Section headers: title + the row index the group starts at. */
typedef struct { const char *title; int first_row; } SectionHead;
static const SectionHead s_heads[] = {
    { "Appearance", 0 },
    { "Dock", 5 },
    { "Wallpaper", 6 },
    { "Animation", 10 },
    { "Compositor", 13 },
    { "Panel applets", 15 },
    { "Clock", 20 },
};
enum { N_HEADS = (int)(sizeof s_heads / sizeof s_heads[0]) };
enum { N_ROWS = (int)(sizeof s_rows / sizeof s_rows[0]) };

/* ------------------------------------------------------------------ */
/* State                                                                */
/* ------------------------------------------------------------------ */

static Window set_win = None;
static bool   set_open = false;
static int    set_w, set_h;             /* current dialog size        */
static int    s_row_y[N_ROWS];          /* y of each row top          */
static int    s_row_h_used;             /* row height in use          */
static int    s_head_y[N_HEADS];

/* footer hit zones, recomputed on every paint */
static int s_btn_save_x, s_btn_save_w, s_btn_reset_x, s_btn_reset_w;
static int s_btn_y, s_btn_h;
#define BTN_H 30

/* per-row control zones (the clickable right side of a row) */
static int s_ctl_x[N_ROWS], s_ctl_w[N_ROWS];

/* ------------------------------------------------------------------ */
/* Value access (all through the live config store)                     */
/* ------------------------------------------------------------------ */

static bool row_get_bool(const SettingRow *r)
{
    return cfg_bool(r->key, r->def_bool);
}

static int row_get_int(const SettingRow *r)
{
    return cfg_int(r->key, r->def, r->lo, r->hi);
}

static int row_get_choice(const SettingRow *r)
{
    const char *v = cfg_str(r->key, r->values[0]);
    for (int i = 0; i < r->n_choices; i++)
        if (strcmp(v, r->values[i]) == 0)
            return i;
    return 0;
}

static void row_store(const SettingRow *r, const char *val)
{
    config_set_value(r->key, val);
    if (r->on_change)
        r->on_change();
}

/* ------------------------------------------------------------------ */
/* on-change hooks                                                      */
/* ------------------------------------------------------------------ */

/*
 * repaint_shell_surfaces() — every visible shell surface redraws with
 * the current config.  Used by hooks that need no special path.
 */
static void repaint_shell_surfaces(void)
{
    panel_update();
    taskbar_update();
    if (launcher_is_open())
        launcher_paint();
    for (Client *c = g_clients; c; c = c->next)
        if (!c->hidden && !c->minimized)
            frame_draw(c);
}

static void hook_generic(void)
{
    cfg_touch();                        /* cached readers re-read */
    repaint_shell_surfaces();
}

static void hook_theme(void)
{
    theme_reapply();                    /* palette + fonts, live */
    repaint_shell_surfaces();
    if (set_open)
        settings_paint();
}

static void hook_wallpaper(void)
{
    wallpaper_reapply();                /* regenerate the backdrop */
    repaint_shell_surfaces();
}

static void hook_panel(void)
{
    panel_resize();                     /* resize the strip + repaint */
    wm_arrange();                       /* work area moved under it */
    repaint_shell_surfaces();
}

/* ------------------------------------------------------------------ */
/* Geometry                                                             */
/* ------------------------------------------------------------------ */

/*
 * compute_layout() — derive the dialog height and the row height from
 * the screen: rows shrink first, then the dialog is clamped so it
 * always fits between the panel and the dock.
 */
static void compute_layout(void)
{
    int rows_per_col = (N_ROWS + N_HEADS) / 2 + 2;
    s_row_h_used = ROW_H;
    set_h = TOP_H + rows_per_col * (ROW_H + HEAD_H / 2) + BOTTOM_H;
    if (set_h > sh - panel_height() - 60) {          /* short screens */
        s_row_h_used = 28;
        set_h = TOP_H + rows_per_col * (s_row_h_used + 13) + BOTTOM_H;
        if (set_h > sh - panel_height() - 60)
            set_h = sh - panel_height() - 60;        /* hard floor */
    }
    set_w = SET_WIDTH;
    if (set_w > sw - 40)
        set_w = sw - 40;
}

/* ------------------------------------------------------------------ */
/* Persistence                                                          */
/* ------------------------------------------------------------------ */

/*
 * user_conf_path() — the XDG user config path into <buf>.
 */
static void user_conf_path(char *buf, size_t cap)
{
    const char *home = getenv("XDG_CONFIG_HOME");
    if (home && home[0] == '/')
        snprintf(buf, cap, "%s/galaxyshell/galaxy.conf", home);
    else {
        const char *h = getenv("HOME");
        if (!h) h = "/";
        snprintf(buf, cap, "%s/.config/galaxyshell/galaxy.conf", h);
    }
}

/*
 * settings_save() — write the managed keys to the user's galaxy.conf.
 *
 * The existing file is preserved line for line: every managed key
 * finds its "key =" line (in the right section) and has its value
 * replaced; keys whose section does not exist yet get the section
 * appended at the end, and a missing file starts a fresh one with a
 * small header.  Written to <path>.tmp and renamed into place so a
 * crash mid-write can never destroy the previous config.
 */
bool settings_save(void)
{
    char path[1152];
    user_conf_path(path, sizeof path);

    /* read the existing file (missing is fine: empty list) */
    enum { MAX_LINES = 512 };
    char *lines[MAX_LINES];
    int n_lines = 0;
    FILE *in = fopen(path, "r");
    if (in) {
        char buf[512];
        while (n_lines < MAX_LINES && fgets(buf, sizeof buf, in)) {
            lines[n_lines] = xstrdup(buf);
            n_lines++;
        }
        fclose(in);
    }

    for (int k = 0; k < N_ROWS; k++) {
        const SettingRow *r = &s_rows[k];
        char keypart[48];
        const char *dot = strrchr(r->key, '.');
        snprintf(keypart, sizeof keypart, "%s",
                 dot ? dot + 1 : r->key);

        /* the section prefix of the key, e.g. "material" */
        char sect[48];
        snprintf(sect, sizeof sect, "%.*s",
                 dot ? (int)(dot - r->key) : 0, r->key);

        char val[64];
        if (r->kind == SET_TOGGLE)
            snprintf(val, sizeof val, "%s", row_get_bool(r) ? "true" : "false");
        else if (r->kind == SET_STEPPER)
            snprintf(val, sizeof val, "%d", row_get_int(r));
        else
            snprintf(val, sizeof val, "%s", r->values[row_get_choice(r)]);

        /* pass 1: find and replace an existing "key = ..." line,
         * tracking the running section like the INI parser does */
        char running[48] = "";
        bool found = false;
        for (int i = 0; i < n_lines; i++) {
            char *p = lines[i];
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '[') {                       /* section header */
                char *end = strchr(p, ']');
                if (end) {
                    *end = '\0';
                    snprintf(running, sizeof running, "%s", p + 1);
                    *end = ']';
                }
                continue;
            }
            if (*p == '#' || *p == ';' || *p == '\n' || *p == '\0')
                continue;                          /* comment / blank */
            char *eq = strchr(p, '=');
            if (!eq)
                continue;
            *eq = '\0';                            /* split key/value  */
            char *kend = p + strlen(p) - 1;        /* rstrip the key */
            while (kend >= p && (*kend == ' ' || *kend == '\t'))
                *kend-- = '\0';
            char flat[96];
            snprintf(flat, sizeof flat, "%s.%s", running, p);
            *eq = '=';                             /* restore         */
            if (strcmp(flat, r->key) == 0) {
                char fresh[192];
                snprintf(fresh, sizeof fresh, "%s = %s\n", keypart, val);
                free(lines[i]);
                lines[i] = xstrdup(fresh);
                found = true;
                break;
            }
        }
        if (found)
            continue;

        /* pass 2: not present — insert after the last line of the
         * section (or append a new section at the end) */
        int insert_at = -1;
        char cur[48] = "";
        bool sect_seen = false;
        for (int i = 0; i < n_lines; i++) {
            char *p = lines[i];
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '[') {
                char *end = strchr(p, ']');
                if (end) {
                    *end = '\0';
                    snprintf(cur, sizeof cur, "%s", p + 1);
                    *end = ']';
                }
            } else if (strcmp(cur, sect) == 0 && *p != '\n' &&
                       *p != '#' && *p != ';' && *p != '\0') {
                insert_at = i + 1;                 /* last nonblank of section */
                sect_seen = true;
            }
        }
        char fresh[192];
        snprintf(fresh, sizeof fresh, "%s = %s\n", keypart, val);
        if (n_lines + 3 >= MAX_LINES)
            continue;                              /* out of room: skip */
        if (sect_seen && insert_at >= 0) {         /* slide in-place */
            for (int i = n_lines; i > insert_at; i--)
                lines[i] = lines[i - 1];
            lines[insert_at] = xstrdup(fresh);
            n_lines++;
        } else {                                   /* new section at end */
            lines[n_lines++] = xstrdup("\n");
            char head[64];
            snprintf(head, sizeof head, "[%s]\n", sect);
            lines[n_lines++] = xstrdup(head);
            lines[n_lines++] = xstrdup(fresh);
        }
    }

    /* write .tmp then rename — atomic on POSIX */
    char tmp[1160];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *out = fopen(tmp, "w");
    if (!out) {
        for (int i = 0; i < n_lines; i++)
            free(lines[i]);
        return false;
    }
    if (n_lines == 0)
        fputs("# GalaxyShell user configuration — written by Settings\n", out);
    for (int i = 0; i < n_lines; i++)
        fputs(lines[i], out);
    fclose(out);
    for (int i = 0; i < n_lines; i++)
        free(lines[i]);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return false;
    }
    return true;
}

/*
 * settings_reset() — restore factory values for every managed key.
 */
void settings_reset(void)
{
    for (int i = 0; i < N_ROWS; i++) {
        const SettingRow *r = &s_rows[i];
        char val[64];
        if (r->kind == SET_TOGGLE)
            snprintf(val, sizeof val, "%s", r->def_bool ? "true" : "false");
        else if (r->kind == SET_STEPPER)
            snprintf(val, sizeof val, "%d", r->def);
        else
            snprintf(val, sizeof val, "%s", r->values[0]);
        config_set_value(r->key, val);
        if (r->on_change)
            r->on_change();
    }
    osd_message("Settings", "defaults restored");
}

/* ------------------------------------------------------------------ */
/* Drawing                                                              */
/* ------------------------------------------------------------------ */

/*
 * draw_toggle() — a 44x20 switch at (x, y): filled aqua with the knob
 * right when on; outlined with the knob left when off.
 */
static void draw_toggle(Window w, int x, int y, bool on)
{
    int kw = 18;                                   /* the knob */
    GalaxyCairo canvas;
    if (!galaxy_cairo_begin(&canvas, w))
        return;
    if (on) {
        galaxy_cairo_fill_rounded(canvas.context, pal(PAL_AQUA),
                                  x, y, 44, 20, 10);
        galaxy_cairo_fill_rounded(canvas.context, pal(PAL_BG),
                                  x + 44 - kw - 2, y + 2, kw, 16, 8);
    } else {
        galaxy_cairo_stroke_rounded(canvas.context,
                                    pal_alpha(PAL_FRAME, 0xc0),
                                    x, y, 44, 20, 10, 1);
        galaxy_cairo_fill_rounded(canvas.context, pal(PAL_TEXT_DIM),
                                  x + 2, y + 2, kw, 16, 8);
    }
    galaxy_cairo_end(&canvas);
}

/*
 * draw_stepper() — "[-] value unit [+]" ending at <right>.
 */
static void draw_stepper(Window w, const SettingRow *r, int right, int y)
{
    XftFont *f = font_get(FONT_PANEL);
    char val[48];
    if (r->unit && *r->unit)
        snprintf(val, sizeof val, "%d %s", row_get_int(r), r->unit);
    else
        snprintf(val, sizeof val, "%d", row_get_int(r));
    int vw = text_width(f, val);

    int bw = 26, gap = 6;                          /* chip width */
    int plus_x = right - bw;
    int val_x = plus_x - gap - vw;
    int minus_x = val_x - gap - bw;

    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, w)) {
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal(PAL_PRIMARY_CONTAINER),
                                  minus_x, y, bw, BTN_H - 4, 8);
        galaxy_cairo_stroke_rounded(canvas.context,
                                    pal_alpha(PAL_FRAME, 0x90),
                                    minus_x, y, bw, BTN_H - 4, 8, 1);
        galaxy_cairo_fill_rounded(canvas.context,
                                  pal(PAL_PRIMARY_CONTAINER),
                                  plus_x, y, bw, BTN_H - 4, 8);
        galaxy_cairo_stroke_rounded(canvas.context,
                                    pal_alpha(PAL_FRAME, 0x90),
                                    plus_x, y, bw, BTN_H - 4, 8, 1);
        galaxy_cairo_end(&canvas);
    }
    draw_text(w, f, minus_x + bw / 2 - text_width(f, "-") / 2,
              y + 15, "-", pal(PAL_ON_PRIMARY));
    draw_text(w, f, val_x, y + 15, val, pal(PAL_TEXT));
    draw_text(w, f, plus_x + bw / 2 - text_width(f, "+") / 2,
              y + 15, "+", pal(PAL_ON_PRIMARY));
}

/*
 * draw_choice() — one filled/outlined chip per option, ending at
 * <right>; returns the zone's left edge.
 */
static int draw_choice(Window w, const SettingRow *r, int right, int y)
{
    XftFont *f = font_get(FONT_PANEL_BOLD);
    int gap = 6, x = right;
    int n = r->n_choices > 8 ? 8 : r->n_choices;
    int cw[8];
    int xpos[8];
    GalaxyCairo canvas;
    bool drawing = galaxy_cairo_begin(&canvas, w);
    for (int i = n - 1; i >= 0; i--) {             /* right to left */
        cw[i] = 14 + text_width(f, r->labels[i]);
        x -= cw[i];
        xpos[i] = x;
        if (drawing) {
            if (row_get_choice(r) == i) {
                galaxy_cairo_fill_rounded(canvas.context, pal(PAL_AQUA),
                                          x, y, cw[i], BTN_H - 4, 10);
            } else {
                galaxy_cairo_stroke_rounded(
                    canvas.context, pal_alpha(PAL_FRAME, 0x90),
                    x, y, cw[i], BTN_H - 4, 10, 1);
            }
        }
        x -= gap;
    }
    if (drawing)
        galaxy_cairo_end(&canvas);
    for (int i = 0; i < n; i++) {
        if (row_get_choice(r) == i) {
            draw_text(w, f, xpos[i] + 7, y + 15,
                      r->labels[i], pal(PAL_BG));
        } else {
            draw_text(w, f, xpos[i] + 7, y + 15,
                      r->labels[i], pal(PAL_TEXT_DIM));
        }
    }
    return x + gap;                                /* left edge */
}

/*
 * settings_paint() — full repaint: glass card, two columns of rows
 * with their section headers, footer buttons and the hint line.
 */
void settings_paint(void)
{
    if (!set_open || !set_win)
        return;
    Window w = set_win;

    win_fill(w, rc8(0, 0, 0, 0), 0, 0, set_w, set_h);
    if (g_composite && g_have_argb)
        win_rounded(w, pal_alpha(PAL_FRAME_BG, 0xf2), pal_alpha(PAL_PRIMARY, 0xb4),
                    0, 0, set_w, set_h, 16);
    else
        win_fill(w, pal(PAL_FRAME_BG), 0, 0, set_w, set_h);

    XftFont *ft = font_get(FONT_LAUNCH_QUERY);     /* the title strip */
    draw_text(w, ft, 24, 36, "Settings", pal(PAL_TEXT));
    XftFont *fhint = font_get(FONT_LAUNCH_TINY);
    draw_text(w, fhint, 24 + text_width(ft, "Settings") + 12, 36,
              "· changes apply live", pal(PAL_TEXT_DIM));

    /* two columns of rows, split at a group boundary near the middle */
    int col_w = set_w / 2;
    int split = N_ROWS / 2;                        /* rows in column 1 */
    /* nudge the split to the closest group start so headers stay whole */
    for (int h = 0; h < N_HEADS; h++)
        if (s_heads[h].first_row <= split)
            split = s_heads[h].first_row;
    if (split < 4)
        split = 4;

    int row_i = 0, head_i = 0;
    for (int pass = 0; pass < 2; pass++) {
        int x = 24 + pass * col_w;
        int limit = pass == 0 ? split : N_ROWS;
        int y = TOP_H;
        while (row_i < limit || (pass == 1 && row_i < N_ROWS)) {
            /* header due? */
            if (head_i < N_HEADS && s_heads[head_i].first_row == row_i) {
                s_head_y[head_i] = y;
                draw_text(w, font_get(FONT_PANEL_BOLD), x, y + 16,
                          s_heads[head_i].title, pal(PAL_PRIMARY));
                win_fill(w, pal_alpha(PAL_FRAME, 0x80), x, y + 22,
                         col_w - 44, 1);
                y += HEAD_H;
                head_i++;
                continue;
            }
            if (row_i >= N_ROWS)
                break;
            const SettingRow *r = &s_rows[row_i];
            s_row_y[row_i] = y;
            int cy = y + (s_row_h_used - (BTN_H - 4)) / 2;

            XftFont *fl = font_get(FONT_PANEL);    /* label left */
            draw_text(w, fl, x, y + s_row_h_used / 2 + 4, r->label,
                      pal(PAL_TEXT));

            int right = x + col_w - 44;            /* control right edge */
            if (r->kind == SET_TOGGLE) {
                draw_toggle(w, right - 44, y + s_row_h_used / 2 - 10,
                            row_get_bool(r));
                s_ctl_x[row_i] = right - 48;
                s_ctl_w[row_i] = 48;
            } else if (r->kind == SET_STEPPER) {
                draw_stepper(w, r, right, cy);
                s_ctl_x[row_i] = right - 130;
                s_ctl_w[row_i] = 130;
            } else {
                int left = draw_choice(w, r, right, cy);
                s_ctl_x[row_i] = left - 6;
                s_ctl_w[row_i] = right - left + 6;
            }
            y += s_row_h_used;
            row_i++;
        }
        if (pass == 0) {
            /* column 2 starts at a header: fast-forward headers whose
             * rows were consumed by column 1 */
            while (head_i < N_HEADS && s_heads[head_i].first_row < row_i)
                head_i++;
        }
    }

    /* footer: Save + Reset to defaults + hint */
    s_btn_y = set_h - BOTTOM_H + 20;
    s_btn_h = BTN_H;
    XftFont *fb = font_get(FONT_PANEL_BOLD);
    s_btn_reset_w = 30 + text_width(fb, "Reset to defaults");
    s_btn_reset_x = set_w - 24 - s_btn_reset_w;
    s_btn_save_w = 30 + text_width(fb, "Save");
    s_btn_save_x = s_btn_reset_x - 14 - s_btn_save_w;

    GalaxyCairo canvas;
    if (galaxy_cairo_begin(&canvas, w)) {
        galaxy_cairo_fill_rounded(canvas.context, pal(PAL_PRIMARY),
                                  s_btn_save_x, s_btn_y,
                                  s_btn_save_w, s_btn_h, 10);
        galaxy_cairo_stroke_rounded(
            canvas.context, pal_alpha(PAL_FRAME, 0xc0),
            s_btn_reset_x, s_btn_y, s_btn_reset_w, s_btn_h, 10, 1);
        galaxy_cairo_end(&canvas);
    }
    draw_text(w, fb, s_btn_save_x + 15, s_btn_y + 21, "Save", pal(PAL_BG));
    draw_text(w, fb, s_btn_reset_x + 15, s_btn_y + 21,
              "Reset to defaults", pal(PAL_TEXT));

    draw_text(w, font_get(FONT_LAUNCH_TINY), 24, s_btn_y + 21,
              "writes ~/.config/galaxyshell/galaxy.conf · Esc closes",
              pal(PAL_TEXT_DIM));
}

/* ------------------------------------------------------------------ */
/* Open / close / input                                                 */
/* ------------------------------------------------------------------ */

void settings_toggle(void)
{
    if (set_open) {
        set_open = false;
        XUnmapWindow(dpy, set_win);
        return;
    }
    compute_layout();
    if (!set_win) {
        XSetWindowAttributes attrs;
        attrs.override_redirect = True;
        attrs.event_mask = ExposureMask | ButtonPressMask;
        attrs.background_pixmap = None;
        attrs.colormap = g_argb_cmap;
        attrs.border_pixel = 0;
        if (g_composite && g_have_argb)
            set_win = XCreateWindow(dpy, root, (sw - set_w) / 2,
                                    panel_height() + 40, (unsigned)set_w,
                                    (unsigned)set_h, 0, 32, InputOutput,
                                    g_argb_visual,
                                    CWEventMask | CWBackPixmap |
                                    CWOverrideRedirect | CWColormap |
                                    CWBorderPixel, &attrs);
        else
            set_win = XCreateWindow(dpy, root, (sw - set_w) / 2,
                                    panel_height() + 40, (unsigned)set_w,
                                    (unsigned)set_h, 0, CopyFromParent,
                                    InputOutput, CopyFromParent,
                                    CWEventMask | CWBackPixmap |
                                    CWOverrideRedirect, &attrs);
    } else {
        XMoveResizeWindow(dpy, set_win, (sw - set_w) / 2,
                          panel_height() + 40, (unsigned)set_w,
                          (unsigned)set_h);
        galaxy_cairo_resize(set_win, set_w, set_h);
    }
    set_open = true;
    settings_paint();
    XMapWindow(dpy, set_win);
    XRaiseWindow(dpy, set_win);
}

bool settings_is_open(void)          { return set_open; }
bool settings_is_window(Window w)    { return set_open && w == set_win; }

/*
 * settings_button() — one click: footer buttons first, then the row
 * whose y band contains it.  Toggles flip anywhere in the row;
 * steppers take the click's side of the value zone; choices cycle.
 */
void settings_button(XButtonEvent *ev)
{
    if (!set_open || ev->window != set_win || ev->button != 1)
        return;
    int x = ev->x, y = ev->y;

    if (y >= s_btn_y && y <= s_btn_y + s_btn_h) {  /* footer first */
        if (x >= s_btn_save_x && x <= s_btn_save_x + s_btn_save_w) {
            if (settings_save())
                osd_message("Settings", "saved to galaxy.conf");
            else
                osd_message("Settings", "could not write galaxy.conf");
            return;
        }
        if (x >= s_btn_reset_x && x <= s_btn_reset_x + s_btn_reset_w) {
            settings_reset();
            settings_paint();
            return;
        }
        return;
    }

    for (int i = 0; i < N_ROWS; i++) {             /* the rows */
        if (y < s_row_y[i] || y >= s_row_y[i] + s_row_h_used)
            continue;
        const SettingRow *r = &s_rows[i];
        if (r->kind == SET_TOGGLE) {
            row_store(r, row_get_bool(r) ? "false" : "true");
        } else if (r->kind == SET_STEPPER) {
            /* [-] .. value .. [+]: left third = minus, right = plus */
            int left = s_ctl_x[i], width = s_ctl_w[i];
            if (width < 30)
                width = 30;
            int val = row_get_int(r);
            if (x < left + width / 3)
                val -= r->step;
            else
                val += r->step;
            if (val < r->lo) val = r->lo;
            if (val > r->hi) val = r->hi;
            char buf[32];
            snprintf(buf, sizeof buf, "%d", val);
            row_store(r, buf);
        } else {                                   /* SET_CHOICE */
            int pick = row_get_choice(r);
            pick = (pick + 1) % r->n_choices;      /* any click cycles */
            row_store(r, r->values[pick]);
        }
        settings_paint();
        return;
    }
}

/*
 * settings_key() — Esc closes; every other keypress is swallowed so
 * no WM shortcut fires while the dialog is open.  Returns true when
 * the event was consumed.
 */
bool settings_key(XKeyEvent *e)
{
    if (!set_open)
        return false;
    if (e->type == KeyPress &&
            e->keycode == XKeysymToKeycode(dpy, XK_Escape)) {
        settings_toggle();
        return true;
    }
    return e->type == KeyPress;      /* swallow plain keys while open */
}
