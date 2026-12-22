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
 * Changes are applied the moment they are made AND persisted the
 * moment they are made: the value goes into the live config store
 * (config_set_value), cached readers re-read on the bumped
 * generation, the row's hook repaints / re-derives whatever it drives
 * (wallpaper, theme, panel height, ...), and settings_save()
 * immediately writes the managed keys to the user's galaxy.conf
 * (existing unrelated content and comments are preserved verbatim) —
 * so a style picked in the dialog survives any logout.  "Save" is an
 * explicit confirmation of the same write; "Reset" restores factory
 * values for the managed keys only (and persists those too).
 *
 * Open with Super+S, the galaxyshell-settings .desktop entry (which
 * runs Tools/galaxy-settings), or any launcher.  Esc closes.
 */
#include "galaxy/galaxy.h"
#include "galaxy/components.h"
#include "galaxy/cairo_draw.h"
#include "galaxy/wayland_internal.h"
#include <errno.h>
#include <sys/stat.h>
#include <ctype.h>
#include <limits.h>

#define SET_WIDTH   720                /* dialog width                */
#define ROW_H        34                /* one setting row             */
#define HEAD_H       26                /* one section header          */
#define TOP_H        56                /* title strip                 */
#define BOTTOM_H     74                /* footer buttons + hint       */
#define LABEL_GUTTER 120               /* min px a row label keeps    */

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
static const char *const c_wp_labels[]    = {
    "Tech", "Nebula", "Gradient", "Solid"
};
static const char *const c_wp_values[]    = {
    "tech", "nebula", "gradient", "solid"
};
static const char *const c_clock_labels[] = { "24 h", "12 h" };
static const char *const c_clock_values[] = { "%H:%M", "%l:%M %p" };
static const char *const c_st_labels[]   = { "Modules", "Powerline" };
static const char *const c_st_values[]   = { "module", "powerline" };
static const char *const c_title_labels[] = { "Top", "Left" };
static const char *const c_title_values[] = { "top", "left" };
static const char *const c_mode_labels[] = { "Dark", "Light" };
static const char *const c_mode_values[] = { "dark", "light" };

/* on-change hooks (defined below the table) */
static void hook_wallpaper(void);
static void hook_panel(void);
static void hook_generic(void);
static void hook_titlebar(void);
static void hook_tiling(void);
static void hook_panel_style(void);
static void hook_theme_mode(void);

/*
 * s_rows — the single source of truth.  Order == display order; the
 * layout code also inserts the section headers between groups.
 */
