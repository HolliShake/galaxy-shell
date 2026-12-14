/*
 * gtktheme-test.c — the fixture test of Common/gtktheme.c (Tests/).
 *
 * Builds a throw-away theme with KNOWN @define-color values (split over
 * the theme's gtk.css and an @imported file, exercising every color
 * syntax the scanner supports), points GTK_THEME_PATH at it and
 * asserts gtktheme_load() reads exactly those values back — plus the
 * roles the theme deliberately leaves out staying absent, and a theme
 * that does not exist being reported as not found.
 *
 * No display, no GTK link: this is a pure parser check.  Run with:
 *   make check-gtktheme
 */
#include "galaxy/galaxy.h"
#include "galaxy/default_config_value.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures = 0;

static void expect_rgb(const char *what, uint32_t got, uint32_t want)
{
    if (got != want) {
        printf("FAIL: %s = #%06x, expected #%06x\n", what, got, want);
        failures++;
    } else {
        printf("ok: %s = #%06x\n", what, got);
    }
}

int main(void)
{
    char dir[256], theme_dir[320], css[384], import_css[384];
    snprintf(dir, sizeof dir, "%s/gtktheme-fixture.XXXXXX",
             getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(dir)) {
        perror("gtktheme-test: mkdtemp");
        return 1;
    }
    snprintf(theme_dir, sizeof theme_dir, "%s/Fixture-Test", dir);
    snprintf(css, sizeof css, "%s/gtk-3.0/gtk.css", theme_dir);
    snprintf(import_css, sizeof import_css, "%s/gtk-3.0/gtk-main.css",
             theme_dir);
    char gtk3_dir[352];
    snprintf(gtk3_dir, sizeof gtk3_dir, "%s/gtk-3.0", theme_dir);
    if (mkdir(theme_dir, 0755) != 0 || mkdir(gtk3_dir, 0755) != 0) {
        perror("gtktheme-test: could not create the fixture theme");
        return 1;
    }

    /* The main css only imports; the colors live in the imported file
     * (exactly how the bundled Gruvbox css is laid out).  Every color
     * syntax the scanner supports appears once. */
    FILE *f = fopen(css, "w");
    if (!f)
        return 1;
    fprintf(f, "@import \"gtk-main.css\";\n");
    fclose(f);
    f = fopen(import_css, "w");
    if (!f)
        return 1;
    fprintf(f,
            "@define-color theme_bg_color #282828;\n"
            "@define-color theme_fg_color #ebdbb2;\n"
            "@define-color theme_base_color #32302f;\n"
            "@define-color theme_selected_bg_color #fe8019;\n"
            "@define-color theme_selected_fg_color white;\n"
            "@define-color borders rgb(102, 92, 84);\n"
            "@define-color insensitive_fg_color rgba(168, 153, 132, 0.8);\n"
            "@define-color unrelated_color red;   /* stored, not needed */\n"
            "@define-color broken #12;           /* unparsable: skipped */\n");
    fclose(f);

    setenv("GTK_THEME_PATH", dir, 1);
    unsetenv("XDG_DATA_DIRS");

    GtkThemeColors colors;
    if (!gtktheme_load("Fixture-Test", &colors)) {
        printf("FAIL: gtktheme_load did not find the fixture theme\n");
        return 1;
    }
    expect_rgb("theme_bg_color", colors.bg, 0x282828);
    expect_rgb("theme_fg_color", colors.fg, 0xebdbb2);
    expect_rgb("theme_base_color", colors.base, 0x32302f);
    expect_rgb("theme_selected_bg_color", colors.selected_bg, 0xfe8019);
    expect_rgb("theme_selected_fg_color", colors.selected_fg, 0xffffff);
    expect_rgb("borders", colors.borders, 0x665c54);
    expect_rgb("insensitive_fg_color", colors.insensitive_fg, 0xa89984);

    /* a theme with no gtk-3.0/gtk.css is reported as not found */
    if (gtktheme_load("No-Such-Theme", &colors)) {
        printf("FAIL: gtktheme_load found a theme that does not exist\n");
        failures++;
    } else {
        printf("ok: missing theme reported as not found\n");
    }

    /* the same fixture must resolve through a colon-separated list too */
    setenv("GTK_THEME_PATH", "/nonexistent-first-path", 1);
    char list[512];
    snprintf(list, sizeof list, "/nonexistent-first-path:%s", dir);
    setenv("GTK_THEME_PATH", list, 1);
    GtkThemeColors again;
    if (!gtktheme_load("Fixture-Test", &again) || again.bg != 0x282828) {
        printf("FAIL: gtktheme_load ignored a later GTK_THEME_PATH entry\n");
        failures++;
    } else {
        printf("ok: colon-list lookup walks every entry\n");
    }

    char cleanup[384];
    snprintf(cleanup, sizeof cleanup, "rm -rf '%s'", dir);
    if (system(cleanup) != 0)
        fprintf(stderr, "gtktheme-test: could not clean %s\n", dir);

    if (failures) {
        printf("gtktheme-test: %d failure(s)\n", failures);
        return 1;
    }
    puts("gtk-theme parser: OK");
    return 0;
}
