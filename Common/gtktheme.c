#define _POSIX_C_SOURCE 200809L

/*
 * gtktheme.c — read the semantic colors from a GTK3 theme stylesheet.
 *
 * This intentionally handles color definitions and relative CSS imports,
 * not GTK's full CSS language. Unsupported expressions cause the caller to
 * retain the shell's Gruvbox fallback palette.
 */
#include "galaxy/gtktheme.h"
#include "galaxy/default_config_value.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef GALAXY_DATA_DIR
#define GALAXY_DATA_DIR "/usr/share/galaxyshell"
#endif

#define CSS_MAX_BYTES (1024u * 1024u)
#define IMPORT_MAX_DEPTH 16
#define THEME_NAME_MAX 128

enum {
    COLOR_BG,
    COLOR_FG,
    COLOR_SELECTED_BG,
    COLOR_SELECTED_FG,
    COLOR_BORDER,
    COLOR_INSENSITIVE_FG,
    COLOR_COUNT
};

static const char *const color_names[COLOR_COUNT] = {
    "theme_bg_color",
    "theme_fg_color",
    "theme_selected_bg_color",
    "theme_selected_fg_color",
    "borders",
    "insensitive_fg_color",
};

typedef struct {
    GtkThemeRgb colors[COLOR_COUNT];
    bool found[COLOR_COUNT];
    char active_paths[IMPORT_MAX_DEPTH][PATH_MAX];
} CssReader;

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = (char)tolower((unsigned char)c);
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static bool parse_hex(const char *value, GtkThemeRgb *out)
{
    if (*value++ != '#')
        return false;
    size_t n = strlen(value);
    unsigned components[3];
    if (n == 3) {
        for (int i = 0; i < 3; i++) {
            int digit = hex_digit(value[i]);
            if (digit < 0)
                return false;
            components[i] = (unsigned)digit * 17;
        }
    } else if (n == 6 || n == 9) {
        size_t width = n / 3;
        unsigned max = width == 2 ? 255u : 4095u;
        for (int i = 0; i < 3; i++) {
            unsigned component = 0;
            for (size_t j = 0; j < width; j++) {
                int digit = hex_digit(value[i * width + j]);
                if (digit < 0)
                    return false;
                component = component * 16u + (unsigned)digit;
            }
            components[i] = (component * 255u + max / 2u) / max;
        }
    } else {
        return false;
    }
    *out = (GtkThemeRgb){
        (unsigned char)components[0],
        (unsigned char)components[1],
        (unsigned char)components[2],
    };
    return true;
}

static bool parse_component(const char **cursor, unsigned char *out)
{
    while (isspace((unsigned char)**cursor))
        (*cursor)++;
    errno = 0;
    char *end = NULL;
    double value = strtod(*cursor, &end);
    if (end == *cursor || errno == ERANGE)
        return false;
    bool percent = *end == '%';
    if (percent)
        end++;
    while (isspace((unsigned char)*end))
        end++;
    if (*end != ',' && *end != '/' && *end != ')' && *end != '\0')
        return false;
    if (percent)
        value = value * 255.0 / 100.0;
    if (value < 0.0)
        value = 0.0;
    if (value > 255.0)
        value = 255.0;
    *out = (unsigned char)(value + 0.5);
    *cursor = end;
    if (**cursor == ',' || **cursor == '/')
        (*cursor)++;
    return true;
}

static bool parse_function_rgb(const char *value, GtkThemeRgb *out)
{
    if (strncmp(value, "rgb(", 4) != 0 &&
            strncmp(value, "rgba(", 5) != 0)
        return false;
    const char *p = strchr(value, '(') + 1;
    GtkThemeRgb color;
    if (!parse_component(&p, &color.r) ||
            !parse_component(&p, &color.g) ||
            !parse_component(&p, &color.b))
        return false;
    *out = color;
    return true;
}

static bool parse_color(const char *value, GtkThemeRgb *out)
{
    while (isspace((unsigned char)*value))
        value++;
    if (*value == '#')
        return parse_hex(value, out);
    return parse_function_rgb(value, out);
}

static char *trim(char *text)
{
    while (isspace((unsigned char)*text))
        text++;
    size_t n = strlen(text);
    while (n && isspace((unsigned char)text[n - 1]))
        text[--n] = '\0';
    return text;
}

static bool path_join(char *out, size_t cap, const char *left,
                      const char *right)
{
    int n = snprintf(out, cap, "%s/%s", left, right);
    return n >= 0 && (size_t)n < cap;
}

static bool theme_css_path(char *out, size_t cap, const char *root,
                           const char *name)
{
    char theme[THEME_NAME_MAX + 1];
    size_t length = strcspn(name, ":");
    if (length == 0 || length > THEME_NAME_MAX)
        return false;
    memcpy(theme, name, length);
    theme[length] = '\0';
    if (strstr(theme, "..") || strchr(theme, '/') || strchr(theme, '\\'))
        return false;
    char relative[THEME_NAME_MAX + 32];
    snprintf(relative, sizeof relative, "%s/gtk-3.0/gtk.css", theme);
    return path_join(out, cap, root, relative);
}

