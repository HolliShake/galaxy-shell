#ifndef GALAXY_GTKTHEME_H
#define GALAXY_GTKTHEME_H

#include <stdbool.h>

typedef struct {
    unsigned char r, g, b;
} GtkThemeRgb;

typedef struct {
    GtkThemeRgb bg;
    GtkThemeRgb fg;
    GtkThemeRgb selected_bg;
    GtkThemeRgb selected_fg;
    GtkThemeRgb border;
    GtkThemeRgb insensitive_fg;
} GtkPalette;

bool gtktheme_load(const char *name, GtkPalette *out);

#endif
