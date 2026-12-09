/*
 * galaxy-screenshot.c — interactive screenshot utility for GalaxyShell.
 *
 * With no arguments, presents whole-screen and active-window capture
 * choices. Captures are saved as PNG files in the user's Pictures
 * directory; existing daily names are never overwritten.
 */
#define _POSIX_C_SOURCE 200809L
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <cairo/cairo-xlib.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DIALOG_W 440
#define DIALOG_H 190

typedef struct {
    int fd;
} PngWriter;

static cairo_status_t png_write(void *closure, const unsigned char *data,
                                unsigned int length)
{
    PngWriter *writer = closure;
    while (length > 0) {
        ssize_t written = write(writer->fd, data, length);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            return CAIRO_STATUS_WRITE_ERROR;
        data += written;
        length -= (unsigned int)written;
    }
    return CAIRO_STATUS_SUCCESS;
}

static int channel_value(unsigned long pixel, unsigned long mask)
{
    if (!mask)
        return 0;
    int shift = 0;
    while (((mask >> shift) & 1UL) == 0)
        shift++;
    unsigned long maximum = mask >> shift;
    unsigned long value = (pixel & mask) >> shift;
    return (int)((value * 255UL + maximum / 2) / maximum);
}

static int capture_bounds(Display *display, Window active, int screen,
                          int *x, int *y, unsigned int *width,
                          unsigned int *height)
{
    Window root = RootWindow(display, screen);
    Window returned_root, child;
    int win_x, win_y;
    unsigned int win_width, win_height, border, depth;
    if (!active ||
        !XGetGeometry(display, active, &returned_root, &win_x, &win_y,
                      &win_width, &win_height, &border, &depth) ||
        !XTranslateCoordinates(display, active, root, 0, 0, &win_x, &win_y,
                               &child)) {
        fprintf(stderr, "galaxy-screenshot: cannot locate the active window\n");
        return 0;
    }

    long extents[4] = { 0, 0, 0, 0 };
    Atom extents_atom = XInternAtom(display, "_NET_FRAME_EXTENTS", False);
    Atom actual_type;
    int actual_format;
    unsigned long count, remaining;
    unsigned char *property = NULL;
    if (XGetWindowProperty(display, active, extents_atom, 0, 4, False,
                           XA_CARDINAL, &actual_type, &actual_format,
                           &count, &remaining, &property) == Success &&
        property && actual_type == XA_CARDINAL && actual_format == 32 &&
        count == 4) {
        unsigned long *values = (unsigned long *)property;
        for (int i = 0; i < 4; i++)
            extents[i] = (long)values[i];
    }
    if (property)
        XFree(property);

    long long left = (long long)win_x - extents[0];
    long long top = (long long)win_y - extents[2];
    long long right = (long long)win_x + win_width + extents[1];
    long long bottom = (long long)win_y + win_height + extents[3];
    int screen_width = DisplayWidth(display, screen);
    int screen_height = DisplayHeight(display, screen);
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > screen_width) right = screen_width;
    if (bottom > screen_height) bottom = screen_height;
    if (right <= left || bottom <= top) {
        fprintf(stderr, "galaxy-screenshot: active window is off-screen\n");
        return 0;
    }
    *x = (int)left;
    *y = (int)top;
    *width = (unsigned int)(right - left);
    *height = (unsigned int)(bottom - top);
    return 1;
}

static Window active_window(Display *display, int screen)
{
    Atom active_atom = XInternAtom(display, "_NET_ACTIVE_WINDOW", False);
    Atom actual_type;
    int actual_format;
    unsigned long count, remaining;
    unsigned char *property = NULL;
    Window active = None;
    if (XGetWindowProperty(display, RootWindow(display, screen), active_atom,
                           0, 1, False, XA_WINDOW, &actual_type,
                           &actual_format, &count, &remaining,
                           &property) == Success &&
        property && actual_type == XA_WINDOW && actual_format == 32 &&
        count == 1)
        active = *(Window *)property;
    if (property)
        XFree(property);
    return active;
}