static const SettingRow s_rows[] = {
    /* Appearance */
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
    { .kind = SET_CHOICE,  .label = "Window titlebar",
      .key = "windows.titlebar_position",
      .labels = c_title_labels, .values = c_title_values,
      .n_choices = 2, .on_change = hook_titlebar },


    { .kind = SET_CHOICE,  .label = "Mode",
      .key = "theme.mode",
      .labels = c_mode_labels, .values = c_mode_values,
      .n_choices = 2, .on_change = hook_theme_mode },

    /* Dock */
    { .kind = SET_STEPPER, .label = "Dock icon size", .key = "taskbar.icon_size",
      .def = 44, .lo = 35, .hi = 100, .step = 2, .unit = "px",
      .on_change = hook_generic },

    /* Tiling */
    { .kind = SET_STEPPER, .label = "Inner gaps", .key = "tiling.inner_gap",
      .def = DEFAULT_CONFIG_TILING_INNER_GAP, .lo = 0, .hi = 40, .step = 2,
      .unit = "px", .on_change = hook_tiling },
    { .kind = SET_STEPPER, .label = "Outer gaps", .key = "tiling.outer_gap",
      .def = DEFAULT_CONFIG_TILING_OUTER_GAP, .lo = 0, .hi = 40, .step = 2,
      .unit = "px", .on_change = hook_tiling },

    /* Wallpaper */
    { .kind = SET_CHOICE,  .label = "Backdrop", .key = "wallpaper.mode",
      .labels = c_wp_labels, .values = c_wp_values,
      .n_choices = 4, .on_change = hook_wallpaper },
    { .kind = SET_TOGGLE,  .label = "Aurora curtains", .key = "wallpaper.aurora",
      .def_bool = true, .on_change = hook_wallpaper },
    { .kind = SET_STEPPER, .label = "Stars", .key = "wallpaper.stars",
      .def = 170, .lo = 0, .hi = 400, .step = 10,
      .on_change = hook_wallpaper },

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

    /* Notifications */
    { .kind = SET_TOGGLE,  .label = "Do not disturb",
      .key = "notifications.dnd",
      .def_bool = false, .on_change = hook_generic },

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
    { .kind = SET_STEPPER, .label = "Brightness step",
      .key = "brightness.step",
      .def = 5, .lo = 1, .hi = 20, .step = 1, .unit = "%",
      .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Network applet", .key = "applets.network",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Bluetooth applet",
      .key = "applets.bluetooth",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Media controls (MPRIS)",
      .key = "applets.mpris",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Brightness applet",
      .key = "applets.brightness",
      .def_bool = true, .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Display applet",
      .key = "applets.displays",
      .def_bool = true, .on_change = hook_generic },

    /* Displays */
    { .kind = SET_STEPPER, .label = "UI scale (%)",
      .key = "display.scale",
      .def = 100, .lo = 100, .hi = 300, .step = 25, .unit = "%",
      .on_change = hook_generic },

    /* Clock */
    { .kind = SET_CHOICE,  .label = "Time format", .key = "clock.time_format",
      .labels = c_clock_labels, .values = c_clock_values,
      .n_choices = 2, .on_change = hook_generic },

    /* Idle & power — the OSD lock module polls session.lock_minutes and
     * session.blank_minutes every second, so the generic cfg_touch hook
     * is enough; 0 on the steppers means "off".  session.confirm is read
     * by the panel session menu on every click (Panel/session_menu.c). */
    { .kind = SET_STEPPER, .label = "Lock after idle",
      .key = "session.lock_minutes",
      .def = DEFAULT_CONFIG_SESSION_LOCK_MINUTES, .lo = 0, .hi = 240,
      .step = 5, .unit = " min", .on_change = hook_generic },
    { .kind = SET_STEPPER, .label = "Blank after idle",
      .key = "session.blank_minutes",
      .def = DEFAULT_CONFIG_SESSION_BLANK_MINUTES, .lo = 0, .hi = 240,
      .step = 5, .unit = " min", .on_change = hook_generic },
    { .kind = SET_TOGGLE,  .label = "Confirm session actions",
      .key = "session.confirm",
      .def_bool = true, .on_change = hook_generic },

    /* Panel — kept LAST: appending here shifts no earlier row, so
     * pixel-coordinate tests elsewhere keep their geometry.  The
     * workspace indicator is always pills (the left-segment powerline
     * option was removed); the only style row left is the right
     * segment's Status style. */
    { .kind = SET_CHOICE,  .label = "Status style",
      .key = "panel.status_style",
      .labels = c_st_labels, .values = c_st_values,
      .n_choices = 2, .on_change = hook_panel_style },
};

/* Section headers: title + the row index the group starts at. */
typedef struct { const char *title; int first_row; } SectionHead;
/* REGRESSION FIX (indices drifted one row late): the "Status style"
 * row was appended for the powerline round and these indices were
 * carried over from a table that had since lost a row before
 * "Animation" — every header from Animation on painted one row below
 * its group, "Workspace style" sat unlabelled inside "Idle & power"
 * and the "Panel" section header landed between the two style rows.
 * The indices below match the ACTUAL s_rows order.
 */
static const SectionHead s_heads[] = {
    { "Appearance", 0 },
    { "Dock", 6 },
    { "Tiling", 7 },
    { "Wallpaper", 9 },
    { "Animation", 12 },
    { "Compositor", 15 },
    { "Notifications", 17 },
    { "Panel applets", 18 },
    { "Displays", 28 },
    { "Clock", 29 },
    { "Idle & power", 30 },
    { "Panel", 33 },
};
enum { N_HEADS = (int)(sizeof s_heads / sizeof s_heads[0]) };
enum { N_ROWS = (int)(sizeof s_rows / sizeof s_rows[0]) };

