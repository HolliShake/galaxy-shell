/*
 * xwayland.c — the Xlib side of XWayland (Backend/).
 *
 * The shell keeps its X11-native pieces (the XEmbed tray host of
 * Applets/tray.c and the XSETTINGS manager the GTK tray applets read)
 * on a private Xlib connection to the wlroots XWayland server.  This
 * module owns that connection:
 *
 *   - backend_xwayland_connect() — called when XWayland becomes ready:
 *     opens the Display, publishes XSETTINGS (Net/ThemeName & friends
 *     from [gtk]/[icons], exactly what backend_x11.c did on X11) and
 *     hands the connection to the tray host (tray_reconnect)
 *   - backend_wayland_theme_init() — the session environment every
 *     shell-launched application inherits (GTK_THEME, XDG_DATA_DIRS,
 *     the ~/.config gtk symlinks, DISPLAY/WAYLAND_DISPLAY)
 *   - backend_wayland_xsettings_refresh() — live theme switch: a fresh
 *     XSETTINGS serial whenever the config generation moved, so the
 *     running GTK clients on XWayland re-read and follow
 *
 * With XWayland down every entry point is a graceful no-op.
 */
#include "galaxy/galaxy.h"
#include "galaxy/wayland_internal.h"
#include "galaxy/default_config_value.h"

#include <errno.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ================================================================== */
/* Small helpers (the backend_x11.c originals)                         */
/* ================================================================== */

static void warn(const char *fmt, const char *a, const char *b)
{
    fprintf(stderr, GALAXY_NAME ": ");
    fprintf(stderr, fmt, a, b);
    fputc('\n', stderr);
}

__attribute__((format(printf, 3, 4)))
static bool path_fmt(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n >= 0 && (size_t)n < size;
}

static void env_prepend_path(const char *name, const char *prefix,
                             const char *fallback)
{
    const char *existing = getenv(name);
    if (!existing || !*existing)
        existing = fallback;
    char value[4096];
    if (!path_fmt(value, sizeof value, "%s%s%s", prefix,
                  existing && *existing ? ":" : "",
                  existing ? existing : "")) {
        warn("%s search path is too long", name, nullptr);
        return;
    }
    if (setenv(name, value, 1) != 0)
        warn("could not set %s", name, nullptr);
}

/* ================================================================== */
/* XSETTINGS manager (the X11 protocol, on the XWayland display)       */
/* ================================================================== */

static Window xsettings_window;

/* Growable, bounds-checked output buffer for the settings blob. */
typedef struct {
    unsigned char *data;
    size_t len, cap;
    bool little_endian;
    bool ok;
    uint32_t count;
} XsBuf;

static void xs_put_u16(unsigned char *dst, uint16_t value, bool le)
{
    if (le) {
        dst[0] = (unsigned char)value;
        dst[1] = (unsigned char)(value >> 8);
    } else {
        dst[0] = (unsigned char)(value >> 8);
        dst[1] = (unsigned char)value;
    }
}

static void xs_put_u32(unsigned char *dst, uint32_t value, bool le)
{
    for (unsigned i = 0; i < 4; i++) {
        unsigned shift = le ? i * 8 : (3 - i) * 8;
        dst[i] = (unsigned char)(value >> shift);
    }
}

static bool xs_reserve(XsBuf *b, size_t extra)
{
    if (!b->ok)
        return false;
    if (b->len + extra <= b->cap)
        return true;
    size_t cap = b->cap ? b->cap : 128;
    while (cap < b->len + extra)
        cap *= 2;
    unsigned char *p = realloc(b->data, cap);
    if (!p) {
        b->ok = false;
        return false;
    }
    memset(p + b->cap, 0, cap - b->cap);
    b->data = p;
    b->cap = cap;
    return true;
}

static void xs_u16(XsBuf *b, uint16_t v)
{
    if (xs_reserve(b, 2)) {
        xs_put_u16(b->data + b->len, v, b->little_endian);
        b->len += 2;
    }
}

static void xs_u32(XsBuf *b, uint32_t v)
{
    if (xs_reserve(b, 4)) {
        xs_put_u32(b->data + b->len, v, b->little_endian);
        b->len += 4;
    }
}

