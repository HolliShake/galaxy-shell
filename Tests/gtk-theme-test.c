#define _POSIX_C_SOURCE 200809L

#include "galaxy/gtktheme.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

static void check(bool passed, const char *description)
{
    printf("%s  %s\n", passed ? "PASS" : "FAIL", description);
    if (!passed)
        failures++;
}

static bool write_text(const char *path, const char *text)
{
    FILE *file = fopen(path, "w");
    if (!file)
        return false;
    bool ok = fputs(text, file) >= 0;
    return fclose(file) == 0 && ok;
}

int main(void)
{
    char base[] = "/tmp/galaxy-gtk-theme-test.XXXXXX";
    if (!mkdtemp(base)) {
        perror("gtk-theme-test: mkdtemp");
        return 1;
    }
    char theme[512], css[1024], imported[1024];
    snprintf(theme, sizeof theme, "%s/Fixture/gtk-3.0", base);
    snprintf(css, sizeof css, "%s/gtk.css", theme);
    snprintf(imported, sizeof imported, "%s/colors.css", theme);
    if (mkdir(base, 0700) != 0 && errno != EEXIST) {
        perror("gtk-theme-test: mkdir");
        return 1;
    }
    char fixture[512];
    snprintf(fixture, sizeof fixture, "%s/Fixture", base);
    if (mkdir(fixture, 0700) != 0 || mkdir(theme, 0700) != 0) {
        perror("gtk-theme-test: mkdir fixture");
        return 1;
    }
    if (!write_text(imported,
            "@define-color theme_bg_color #123456;\n"
            "@define-color theme_fg_color rgb(240, 230, 220);\n"
            "@define-color theme_selected_bg_color #abc;\n"
            "@define-color theme_selected_fg_color #010203;\n"
            "@define-color borders #112233;\n"
            "@define-color insensitive_fg_color rgba(128, 64, 32, 0.5);\n") ||
            !write_text(css, "@import \"colors.css\";\n")) {
        perror("gtk-theme-test: write fixture");
        return 1;
    }
    if (setenv("GTK_THEME_PATH", base, 1) != 0) {
        perror("gtk-theme-test: setenv");
        return 1;
    }

    GtkPalette palette;
    bool loaded = gtktheme_load("Fixture:dark", &palette);
    check(loaded, "loads palette from selected GTK theme and follows imports");
    if (loaded) {
        check(palette.bg.r == 0x12 && palette.bg.g == 0x34 &&
              palette.bg.b == 0x56, "parses hexadecimal background color");
        check(palette.fg.r == 240 && palette.fg.g == 230 &&
              palette.fg.b == 220, "parses rgb() foreground color");
        check(palette.selected_bg.r == 0xaa &&
              palette.selected_bg.g == 0xbb &&
              palette.selected_bg.b == 0xcc,
              "parses three-digit selected color");
        check(palette.insensitive_fg.r == 128 &&
              palette.insensitive_fg.g == 64 &&
              palette.insensitive_fg.b == 32,
              "parses rgba() channels");
    }
    check(!gtktheme_load("../Fixture", &palette),
          "rejects theme names that escape theme directories");

    unlink(css);
    unlink(imported);
    rmdir(theme);
    rmdir(fixture);
    rmdir(base);
    printf("gtk-theme-test: %s\n", failures ? "FAIL" : "all checks passed");
    return failures ? 1 : 0;
}
