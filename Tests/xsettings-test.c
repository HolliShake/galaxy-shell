#include <X11/Xlib.h>
#include "galaxy/default_config_value.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t read_u16(const unsigned char *data, bool little_endian)
{
    return little_endian
        ? (uint16_t)(data[0] | (uint16_t)data[1] << 8)
        : (uint16_t)((uint16_t)data[0] << 8 | data[1]);
}

static uint32_t read_u32(const unsigned char *data, bool little_endian)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; i++) {
        unsigned shift = little_endian ? i * 8 : (3 - i) * 8;
        value |= (uint32_t)data[i] << shift;
    }
    return value;
}

static size_t padded_size(size_t size)
{
    return (size + 3u) & ~(size_t)3u;
}

static bool setting_is(const unsigned char *data, size_t length,
                       const char *wanted_name, const char *wanted_value)
{
    if (length < 12 || data[0] > 1)
        return false;
    bool little_endian = data[0] == 0;
    uint32_t count = read_u32(data + 8, little_endian);
    size_t offset = 12;

    for (uint32_t i = 0; i < count; i++) {
        if (offset + 4 > length)
            return false;
        unsigned type = data[offset];
        size_t name_len = read_u16(data + offset + 2, little_endian);
        offset += 4;
        if (name_len > length - offset)
            return false;
        const unsigned char *name = data + offset;
        offset += padded_size(name_len);
        if (offset + 4 > length)
            return false;
        offset += 4;

        if (type == 1) {
            if (offset + 4 > length)
                return false;
            size_t value_len = read_u32(data + offset, little_endian);
            offset += 4;
            if (value_len > length - offset)
                return false;
            if (strlen(wanted_name) == name_len &&
                memcmp(name, wanted_name, name_len) == 0 &&
                strlen(wanted_value) == value_len &&
                memcmp(data + offset, wanted_value, value_len) == 0)
                return true;
            offset += padded_size(value_len);
        } else if (type == 0) {
            if (offset + 4 > length)
                return false;
            offset += 4;
        } else if (type == 2) {
            if (offset + 8 > length)
                return false;
            offset += 8;
        } else {
            return false;
        }
        if (offset > length)
            return false;
    }
    return false;
}

/*
 * usage: xsettings-test [expected-gtk-theme [expected-icon-theme]]
 *
 * The expected values default to the compile-time defaults; passing
 * them on the command line is how the smoke suite asserts that the
 * PUBLISHED settings follow the CONFIGURED [gtk]/[icons] themes (the
 * narrow-config run points XDG_CONFIG_HOME at a config with a custom
 * [gtk] theme and asserts it landed in Net/ThemeName).
 */
int main(int argc, char **argv)
{
    const char *want_gtk_theme = argc > 1 ? argv[1]
                                       : DEFAULT_CONFIG_GTK_THEME;
    const char *want_icon_theme = argc > 2 ? argv[2]
                                       : DEFAULT_CONFIG_ICONS_THEME;

    Display *display = XOpenDisplay(NULL);
    if (!display) {
        fprintf(stderr, "xsettings-test: cannot open display\n");
        return 1;
    }

    char selection_name[32];
    snprintf(selection_name, sizeof selection_name, "_XSETTINGS_S%d",
             DefaultScreen(display));
    Atom selection = XInternAtom(display, selection_name, False);
    Window owner = XGetSelectionOwner(display, selection);
    if (owner == None) {
        fprintf(stderr, "xsettings-test: no XSETTINGS manager owns the screen\n");
        XCloseDisplay(display);
        return 1;
    }

    Atom property = XInternAtom(display, "_XSETTINGS_SETTINGS", False);
    Atom actual_type = None;
    int actual_format = 0;
    unsigned long count = 0, remaining = 0;
    unsigned char *data = NULL;
    int status = XGetWindowProperty(display, owner, property, 0, 4096,
                                    False, property, &actual_type,
                                    &actual_format, &count, &remaining,
                                    &data);
    bool valid = status == Success && actual_type == property &&
                 actual_format == 8 && remaining == 0 && data &&
                 setting_is(data, count, "Net/ThemeName",
                            want_gtk_theme) &&
                 setting_is(data, count, "Net/IconThemeName",
                            want_icon_theme) &&
                 setting_is(data, count, "Gtk/CursorThemeName",
                            DEFAULT_CONFIG_CURSOR_THEME);
    if (data)
        XFree(data);
    XCloseDisplay(display);
    if (!valid) {
        fprintf(stderr, "xsettings-test: GTK theme/cursor settings are missing\n");
        return 1;
    }
    puts("XSETTINGS theme and cursor: OK");
    return 0;
}