static void xs_bytes_padded(XsBuf *b, const char *s, size_t n)
{
    size_t padded = (n + 3u) & ~(size_t)3u;
    if (xs_reserve(b, padded)) {
        memcpy(b->data + b->len, s, n);
        b->len += padded;
    }
}

static void xs_begin(XsBuf *b)
{
    const uint16_t probe = 1;
    *b = (XsBuf){ .ok = true,
                  .little_endian = *(const unsigned char *)&probe == 1 };
    if (!xs_reserve(b, 12))
        return;
    b->data[0] = b->little_endian ? 0 : 1;   /* byte order */
    b->len = 4;                              /* 3 pad bytes */
    xs_u32(b, 1);                            /* serial */
    xs_u32(b, 0);                            /* N_SETTINGS, patched later */
}

static void xs_setting_header(XsBuf *b, uint8_t type, const char *name)
{
    size_t name_len = strlen(name);
    if (name_len > UINT16_MAX) {
        b->ok = false;
        return;
    }
    if (xs_reserve(b, 2)) {
        b->data[b->len] = type;
        b->data[b->len + 1] = 0;
        b->len += 2;
    }
    xs_u16(b, (uint16_t)name_len);
    xs_bytes_padded(b, name, name_len);
    xs_u32(b, 1);                            /* last-change serial */
    b->count++;
}

static void xs_string(XsBuf *b, const char *name, const char *value)
{
    xs_setting_header(b, 1, name);
    size_t n = strlen(value);
    xs_u32(b, (uint32_t)n);
    xs_bytes_padded(b, value, n);
}

static bool xs_finish(XsBuf *b)
{
    if (!b->ok)
        return false;
    xs_put_u32(b->data + 8, b->count, b->little_endian);
    return true;
}

/* A real server timestamp (ICCCM wants one for selection ownership):
 * a zero-length property append generates a PropertyNotify. */
static Time x11_server_time(Window w)
{
    Atom atom = XInternAtom(dpy, "_GALAXY_TIMESTAMP", False);
    XSelectInput(dpy, w, PropertyChangeMask);
    XChangeProperty(dpy, w, atom, XA_STRING, 8, PropModeAppend, nullptr, 0);
    XEvent ev;
    XWindowEvent(dpy, w, PropertyChangeMask, &ev);
    XSelectInput(dpy, w, NoEventMask);
    return ev.xproperty.time;
}

static void xsettings_publish(void);

static void xsettings_init(void)
{
    char selection_name[32];
    snprintf(selection_name, sizeof selection_name, "_XSETTINGS_S%d",
             nscreen);
    Atom selection = XInternAtom(dpy, selection_name, False);
    if (XGetSelectionOwner(dpy, selection) != None) {
        warn("XSETTINGS manager already active; leaving it in control",
             nullptr, nullptr);
        return;
    }

    xsettings_window = XCreateSimpleWindow(dpy, root, -1, -1, 1, 1, 0, 0, 0);
    if (!xsettings_window) {
        warn("could not create the XSETTINGS window", nullptr, nullptr);
        return;
    }

    Time now = x11_server_time(xsettings_window);
    XSetSelectionOwner(dpy, selection, xsettings_window, now);
    XSync(dpy, False);
    if (XGetSelectionOwner(dpy, selection) != xsettings_window) {
        warn("could not become the XSETTINGS manager", nullptr, nullptr);
        XDestroyWindow(dpy, xsettings_window);
        xsettings_window = None;
        return;
    }

    xsettings_publish();               /* the current config's settings */

    XEvent announce = { 0 };
    announce.xclient.type = ClientMessage;
    announce.xclient.window = root;
    announce.xclient.message_type = XInternAtom(dpy, "MANAGER", False);
    announce.xclient.format = 32;
    announce.xclient.data.l[0] = (long)now;
    announce.xclient.data.l[1] = (long)selection;
    announce.xclient.data.l[2] = (long)xsettings_window;
    XSendEvent(dpy, root, False, StructureNotifyMask, &announce);
    XFlush(dpy);
}

/*
 * xsettings_publish() — (re)build the settings blob and install it on
 * the manager window.  The values come from the CONFIG (not compile-
 * time defaults) so [gtk] theme / [icons] theme reach every GTK
 * client through the one channel GTK actually watches.
 */