static char *pictures_directory(void)
{
    const char *home = getenv("HOME");
    const char *override = getenv("XDG_PICTURES_DIR");
    if (override && override[0] == '/')
        return strdup(override);
    if (!home || !*home) {
        fprintf(stderr, "galaxy-screenshot: HOME is not set\n");
        return NULL;
    }

    const char *config_home = getenv("XDG_CONFIG_HOME");
    char config_path[PATH_MAX];
    if (!config_home || config_home[0] != '/') {
        if (snprintf(config_path, sizeof config_path, "%s/.config/user-dirs.dirs",
                     home) >= (int)sizeof config_path) {
            fprintf(stderr, "galaxy-screenshot: XDG config path is too long\n");
            return NULL;
        }
    } else if (snprintf(config_path, sizeof config_path,
                        "%s/user-dirs.dirs", config_home) >=
               (int)sizeof config_path) {
        fprintf(stderr, "galaxy-screenshot: XDG config path is too long\n");
        return NULL;
    }

    FILE *file = fopen(config_path, "r");
    char line[PATH_MAX];
    char *result = NULL;
    if (file) {
        while (fgets(line, sizeof line, file)) {
            const char key[] = "XDG_PICTURES_DIR=";
            if (strncmp(line, key, sizeof key - 1) != 0)
                continue;
            char *value = line + sizeof key - 1;
            while (*value == ' ' || *value == '\t')
                value++;
            char *end = value + strcspn(value, "\r\n");
            *end = '\0';
            size_t length = strlen(value);
            if (length >= 2 && value[0] == '"' && value[length - 1] == '"') {
                value[length - 1] = '\0';
                value++;
            }
            char expanded[PATH_MAX];
            int expanded_length = -1;
            if (strncmp(value, "$HOME/", 6) == 0)
                expanded_length = snprintf(expanded, sizeof expanded,
                                           "%s/%s", home, value + 6);
            else if (strncmp(value, "${HOME}/", 8) == 0)
                expanded_length = snprintf(expanded, sizeof expanded,
                                           "%s/%s", home, value + 8);
            else if (value[0] == '~' && value[1] == '/')
                expanded_length = snprintf(expanded, sizeof expanded,
                                           "%s/%s", home, value + 2);
            else if (value[0] == '/')
                expanded_length = snprintf(expanded, sizeof expanded,
                                           "%s", value);
            else
                continue;
            if (expanded_length < 0 ||
                (size_t)expanded_length >= sizeof expanded) {
                fprintf(stderr, "galaxy-screenshot: Pictures path is too long\n");
                break;
            }
            result = strdup(expanded);
            break;
        }
        fclose(file);
    }
    if (result)
        return result;

    size_t home_length = strlen(home);
    if (home_length > PATH_MAX - sizeof "/Pictures") {
        fprintf(stderr, "galaxy-screenshot: Pictures path is too long\n");
        return NULL;
    }
    char *fallback = malloc(home_length + sizeof "/Pictures");
    if (!fallback) {
        perror("galaxy-screenshot: malloc");
        return NULL;
    }
    snprintf(fallback, home_length + sizeof "/Pictures", "%s/Pictures", home);
    return fallback;
}

static int ensure_directory(const char *path)
{
    char current[PATH_MAX];
    size_t length = strlen(path);
    if (!length || length >= sizeof current) {
        fprintf(stderr, "galaxy-screenshot: invalid Pictures directory path\n");
        return 0;
    }
    memcpy(current, path, length + 1);
    for (char *p = current + (current[0] == '/'); ; p++) {
        if (*p != '/' && *p != '\0')
            continue;
        char saved = *p;
        *p = '\0';
        if (current[0] && mkdir(current, 0755) != 0 && errno != EEXIST) {
            perror("galaxy-screenshot: mkdir");
            return 0;
        }
        if (current[0]) {
            struct stat st;
            if (stat(current, &st) != 0 || !S_ISDIR(st.st_mode)) {
                fprintf(stderr, "galaxy-screenshot: not a directory: %s\n",
                        current);
                return 0;
            }
        }
        *p = saved;
        if (!saved)
            break;
    }
    return 1;
}

static int reserve_output(const char *requested, char *path, size_t path_size)
{
    if (requested) {
        if (snprintf(path, path_size, "%s", requested) >= (int)path_size) {
            fprintf(stderr, "galaxy-screenshot: output path is too long\n");
            return -1;
        }
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd < 0)
            perror("galaxy-screenshot: create output file");
        return fd;
    }

    char *directory = pictures_directory();
    if (!directory)
        return -1;
    if (!ensure_directory(directory)) {
        free(directory);
        return -1;
    }
    time_t now = time(NULL);
    struct tm local;
    char date[16];
    if (!localtime_r(&now, &local) ||
        strftime(date, sizeof date, "%Y-%m-%d", &local) == 0) {
        fprintf(stderr, "galaxy-screenshot: cannot determine current date\n");
        free(directory);
        return -1;
    }

    for (unsigned int suffix = 0; suffix < 10000; suffix++) {
        int length = suffix == 0
            ? snprintf(path, path_size, "%s/%s.png", directory, date)
            : snprintf(path, path_size, "%s/%s-%u.png", directory, date,
                       suffix + 1);
        if (length < 0 || (size_t)length >= path_size) {
            fprintf(stderr, "galaxy-screenshot: output path is too long\n");
            free(directory);
            return -1;
        }
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd >= 0) {
            free(directory);
            return fd;
        }
        if (errno != EEXIST) {
            perror("galaxy-screenshot: create output file");
            free(directory);
            return -1;
        }
    }
    fprintf(stderr, "galaxy-screenshot: too many screenshots for today\n");
    free(directory);
    return -1;
}