/*
 * row_stacks() — whether this row's choice chips get a second line.
 *
 * REGRESSION FIX (the Backdrop row could never be changed): a choice
 * group wider than the label gutter is simply DROPPED by the paint
 * guard — the four "Tech/Nebula/Gradient/Solid" chips do not fit
 * beside any label in a half-width column, so the row rendered its
 * label and nothing else: no chips on screen, nothing clickable, the
 * wallpaper stuck on Tech forever.  Such rows now stack: the label
 * keeps its line, the chips get the line below (left-anchored), and
 * the row grows to two lines.  Measured by the component itself so
 * the paint-time decision and the layout math cannot drift apart.
 */
static bool row_stacks(const SettingRow *r)
{
    if (r->kind != SET_CHOICE)
        return false;
    int width = galaxy_choice_group_measure(r->labels,
                                           (size_t)r->n_choices);
    if (width < 0)
        return true;             /* unmeasurable: assume the worst case */
    int beside = SET_WIDTH / 2 - 44 - LABEL_GUTTER;   /* control zone */
    return width > beside;
}

/* ------------------------------------------------------------------ */
/* State                                                                */
/* ------------------------------------------------------------------ */

static Window set_win = None;
static bool   set_open = false;
static int    set_w, set_h;             /* current dialog size        */
static int    s_row_y[N_ROWS];          /* y of each row top          */
static int    s_row_h_used;             /* row height in use          */
static int    s_row_lines[N_ROWS];      /* 1 normally; 2 when stacked */
static int    s_head_h_used;            /* section header height       */
static int    s_head_y[N_HEADS];

#define BTN_H 30

/* Component geometry is refreshed with every paint for matching hit tests. */
static GalaxyToggle s_toggles[N_ROWS];
static GalaxyStepper s_steppers[N_ROWS];
static GalaxyChoiceGroup s_choices[N_ROWS];
static GalaxyButton s_btn_save, s_btn_reset;

static int settings_split(void)
{
    int best_split = 0;
    int best_height = INT_MAX;
    for (int h = 1; h < N_HEADS; h++) {
        int split = s_heads[h].first_row;
        int left_stacked = 0, right_stacked = 0;
        for (int i = 0; i < N_ROWS; i++)
            if (row_stacks(&s_rows[i])) {
                if (i < split)
                    left_stacked++;
                else
                    right_stacked++;
            }
        int left_height = split * ROW_H + left_stacked * ROW_H + h * HEAD_H;
        int right_height = (N_ROWS - split) * ROW_H +
                           right_stacked * ROW_H +
                           (N_HEADS - h) * HEAD_H;
        int height = left_height > right_height ? left_height : right_height;
        if (height < best_height) {
            best_height = height;
            best_split = split;
        }
    }
    return best_split;
}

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

/* Status style: the status group's WIDTHS change with the style (a
 * powerline segment is a different shape than a module chip), so the
 * whole bar must re-measure and re-pack (panel_update), not just
 * repaint. */
static void hook_panel_style(void)
{
    panel_update();                     /* relayout + redraw        */
}

static void hook_titlebar(void)
{
    cfg_touch();
    frame_reconfigure_all();
}

static void hook_tiling(void)
{
    cfg_touch();
    wm_arrange();
    repaint_shell_surfaces();
}

static void hook_wallpaper(void)
{
    wallpaper_reapply();                /* regenerate the backdrop */
    repaint_shell_surfaces();
}

/*
 * hook_theme_mode() — the Dark/Light choice row.  The palette itself
 * re-reads [theme] mode on the next per-second theme_palette_refresh
 * tick; the hook repulls it NOW (no waiting a second to flip), then
 * regenerates the wallpaper (the tech/nebula backdrops are mode-tinted
 * too) and repaints every shell surface.
 */