static void xsettings_publish(void)
{
    if (!xsettings_window)
        return;

    static uint32_t serial = 0;
    serial++;                  /* running clients re-read on the change */

    const char *gtk_theme = cfg_str("gtk.theme", DEFAULT_CONFIG_GTK_THEME);
    const char *icons_theme = cfg_str("icons.theme",
                                      DEFAULT_CONFIG_ICONS_THEME);

    XsBuf buf;
    xs_begin(&buf);
    if (!buf.ok || !buf.data)
        return;                          /* allocation failed: skip this one */
    xs_put_u32(buf.data + 4, serial, buf.little_endian);
    xs_string(&buf, "Net/ThemeName", gtk_theme);
    xs_string(&buf, "Net/IconThemeName", icons_theme);
    xs_string(&buf, "Gtk/CursorThemeName", DEFAULT_CONFIG_CURSOR_THEME);
    if (!xs_finish(&buf)) {
        warn("could not build XSETTINGS data", nullptr, nullptr);
        free(buf.data);
        return;
    }
    Atom property = XInternAtom(dpy, "_XSETTINGS_SETTINGS", False);
    XChangeProperty(dpy, xsettings_window, property, property, 8,
                    PropModeReplace, buf.data, (int)buf.len);
    free(buf.data);
    XFlush(dpy);
}

/* ================================================================== */
/* GTK theme files and the session environment                         */
/* ================================================================== */

static void gtk_theme_link(const char *destination, const char *source)
{
    struct stat st;
    if (lstat(destination, &st) == 0) {
        if (!S_ISLNK(st.st_mode)) {
            warn("%s exists and is not a symlink; leaving it unchanged",
                 destination, nullptr);
            return;
        }
        char target[1024];
        ssize_t length = readlink(destination, target, sizeof target - 1);
        if (length < 0)
            return;
        target[length] = '\0';
        if (strcmp(target, source) == 0)
            return;                         /* already correct */
        if (strncmp(target, GALAXY_DATA_DIR "/themes/",
                    strlen(GALAXY_DATA_DIR "/themes/")) != 0) {
            warn("%s is a symlink we do not own; leaving it unchanged",
                 destination, nullptr);
            return;
        }
        if (unlink(destination) != 0)
            return;
    } else if (errno != ENOENT) {
        return;
    }
    if (symlink(source, destination) != 0 && errno != EEXIST)
        fprintf(stderr, GALAXY_NAME
                ": could not activate GTK theme file %s: %s\n",
                destination, strerror(errno));
}

static void theme_link_file(const char *config_dir, const char *subdir,
                            const char *src_name, const char *dest_name,
                            bool optional)
{
    char source[1200], destination[1300];
    if (!path_fmt(source, sizeof source, "%s/themes/%s/%s/%s",
                  GALAXY_DATA_DIR, DEFAULT_CONFIG_GTK_THEME, subdir,
                  src_name) ||
        !path_fmt(destination, sizeof destination, "%s/%s", config_dir,
                  dest_name)) {
        warn("GTK theme path is too long (%s)", src_name, nullptr);
        return;
    }
    struct stat st;
    if (lstat(source, &st) != 0) {
        if (!optional || errno != ENOENT)
            fprintf(stderr, GALAXY_NAME
                    ": GTK theme resource is unavailable at %s: %s\n",
                    source, strerror(errno));
        return;
    }
    gtk_theme_link(destination, source);
}

static bool ensure_dir(const char *path)
{
    return mkdir(path, 0755) == 0 || errno == EEXIST;
}