static int save_capture(Display *display, int screen, Window target,
                        int whole_screen, const char *requested_path,
                        char *saved_path, size_t saved_path_size)
{
    int x = 0, y = 0;
    unsigned int width = (unsigned int)DisplayWidth(display, screen);
    unsigned int height = (unsigned int)DisplayHeight(display, screen);
    if (!whole_screen &&
        !capture_bounds(display, target, screen, &x, &y, &width, &height))
        return 0;

    XImage *image = XGetImage(display, RootWindow(display, screen),
                              x, y, width, height, AllPlanes, ZPixmap);
    if (!image) {
        fprintf(stderr, "galaxy-screenshot: could not read screen pixels\n");
        return 0;
    }
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)width, (int)height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "galaxy-screenshot: cannot create PNG image: %s\n",
                cairo_status_to_string(cairo_surface_status(surface)));
        cairo_surface_destroy(surface);
        XDestroyImage(image);
        return 0;
    }
    unsigned char *data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    Visual *visual = DefaultVisual(display, screen);
    for (unsigned int row = 0; row < height; row++) {
        uint32_t *pixels = (uint32_t *)(data + (size_t)row * stride);
        for (unsigned int column = 0; column < width; column++) {
            unsigned long pixel = XGetPixel(image, (int)column, (int)row);
            uint32_t red = (uint32_t)channel_value(pixel, visual->red_mask);
            uint32_t green = (uint32_t)channel_value(pixel, visual->green_mask);
            uint32_t blue = (uint32_t)channel_value(pixel, visual->blue_mask);
            pixels[column] = 0xff000000U | (red << 16) | (green << 8) | blue;
        }
    }
    XDestroyImage(image);
    cairo_surface_mark_dirty(surface);

    char path[PATH_MAX];
    int fd = reserve_output(requested_path, path, sizeof path);
    if (fd < 0) {
        cairo_surface_destroy(surface);
        return 0;
    }
    PngWriter writer = { .fd = fd };
    cairo_status_t status =
        cairo_surface_write_to_png_stream(surface, png_write, &writer);
    int close_status = close(fd);
    cairo_surface_destroy(surface);
    if (status != CAIRO_STATUS_SUCCESS || close_status != 0) {
        if (status != CAIRO_STATUS_SUCCESS)
            fprintf(stderr, "galaxy-screenshot: PNG write failed: %s\n",
                    cairo_status_to_string(status));
        else
            perror("galaxy-screenshot: close output file");
        unlink(path);
        return 0;
    }
    snprintf(saved_path, saved_path_size, "%s", path);
    return 1;
}

static void draw_label(cairo_t *cr, const char *text, double x, double y,
                       double size, int bold, double r, double g, double b)
{
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, text);
}

static void draw_button(cairo_t *cr, int x, int y, int width, int height,
                        const char *label, int selected)
{
    cairo_set_source_rgb(cr, selected ? 0.30 : 0.16,
                         selected ? 0.36 : 0.18,
                         selected ? 0.42 : 0.22);
    cairo_new_path(cr);
    cairo_rectangle(cr, x, y, width, height);
    cairo_fill(cr);
    draw_label(cr, label, x + 18, y + 32, 16, 1, 0.96, 0.94, 0.89);
}

static void draw_dialog(Display *display, Window window, int selected,
                        int finished, const char *message)
{
    cairo_surface_t *surface =
        cairo_xlib_surface_create(display, window, DefaultVisual(display,
        DefaultScreen(display)), DIALOG_W, DIALOG_H);
    cairo_t *cr = cairo_create(surface);
    cairo_set_source_rgb(cr, 0.09, 0.10, 0.12);
    cairo_paint(cr);
    draw_label(cr, finished ? "Screenshot saved" : "Take a screenshot",
               22, 34, 20, 1, 0.96, 0.94, 0.89);
    if (!finished) {
        draw_button(cr, 20, 58, 190, 52, "Whole screen", selected == 0);
        draw_button(cr, 230, 58, 190, 52, "Active window", selected == 1);
        draw_label(cr, "Tab or arrow keys to choose, Enter to capture, Esc to cancel",
                   20, 143, 12, 0, 0.72, 0.72, 0.70);
    } else {
        draw_label(cr, message, 22, 76, 13, 0, 0.82, 0.84, 0.82);
        draw_button(cr, 145, 105, 150, 48, "Close", 1);
    }
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    cairo_surface_destroy(surface);
    XFlush(display);
}