static void hook_theme_mode(void)
{
    cfg_touch();                        /* bump the config generation */
    theme_palette_refresh();            /* re-read mode -> new palette */
    wallpaper_reapply();                /* mode-tinted backdrop       */
    compositor_note_backdrop_changed(); /* the frost follows the recolor */
    repaint_shell_surfaces();
    panel_update();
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
    int split = settings_split();
    int left_heads = 0;
    while (left_heads < N_HEADS &&
            s_heads[left_heads].first_row < split)
        left_heads++;
    int right_heads = N_HEADS - left_heads;
    int left_extra = 0, right_extra = 0;   /* stacked rows' extra lines */
    for (int i = 0; i < N_ROWS; i++)
        if (row_stacks(&s_rows[i])) {
            if (i < split)
                left_extra++;
            else
                right_extra++;
        }
    int natural_left = split * ROW_H + left_extra * ROW_H +
                        left_heads * HEAD_H;
    int natural_right = (N_ROWS - split) * ROW_H + right_extra * ROW_H +
                         right_heads * HEAD_H;
    int natural_content = natural_left > natural_right
                        ? natural_left : natural_right;

    s_row_h_used = ROW_H;
    s_head_h_used = HEAD_H;
    int available_h = sh - panel_height() - 60;
    int available_content = available_h - TOP_H - BOTTOM_H;
    if (natural_content > available_content) {
        int scale = available_content > 0
                  ? available_content * 100 / natural_content : 0;
        s_row_h_used = ROW_H * scale / 100;
        s_head_h_used = HEAD_H * scale / 100;
        if (s_row_h_used < 18) s_row_h_used = 18;
        if (s_head_h_used < 14) s_head_h_used = 14;
    }
    int content_left = split * s_row_h_used + left_extra * s_row_h_used +
                        left_heads * s_head_h_used;
    int content_right = (N_ROWS - split) * s_row_h_used +
                        right_extra * s_row_h_used +
                        right_heads * s_head_h_used;
    int content_h = content_left > content_right
                  ? content_left : content_right;
    set_h = TOP_H + content_h + BOTTOM_H;
    if (set_h > available_h) {
        /* REGRESSION FIX (labels hidden under the footer buttons): the
         * old code clamped set_h to available_h WITHOUT re-shrinking the
         * rows, so once the 18px/14px floors bound, the bottom rows of
         * column 2 kept their too-tall layout and were painted straight
         * into the BOTTOM_H footer band — where Save/Reset, drawn last,
         * covered them.  Re-derive the row/head heights from the final
         * (clamped) dialog height so the content genuinely fits; when
         * even the floors cannot fit (absurdly short screens) the paint
         * loop clips rows at the footer boundary instead of overrunning. */
        set_h = available_h;
        int final_content = set_h - TOP_H - BOTTOM_H;
        if (final_content > 0 && final_content < content_h) {
            int rescale = final_content * 100 / content_h;
            s_row_h_used = s_row_h_used * rescale / 100;
            s_head_h_used = s_head_h_used * rescale / 100;
            if (s_row_h_used < 18) s_row_h_used = 18;
            if (s_head_h_used < 14) s_head_h_used = 14;
        }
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

static bool ensure_directory(const char *path)
{
    char dir[1152];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof dir)
        return false;
    memcpy(dir, path, len + 1);

    for (char *p = dir + (dir[0] == '/' ? 1 : 0); ; p++) {
        if (*p != '/' && *p != '\0')
            continue;
        char end = *p;
        *p = '\0';
        if (*dir && mkdir(dir, 0755) < 0) {
            if (errno != EEXIST) {
                *p = end;
                return false;
            }
            struct stat st;
            if (stat(dir, &st) < 0 || !S_ISDIR(st.st_mode)) {
                *p = end;
                return false;
            }
        }
        if (end == '\0')
            return true;
        *p = end;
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
    char *slash = strrchr(path, '/');
    if (!slash)
        return false;
    *slash = '\0';
    bool dir_ok = ensure_directory(path);
    *slash = '/';
    if (!dir_ok)
        return false;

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
            char parsed_key[96];
            size_t parsed_length = (size_t)(eq - p);
            if (parsed_length >= sizeof parsed_key)
                parsed_length = sizeof parsed_key - 1;
            memcpy(parsed_key, p, parsed_length);
            parsed_key[parsed_length] = '\0';
            while (parsed_length &&
                    (parsed_key[parsed_length - 1] == ' ' ||
                     parsed_key[parsed_length - 1] == '\t'))
                parsed_key[--parsed_length] = '\0';
            char flat[144];
            snprintf(flat, sizeof flat, "%s.%s", running, parsed_key);
            if (strcmp(flat, r->key) == 0) {
            if (!found) {
                char fresh[192];
                snprintf(fresh, sizeof fresh, "%s = %s\n",
                         keypart, val);
                free(lines[i]);
                lines[i] = xstrdup(fresh);
                found = true;
            } else {
                free(lines[i]);
                memmove(&lines[i], &lines[i + 1],
                        (size_t)(n_lines - i - 1) * sizeof lines[0]);
                n_lines--;
                i--;
            }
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
    bool write_ok = !ferror(out);
    if (fclose(out) != 0)
        write_ok = false;
    for (int i = 0; i < n_lines; i++)
        free(lines[i]);
    if (!write_ok) {
        remove(tmp);
        return false;
    }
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

static void draw_row_label(Window w, GFont *font, int x, int baseline,
                           const char *label, int max_width)
{
    if (max_width <= 0)
        return;
    char shown[128];
    snprintf(shown, sizeof shown, "%s", label);
    if (text_width(font, shown) > max_width) {
        int dots_width = text_width(font, "...");
        size_t length = strlen(shown);
        if (max_width > dots_width) {
            while (length &&
                    text_width(font, shown) > max_width - dots_width)
                shown[--length] = '\0';
            if (length)
                strcat(shown, "...");
        } else {
            while (length && text_width(font, shown) > max_width)
                shown[--length] = '\0';
        }
    }
    if (*shown)
        draw_text(w, font, x, baseline, shown, pal(PAL_TEXT));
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
        /* the UNIFIED glass veil (pal_glass_veil — the sheet's panel
         * colour at the one shared 0xb4 level): the old 0xf2 card
         * smothered the frost behind it, so the Settings blur read far
         * weaker than every other glass surface.  Same recipe as the
         * launcher, the menus and the bar now — one frost strength. */
        win_rounded(w, pal_glass_veil(), pal_alpha(PAL_PRIMARY, 0xb4),
                    0, 0, set_w, set_h, 16);
    else
        win_fill(w, pal(PAL_FRAME_BG), 0, 0, set_w, set_h);

    GFont *ft = font_get(FONT_LAUNCH_QUERY);     /* the title strip */
    draw_text(w, ft, 24, 36, "Settings", pal(PAL_TEXT));
    GFont *fhint = font_get(FONT_LAUNCH_TINY);
    draw_text(w, fhint, 24 + text_width(ft, "Settings") + 12, 36,
              "· changes apply live", pal(PAL_TEXT_DIM));

    /* two columns of rows, split at a group boundary near the middle */
    int col_w = set_w / 2;
    int split = settings_split();

    int row_i = 0, head_i = 0;
    for (int i = 0; i < N_ROWS; i++)
        s_row_lines[i] = 1;             /* reset; stacked rows set 2 */
    for (int pass = 0; pass < 2; pass++) {
        int x = 24 + pass * col_w;
        int limit = pass == 0 ? split : N_ROWS;
        int y = TOP_H;
        while (row_i < limit || (pass == 1 && row_i < N_ROWS)) {
            /* REGRESSION FIX (labels hidden under the footer buttons):
             * if even the 18px row floor cannot fit the clamped height,
             * stop painting at the BOTTOM_H footer boundary so no header
             * or row is drawn under the Save/Reset buttons; clipped rows
             * are parked below so hit tests cannot reach them either. */
            if (y + s_row_h_used > set_h - BOTTOM_H)
                break;
            /* header due? */
            if (head_i < N_HEADS && s_heads[head_i].first_row == row_i) {
                s_head_y[head_i] = y;
                draw_text(w, font_get(FONT_PANEL_BOLD), x,
                          y + (s_head_h_used + 6) / 2,
                          s_heads[head_i].title, pal(PAL_PRIMARY));
                win_fill(w, pal(PAL_FRAME), x,
                         y + s_head_h_used - 4, col_w - 44, 1);
                y += s_head_h_used;
                head_i++;
                continue;
            }
            if (row_i >= N_ROWS)
                break;
            const SettingRow *r = &s_rows[row_i];
            s_row_y[row_i] = y;
            /* a row whose chips cannot share the label's line takes two
             * lines: label first, chips below (row_stacks) */
            bool stacked = row_stacks(r);
            int row_span = s_row_h_used * (stacked ? 2 : 1);
            if (stacked && y + row_span > set_h - BOTTOM_H)
                break;                   /* a half row beats a clipped one */
            s_row_lines[row_i] = stacked ? 2 : 1;
            int control_h = s_row_h_used - 4;
            if (control_h < 8)
                control_h = 8;
            int cy = y + (s_row_h_used - control_h) / 2;
            int control_left;

            int right = x + col_w - 44;            /* control right edge */
            if (r->kind == SET_TOGGLE) {
                int toggle_h = control_h < 20 ? control_h : 20;
                s_toggles[row_i] = (GalaxyToggle){
                    .x = right - 44,
                    .y = y + (s_row_h_used - toggle_h) / 2,
                    .w = 44,
                    .h = toggle_h,
                    .active = row_get_bool(r),
                };
                galaxy_toggle_draw(w, &s_toggles[row_i]);
                control_left = s_toggles[row_i].x;
            } else if (r->kind == SET_STEPPER) {
                char value[48];
                if (r->unit && *r->unit)
                    snprintf(value, sizeof value, "%d %s",
                             row_get_int(r), r->unit);
                else
                    snprintf(value, sizeof value, "%d", row_get_int(r));
                if (!galaxy_stepper_init(&s_steppers[row_i], right, cy,
                                         control_h, value)) {
                    fprintf(stderr, GALAXY_NAME
                            ": could not lay out settings stepper for %s\n",
                            r->key);
                    control_left = right;
                } else if (s_steppers[row_i].x < x + LABEL_GUTTER) {
                    /* REGRESSION FIX (label covered by its control):
                     * steppers size themselves to the value and are
                     * right-anchored; on a narrow column they could
                     * start left of the label origin and paint over it.
                     * Keep a minimum LABEL_GUTTER for the label and drop
                     * the control this paint (zeroed so it can't be
                     * hit-tested either). */
                    s_steppers[row_i] = (GalaxyStepper){0};
                    control_left = x + LABEL_GUTTER;
                } else {
                    galaxy_stepper_draw(w, &s_steppers[row_i]);
                    control_left = s_steppers[row_i].x;
                }
            } else {
                if (stacked) {
                    /* chips get the row's second line, left-anchored: the
                     * group cannot share a line with any label, so give it
                     * one of its own instead of dropping it (which left
                     * Backdrop with no way to change the wallpaper) */
                    int chip_y = y + s_row_h_used +
                                 (s_row_h_used - control_h) / 2;
                    if (!galaxy_choice_group_init_left(
                            &s_choices[row_i], x, chip_y, control_h,
                            r->labels, (size_t)r->n_choices,
                            (size_t)row_get_choice(r))) {
                        fprintf(stderr, GALAXY_NAME
                                ": could not lay out settings choices for %s\n",
                                r->key);
                        s_choices[row_i] = (GalaxyChoiceGroup){0};
                    } else {
                        galaxy_choice_group_draw(w, &s_choices[row_i]);
                    }
                    control_left = right;     /* label keeps the full line */
                } else if (!galaxy_choice_group_init(&s_choices[row_i], right,
                                                   cy, control_h, r->labels,
                                                   (size_t)r->n_choices,
                                                   (size_t)row_get_choice(r))) {
                    fprintf(stderr, GALAXY_NAME
                            ": could not lay out settings choices for %s\n",
                            r->key);
                    control_left = right;
                } else if (s_choices[row_i].x < x + LABEL_GUTTER) {
                    /* same gutter guard as steppers above: choice chips
                     * are wide and right-anchored, so drop the group
                     * instead of painting over the label */
                    s_choices[row_i] = (GalaxyChoiceGroup){0};
                    control_left = x + LABEL_GUTTER;
                } else {
                    galaxy_choice_group_draw(w, &s_choices[row_i]);
                    control_left = s_choices[row_i].x;
                }
            }
            draw_row_label(w, font_get(FONT_PANEL), x,
                           y + s_row_h_used / 2 + 4, r->label,
                           control_left - x - 12);
            y += row_span;
            row_i++;
        }
        if (pass == 0) {
            /* column 2 starts at a header: fast-forward headers whose
             * rows were consumed by column 1 */
            while (head_i < N_HEADS && s_heads[head_i].first_row < row_i)
                head_i++;
        }
    }
    /* rows the footer clip above skipped: park them past the dialog so
     * the click handler can never match an unpainted (stale) row */
    for (; row_i < N_ROWS; row_i++) {
        s_row_y[row_i] = 1 << 30;
        s_row_lines[row_i] = 1;
    }

    /* footer: rectangular semi-rounded Save + Reset — fixed height,
     * label-width, the macOS/Hyprland look (the corner defaults to
     * h/4 in button_draw) + hint */
    int button_y = set_h - BOTTOM_H + 20;
    GFont *fb = font_get(FONT_PANEL_BOLD);
    int reset_w = 30 + text_width(fb, "Reset to defaults");
    int reset_x = set_w - 24 - reset_w;
    int save_w = 30 + text_width(fb, "Save");
    int save_x = reset_x - 14 - save_w;
    s_btn_save = (GalaxyButton){
        .x = save_x, .y = button_y, .w = save_w, .h = BTN_H,
        .label = "Save", .variant = GALAXY_BUTTON_PRIMARY,
    };
    s_btn_reset = (GalaxyButton){
        .x = reset_x, .y = button_y, .w = reset_w, .h = BTN_H,
        .label = "Reset to defaults", .variant = GALAXY_BUTTON_OUTLINED,
    };
    galaxy_button_draw(w, &s_btn_save);
    galaxy_button_draw(w, &s_btn_reset);

    draw_text(w, font_get(FONT_LAUNCH_TINY), 24, button_y - 5,
              "changes save automatically · Esc closes",
              pal(PAL_TEXT_DIM));

    /* the whole dialog went onto the surface's own canvas (win_* +
     * draw_text); push it out to the scene in one piece */
    galaxy_surface_flush(w, 0, 0, 0, 0);
}

/* ------------------------------------------------------------------ */
/* Open / close / input                                                 */
/* ------------------------------------------------------------------ */

void settings_toggle(void)
{
    if (set_open) {
        set_open = false;
        backend->ungrab_keyboard();         /* modal no more: keys are the
                                              * WM's and the clients' again
                                              * (the WM re-seats the
                                              * focused client itself) */
        compositor_clear_glass(set_win);    /* drop the frosted backdrop */
        backend_surface_unmap(set_win);
        return;
    }
    compute_layout();
    if (!set_win) {
        GalaxySurfaceDesc desc = surface_desc((sw - set_w) / 2,
                                              panel_height() + 40,
                                              set_w, set_h,
                                              GEM_EXPOSE | GEM_PRESS |
                                              GEM_KEY_PRESS,
                                              true, true);
        set_win = backend_surface_create(&desc);
    } else {
        backend_surface_configure(set_win, (sw - set_w) / 2,
                          panel_height() + 40, (unsigned)set_w,
                          (unsigned)set_h);
        galaxy_cairo_resize(set_win, set_w, set_h);
    }
    set_open = true;
    settings_paint();
    /* the frosted backdrop (macOS/Hyprland glass): blurred scene copy
     * behind the translucent card — needs composite + ARGB like the
     * panel and the launcher; clipped to the card's own 16 px corners */
    if (g_composite && g_have_argb)
        compositor_set_glass_radius(set_win, (sw - set_w) / 2,
                                    panel_height() + 40, set_w, set_h, 16);
    backend_surface_map(set_win);
    backend_surface_raise(set_win);
    /* open animation: fade the dialog in over ~120ms (the compositor's
     * alpha-advance loop eases toward the target) */
    if (g_composite)
        compositor_fade_in(set_win, 0.0, 1.0);
    /*
     * The dialog is MODAL, so the keyboard is grabbed for its whole
     * lifetime — the same contract as the launcher, the polkit dialog
     * and the lock screen.  The old route relied on XSetInputFocus
     * alone: Esc reached the shell only while the input focus was still
     * on the settings window, and anything that reset the focus (a
     * focus revert, a client map/unmap re-asserting itself, a server
     * that rejects CurrentTime in SetInputFocus, the pointer sitting on
     * the root after a PointerRoot reset) silently took the keys away —
     * the dialog then ignored Esc ("does not close after clicking
     * Save").  The grab routes every key to the shell no matter what
     * holds the focus.
     */
    if (!backend->grab_keyboard())
        fprintf(stderr, GALAXY_NAME
                ": settings keyboard grab failed\n");
}

bool settings_is_open(void)          { return set_open; }
bool settings_is_window(GWindow w)   { return set_open && w == set_win; }

/*
 * settings_autosave() — persist every managed key the moment a change
 * is made.  REGRESSION FIX ("selecting powerline does not save to
 * galaxy.conf, it resets every time I log out"): changes used to
 * apply LIVE but reached galaxy.conf only through an explicit Save
 * click — a style flipped in the dialog and a session ended any other
 * way (log out, reboot, crash) silently reverted it on the next
 * login.  Every change now writes the user config immediately
 * (settings_save is atomic: .tmp + rename), so what you see on the
 * bar is what the next session boots with.  The Save button stays as
 * an explicit confirmation; it writes the same file.
 */
static void settings_autosave(void)
{
    if (!settings_save())
        osd_message("Settings", "could not write galaxy.conf");
}

/*
 * settings_button() — the row table owns settings input policy; the
 * reusable components provide the shared control geometry and drawing.
 */
void settings_button(const GalaxyPointerEvent *ev)
{
    if (!set_open || ev->window != set_win || ev->button != GBUTTON_LEFT)
        return;
    int x = ev->x, y = ev->y;

    if (galaxy_button_hit(&s_btn_save, x, y)) {
        if (settings_save())
            osd_message("Settings", "saved to galaxy.conf");
        else
            osd_message("Settings", "could not write galaxy.conf");
        return;
    }
    if (galaxy_button_hit(&s_btn_reset, x, y)) {
        settings_reset();
        settings_paint();
        settings_autosave();     /* a reset persists too */
        return;
    }
    if (y >= s_btn_save.y && y < s_btn_save.y + s_btn_save.h) {
        return;
    }

    for (int i = 0; i < N_ROWS; i++) {             /* the rows */
        /* a stacked row is clickable across both of its lines */
        if (y < s_row_y[i] ||
                y >= s_row_y[i] + s_row_h_used * s_row_lines[i])
            continue;
        const SettingRow *r = &s_rows[i];
        if (r->kind == SET_TOGGLE) {
            if (!galaxy_toggle_hit(&s_toggles[i], x, y))
                continue;
            row_store(r, s_toggles[i].active ? "false" : "true");
        } else if (r->kind == SET_STEPPER) {
            int direction = galaxy_stepper_hit(&s_steppers[i], x, y);
            if (direction == 0)
                continue;
            int val = row_get_int(r);
            val += direction * r->step;
            if (val < r->lo) val = r->lo;
            if (val > r->hi) val = r->hi;
            char buf[32];
            snprintf(buf, sizeof buf, "%d", val);
            row_store(r, buf);
        } else {
            size_t selected = 0;
            if (!galaxy_choice_group_hit(&s_choices[i], x, y, &selected))
                continue;
            if (selected >= (size_t)r->n_choices)
                continue;
            row_store(r, r->values[selected]);
        }
        settings_paint();
        settings_autosave();     /* the change persists immediately */
        return;
    }
}

/*
 * settings_key() — Esc closes; every other keypress is swallowed so
 * no WM shortcut fires while the dialog is open.  Returns true when
 * the event was consumed.
 */
bool settings_key(const GalaxyKeyEvent *e)
{
    if (!set_open)
        return false;
    if (e->keysym == GALAXY_KEY_Escape) {
        settings_toggle();
        return true;
    }
    return true;      /* swallow plain keys while open */
}