static void gtk_theme_files_init(void)
{
    const char *config_home = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char config_root[1024], gtk3[1152], gtk4[1152];
    bool ok;
    if (config_home && *config_home == '/')
        ok = path_fmt(config_root, sizeof config_root, "%s", config_home);
    else if (home && *home)
        ok = path_fmt(config_root, sizeof config_root, "%s/.config", home);
    else
        return;
    if (!ok || !ensure_dir(config_root))
        return;

    if (path_fmt(gtk3, sizeof gtk3, "%s/gtk-3.0", config_root) &&
        ensure_dir(gtk3)) {
        theme_link_file(gtk3, "gtk-3.0", "gtk.css", "gtk.css", false);
        theme_link_file(gtk3, "gtk-3.0", "gtk-dark.css", "gtk-dark.css",
                        false);
    }

    if (path_fmt(gtk4, sizeof gtk4, "%s/gtk-4.0", config_root) &&
        ensure_dir(gtk4)) {
        theme_link_file(gtk4, "gtk-4.0", "gtk-dark.css", "gtk-dark.css",
                        true);
        theme_link_file(gtk4, "gtk-4.0", "assets", "assets", true);
        char gtk4_css[1200];
        struct stat css_stat;
        bool copied_override =
            path_fmt(gtk4_css, sizeof gtk4_css, "%s/gtk.css", gtk4) &&
            lstat(gtk4_css, &css_stat) == 0 && S_ISREG(css_stat.st_mode);
        if (!copied_override)
            theme_link_file(gtk4, "gtk-4.0", "adwaita-gtk4-override.css",
                            "gtk.css", false);
    }
}

/*
 * session_theme_env() — the session environment every shell-launched
 * application inherits.  Runs AFTER config_load(): the exported GTK
 * theme is the CONFIGURED one, which is also what the XSETTINGS
 * publication says — one source of truth, the config.
 */
static void session_theme_env(void)
{
    const char *gtk_theme = cfg_str("gtk.theme", DEFAULT_CONFIG_GTK_THEME);
    setenv("XCURSOR_THEME", DEFAULT_CONFIG_CURSOR_THEME, 1);
    setenv("GTK_THEME", gtk_theme, 1);

    env_prepend_path("XDG_DATA_DIRS", GALAXY_DATA_DIR,
                     "/usr/local/share:/usr/share");

    char gtk2_rc[1024];
    if (path_fmt(gtk2_rc, sizeof gtk2_rc, "%s/themes/%s/gtk-2.0/gtkrc",
                 GALAXY_DATA_DIR, DEFAULT_CONFIG_GTK_THEME))
        setenv("GTK2_RC_FILES", gtk2_rc, 1);

    gtk_theme_files_init();

    env_prepend_path("XCURSOR_PATH", GALAXY_DATA_DIR "/icons",
                     "/usr/share/icons:/usr/local/share/icons:"
                     "/usr/X11R6/lib/X11/icons");
}

/* ================================================================== */
/* The connection                                                      */
/* ================================================================== */

/*
 * backend_xwayland_connect() — XWayland became ready (Backend/
 * backend_wayland.c's ready listener).  Opens the shell's own Xlib
 * Display on it, publishes XSETTINGS for the GTK tray applets, makes
 * sure children inherit DISPLAY, and starts the deferred tray host.
 */
void backend_xwayland_connect(void)
{
    if (dpy)
        return;                          /* already connected        */
    const char *display = galaxy_xwayland_display();
    if (!display || !*display)
        return;

    dpy = XOpenDisplay(display);
    if (!dpy) {
        fprintf(stderr, GALAXY_NAME
                ": XWayland is up but the display %s refused a connection\n",
                display);
        return;
    }
    nscreen = DefaultScreen(dpy);
    root = RootWindow(dpy, nscreen);

    /* children (tray applets, the launcher's apps) speak to XWayland */
    setenv("DISPLAY", display, 1);

    xsettings_init();
    tray_reconnect();          /* the tray host deferred until now       */
}

/*
 * backend_wayland_theme_init() — main() calls this once, right after
 * config_load().  The session environment needs no X connection; the
 * XSETTINGS publication waits for XWayland's ready callback.
 */
void backend_wayland_theme_init(void)
{
    session_theme_env();
}

/*
 * backend_wayland_xsettings_refresh() — live theme switch: when the
 * config generation moved (Settings GUI save, SIGHUP reload),
 * re-publish the XSETTINGS blob with a fresh serial; the
 * PropertyNotify on the manager window makes every running GTK client
 * on XWayland re-read Net/ThemeName and follow the new theme without
 * a restart.  Cheap when nothing changed: one integer compare.
 */
void backend_wayland_xsettings_refresh(void)
{
    static unsigned published_gen = 0;
    if (!dpy || !xsettings_window)
        return;                         /* XWayland down / no manager */
    if (published_gen == config_generation())
        return;
    published_gen = config_generation();
    xsettings_publish();
}