static bool find_theme_css(char *out, size_t cap, const char *name)
{
    const char *gtk_path = getenv("GTK_THEME_PATH");
    if (gtk_path && *gtk_path) {
        char *paths = strdup(gtk_path);
        if (!paths)
            return false;
        char *save = NULL;
        for (char *entry = strtok_r(paths, ":", &save); entry;
             entry = strtok_r(NULL, ":", &save)) {
            char expanded[PATH_MAX];
            const char *root = entry;
            if (entry[0] == '~' && entry[1] == '/') {
                const char *home = getenv("HOME");
                if (home && snprintf(expanded, sizeof expanded, "%s/%s",
                                     home, entry + 2) < (int)sizeof expanded)
                    root = expanded;
            }
            if (theme_css_path(out, cap, root, name) &&
                    access(out, R_OK) == 0) {
                free(paths);
                return true;
            }
        }
        free(paths);
    }

    char roots[5][PATH_MAX];
    size_t count = 0;
    const char *home = getenv("HOME");
    if (home && *home) {
        if (snprintf(roots[count], sizeof roots[count], "%s/.themes",
                     home) < (int)sizeof roots[count])
            count++;
        if (snprintf(roots[count], sizeof roots[count],
                     "%s/.local/share/themes", home) <
                (int)sizeof roots[count])
            count++;
    }
    snprintf(roots[count++], sizeof roots[0], "%s", "/usr/share/themes");
    snprintf(roots[count++], sizeof roots[0], "%s/themes", GALAXY_DATA_DIR);
    snprintf(roots[count++], sizeof roots[0], "%s/Themes", GALAXY_DATA_DIR);

    for (size_t i = 0; i < count; i++)
        if (theme_css_path(out, cap, roots[i], name) &&
                access(out, R_OK) == 0)
            return true;
    return false;
}

static bool resolve_import(const char *source, const char *import,
                           char *out, size_t cap)
{
    if (!*import || strchr(import, ':') || import[0] == '/')
        return false;
    char parent[PATH_MAX];
    if (snprintf(parent, sizeof parent, "%s", source) >= (int)sizeof parent)
        return false;
    char *slash = strrchr(parent, '/');
    if (!slash)
        return false;
    *slash = '\0';
    return path_join(out, cap, parent, import);
}

static bool parse_css_file(CssReader *reader, const char *path, int depth)
{
    if (depth >= IMPORT_MAX_DEPTH)
        return false;
    for (int i = 0; i < depth; i++)
        if (strcmp(reader->active_paths[i], path) == 0)
            return true;
    if (snprintf(reader->active_paths[depth], PATH_MAX, "%s", path) >=
            PATH_MAX)
        return false;

    FILE *file = fopen(path, "r");
    if (!file)
        return false;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    long file_size = ftell(file);
    if (file_size < 0 || (unsigned long)file_size > CSS_MAX_BYTES ||
            fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    char *contents = malloc((size_t)file_size + 1);
    if (!contents) {
        fclose(file);
        return false;
    }
    size_t read_size = fread(contents, 1, (size_t)file_size, file);
    bool read_ok = !ferror(file);
    fclose(file);
    if (!read_ok) {
        free(contents);
        return false;
    }
    contents[read_size] = '\0';

    bool in_comment = false;
    char *line = contents;
    while (*line) {
        char *next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        char clean[2048];
        size_t used = 0;
        for (char *p = line; *p && used + 1 < sizeof clean; p++) {
            if (in_comment) {
                if (p[0] == '*' && p[1] == '/') {
                    in_comment = false;
                    p++;
                }
            } else if (p[0] == '/' && p[1] == '*') {
                in_comment = true;
                p++;
            } else {
                clean[used++] = *p;
            }
        }
        clean[used] = '\0';
        char *text = trim(clean);
        if (strncmp(text, "@import", 7) == 0 &&
                isspace((unsigned char)text[7])) {
            char *start = strchr(text, '"');
            char quote = '"';
            if (!start) {
                start = strchr(text, '\'');
                quote = '\'';
            }
            if (start) {
                char *end = strchr(start + 1, quote);
                if (end) {
                    *end = '\0';
                    char imported[PATH_MAX];
                    if (resolve_import(path, start + 1, imported,
                                       sizeof imported))
                        parse_css_file(reader, imported, depth + 1);
                }
            }
        } else if (strncmp(text, "@define-color", 13) == 0 &&
                   isspace((unsigned char)text[13])) {
            char *name = trim(text + 13);
            char *value = name;
            while (*value && !isspace((unsigned char)*value))
                value++;
            if (*value) {
                *value++ = '\0';
                value = trim(value);
                char *end = strrchr(value, ';');
                if (end)
                    *end = '\0';
                value = trim(value);
                for (int i = 0; i < COLOR_COUNT; i++) {
                    GtkThemeRgb color;
                    if (strcmp(name, color_names[i]) == 0 &&
                            parse_color(value, &color)) {
                        reader->colors[i] = color;
                        reader->found[i] = true;
                    }
                }
            }
        }
        line = next ? next : line + strlen(line);
    }
    free(contents);
    return true;
}

bool gtktheme_load(const char *name, GtkPalette *out)
{
    if (!name || !*name || !out)
        return false;
    char path[PATH_MAX];
    if (!find_theme_css(path, sizeof path, name))
        return false;

    CssReader reader = {0};
    if (!parse_css_file(&reader, path, 0))
        return false;
    for (int i = 0; i < COLOR_COUNT; i++)
        if (!reader.found[i])
            return false;

    *out = (GtkPalette){
        .bg = reader.colors[COLOR_BG],
        .fg = reader.colors[COLOR_FG],
        .selected_bg = reader.colors[COLOR_SELECTED_BG],
        .selected_fg = reader.colors[COLOR_SELECTED_FG],
        .border = reader.colors[COLOR_BORDER],
        .insensitive_fg = reader.colors[COLOR_INSENSITIVE_FG],
    };
    return true;
}