static int show_chooser(Display *display, int screen, Window target)
{
    int x = (DisplayWidth(display, screen) - DIALOG_W) / 2;
    int y = (DisplayHeight(display, screen) - DIALOG_H) / 2;
    Window window = XCreateSimpleWindow(display, RootWindow(display, screen),
                                        x, y, DIALOG_W, DIALOG_H, 1,
                                        BlackPixel(display, screen),
                                        BlackPixel(display, screen));
    XStoreName(display, window, "GalaxyShell Screenshot");
    XSelectInput(display, window, ExposureMask | ButtonPressMask | KeyPressMask);
    XSizeHints hints = { .flags = PMinSize | PMaxSize,
                         .min_width = DIALOG_W, .max_width = DIALOG_W,
                         .min_height = DIALOG_H, .max_height = DIALOG_H };
    XSetWMNormalHints(display, window, &hints);
    Atom delete_atom = XInternAtom(display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display, window, &delete_atom, 1);
    XMapRaised(display, window);

    int selected = 0, finished = 0, done = 0;
    char saved[PATH_MAX] = "";
    char message[PATH_MAX + 32] = "";
    while (!done) {
        XEvent event;
        XNextEvent(display, &event);
        if (event.type == Expose) {
            if (!event.xexpose.count)
                draw_dialog(display, window, selected, finished, message);
        } else if (event.type == ClientMessage &&
                   (Atom)event.xclient.data.l[0] == delete_atom) {
            done = 1;
        } else if (event.type == KeyPress) {
            KeySym key = XLookupKeysym(&event.xkey, 0);
            if (finished) {
                if (key == XK_Escape || key == XK_Return || key == XK_space)
                    done = 1;
                continue;
            }
            if (key == XK_Escape) {
                done = 1;
            } else if (key == XK_Tab || key == XK_Left || key == XK_Right ||
                       key == XK_Up || key == XK_Down) {
                selected = 1 - selected;
                draw_dialog(display, window, selected, finished, message);
            } else if (key == XK_1 || key == XK_2 ||
                       key == XK_Return || key == XK_KP_Enter) {
                if (key == XK_2)
                    selected = 1;
                else if (key == XK_1)
                    selected = 0;
                if (save_capture(display, screen, target, selected == 0, NULL,
                                 saved, sizeof saved)) {
                    snprintf(message, sizeof message, "%s", saved);
                    finished = 1;
                } else {
                    snprintf(message, sizeof message,
                             "Capture failed. Choose an option to try again.");
                }
                draw_dialog(display, window, selected, finished, message);
            }
        } else if (event.type == ButtonPress) {
            int bx = event.xbutton.x, by = event.xbutton.y;
            if (finished) {
                done = 1;
            } else if (by >= 58 && by < 110 && bx >= 20 && bx < 210) {
                selected = 0;
                if (save_capture(display, screen, target, 1, NULL,
                                 saved, sizeof saved)) {
                    snprintf(message, sizeof message, "%s", saved);
                    finished = 1;
                } else {
                    snprintf(message, sizeof message,
                             "Capture failed. Choose an option to try again.");
                }
                draw_dialog(display, window, selected, finished, message);
            } else if (by >= 58 && by < 110 && bx >= 230 && bx < 420) {
                selected = 1;
                if (save_capture(display, screen, target, 0, NULL,
                                 saved, sizeof saved)) {
                    snprintf(message, sizeof message, "%s", saved);
                    finished = 1;
                } else {
                    snprintf(message, sizeof message,
                             "Capture failed. Choose an option to try again.");
                }
                draw_dialog(display, window, selected, finished, message);
            } else if (finished) {
                done = 1;
            }
        }
    }
    XDestroyWindow(display, window);
    return finished ? 0 : 1;
}

int main(int argc, char **argv)
{
    int mode = -1;
    const char *output = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--whole-screen") == 0)
            mode = 0;
        else if (strcmp(argv[i], "--active-window") == 0)
            mode = 1;
        else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc)
            output = argv[++i];
        else if (strcmp(argv[i], "--help") == 0) {
            printf("Usage: galaxy-screenshot [--whole-screen|--active-window] "
                   "[--output FILE]\n");
            return 0;
        } else {
            fprintf(stderr, "galaxy-screenshot: unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    Display *display = XOpenDisplay(NULL);
    if (!display) {
        fprintf(stderr, "galaxy-screenshot: cannot open display\n");
        return 1;
    }
    int screen = DefaultScreen(display);
    Window target = active_window(display, screen);
    int result;
    if (mode < 0) {
        result = show_chooser(display, screen, target);
    } else {
        char saved[PATH_MAX];
        if (mode == 1 && !target) {
            fprintf(stderr, "galaxy-screenshot: no active window is available\n");
            result = 1;
        } else if (!save_capture(display, screen, target, mode == 0, output,
                                 saved, sizeof saved)) {
            result = 1;
        } else {
            puts(saved);
            result = 0;
        }
    }
    XCloseDisplay(display);
    return result;
}
