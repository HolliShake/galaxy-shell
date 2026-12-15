/*
 * backend_x11.c — the X11 implementation of the backend contract
 * (Backend/, see Include/galaxy/backend.h and Docs/BACKEND.md).
 *
 * This is where the X11 lives so the UI modules do not have to:
 *   - connection: opens the display, claims the globals (dpy, root,
 *     sw/sh, the 32-bit ARGB visual) and installs the vtable
 *   - event translation: XEvent -> GalaxyEvent (pointer, key with
 *     keysym + unicode, window lifecycle, expose, output changes)
 *   - surfaces: the one XCreateWindow path every shell surface goes
 *     through (override-redirect, ARGB glass when compositing)
 *   - grabs: lock-tolerant key/button grabs (lock masks are derived
 *     from the server's modifier map), keyboard/pointer grabs
 *   - outputs: RandR monitor enumeration (XRRGetMonitors)
 *   - window list / workspaces: delegates to Window/ (the WM core)
 *   - idle: the XScreenSaver extension's idle counter, dlopened at
 *     runtime exactly like the compositor dlopens Xcomposite, so no
 *     build-time dependency appears
 *
 * The WM (Window/), the compositor (Compositor/) and the taskbar
 * (Taskbar/) remain native X11 consumers — they receive the raw
 * XEvent alongside the neutral one, because they manage the very
 * objects the backend abstracts (see Docs/BACKEND.md for the seam
 * map).
 */
#include "galaxy/galaxy.h"
#include "galaxy/backend.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/shape.h>
#include <X11/extensions/sync.h>

#ifndef GALAXY_DATA_DIR
#define GALAXY_DATA_DIR "/usr/local/share"
#endif

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void warn(const char *fmt, const char *a, const char *b)
{
    fprintf(stderr, GALAXY_NAME ": ");
    fprintf(stderr, fmt, a, b);
    fputc('\n', stderr);
}

/* Format into buf; false when the result was truncated or failed. */
static bool path_fmt(char *buf, size_t size, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static bool path_fmt(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n >= 0 && (size_t)n < size;
}

/*
 * Prepend <prefix> to the colon-separated list in environment variable
 * <name>; when the variable is unset or empty, use <fallback> as the
 * existing list.
 */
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

/* ------------------------------------------------------------------ */
/* Cursors                                                             */
/* ------------------------------------------------------------------ */

static struct {
    void *lib;
    bool tried;
    Cursor (*load_cursor)(Display *, const char *);
    Bool (*set_theme)(Display *, const char *);
} xcursor;

#define CURSOR_CACHE_MAX 32
static struct {
    char name[48];
    unsigned fallback;
    Cursor cursor;
} cursor_cache[CURSOR_CACHE_MAX];
static size_t cursor_cache_count;

static void xcursor_resolve(void)
{
    if (xcursor.tried)
        return;
    xcursor.tried = true;
    xcursor.lib = dlopen("libXcursor.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!xcursor.lib)
        return;
    xcursor.load_cursor = (Cursor (*)(Display *, const char *))
        dlsym(xcursor.lib, "XcursorLibraryLoadCursor");
    xcursor.set_theme = (Bool (*)(Display *, const char *))
        dlsym(xcursor.lib, "XcursorSetTheme");
    /* Tell libXcursor the theme directly instead of relying on the
     * environment / X resources being consulted in the order we hope. */
    if (xcursor.set_theme)
        xcursor.set_theme(dpy, DEFAULT_CONFIG_CURSOR_THEME);
}

Cursor galaxy_cursor(const char *name, unsigned fallback_shape)
{
    if (!name)
        name = "";
    for (size_t i = 0; i < cursor_cache_count; i++)
        if (cursor_cache[i].fallback == fallback_shape &&
            strcmp(cursor_cache[i].name, name) == 0)
            return cursor_cache[i].cursor;

    xcursor_resolve();
    Cursor cursor = xcursor.load_cursor && *name
        ? xcursor.load_cursor(dpy, name)
        : None;
    if (cursor == None)
        cursor = XCreateFontCursor(dpy, fallback_shape);

    if (cursor_cache_count < CURSOR_CACHE_MAX &&
        strlen(name) < sizeof cursor_cache[0].name) {
        strcpy(cursor_cache[cursor_cache_count].name, name);
        cursor_cache[cursor_cache_count].fallback = fallback_shape;
        cursor_cache[cursor_cache_count].cursor = cursor;
        cursor_cache_count++;
    }
    return cursor;
}

/* ------------------------------------------------------------------ */
/* XSETTINGS manager                                                   */
/* ------------------------------------------------------------------ */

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

/* Make room for <extra> more bytes; new memory is zeroed so padding
 * bytes only need len to advance. */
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

/*
 * backend_x11_timestamp() — public wrapper: a fresh server timestamp
 * for input-focus and grab-adjacent requests from other modules (the
 * lock screen sets the input focus when it engages).  Never fails
 * worse than CurrentTime.
 */
GalaxyTime backend_x11_timestamp(void)
{
    static Window stamp_window = None;
    if (stamp_window == None)
        stamp_window = XCreateSimpleWindow(dpy, root, -1, -1, 1, 1, 0, 0, 0);
    if (stamp_window == None)
        return CurrentTime;
    return x11_server_time(stamp_window);
}

static void xsettings_publish(void);      /* defined right below init */

static void x11_xsettings_init(void)
{
    char selection_name[32];
    snprintf(selection_name, sizeof selection_name, "_XSETTINGS_S%d", nscreen);
    Atom selection = XInternAtom(dpy, selection_name, False);
    if (XGetSelectionOwner(dpy, selection) != None) {
        warn("XSETTINGS manager already active; leaving it in control",
             nullptr, nullptr);
        return;
    }

    xsettings_window = XCreateSimpleWindow(dpy, root, -1, -1, 1, 1, 0, 0, 0);
    if (xsettings_window == None) {
        warn("could not create XSETTINGS window", nullptr, nullptr);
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
 * time defaults) so [gtk] theme / [icons] theme reach every GTK client
 * through the one channel GTK actually watches; the first publication
 * happens in backend_x11_theme_init() (after config_load()) and every
 * later one — with a fresh serial, so running clients re-read — from
 * backend_x11_xsettings_refresh() when the config generation moves.
 */
static void xsettings_publish(void)
{
    if (xsettings_window == None)
        return;

    /* the serial lives at bytes 4..8 of the header; each publication
     * bumps it so running GTK clients notice the PropertyNotify and
     * re-read the blob (that is how a live theme switch lands) */
    static uint32_t serial = 0;
    serial++;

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
    XFlush(dpy);          /* the PropertyNotify on the manager window is
                            * what makes running clients re-read the blob */
}

/* ------------------------------------------------------------------ */
/* GTK theme files and session environment                             */
/* ------------------------------------------------------------------ */

/*
 * Point <destination> at <source>.  Only ever replaces a symlink that
 * we own (one that already points into our themes directory); a user's
 * own file, directory or foreign symlink is left untouched.
 */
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

/*
 * Link <config_dir>/<dest_name> -> <data>/themes/<theme>/<subdir>/<src_name>.
 * A missing source is reported unless <optional>.
 */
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

static void x11_gtk_theme_init(void)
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
        /* The login launcher copies this override; keep a link fallback for
         * direct GalaxyShell starts where no session copy exists yet. */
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
 * x11_session_theme_init() — the session environment every shell-
 * launched application inherits.  Runs AFTER config_load() (it is
 * called from backend_x11_theme_init()): the exported GTK theme is the
 * CONFIGURED one ([gtk] theme), which is also what the XSETTINGS
 * publication below says — one source of truth, the config.  No X
 * connection is needed, but the shell's own env is what the launcher
 * and the tray applets inherit, so it runs before any child is born.
 */
static void x11_session_theme_init(void)
{
    const char *gtk_theme = cfg_str("gtk.theme", DEFAULT_CONFIG_GTK_THEME);
    setenv("XCURSOR_THEME", DEFAULT_CONFIG_CURSOR_THEME, 1);
    setenv("GTK_THEME", gtk_theme, 1);

    /* GTK3/4 find themes through XDG_DATA_DIRS (<dir>/themes) */
    env_prepend_path("XDG_DATA_DIRS", GALAXY_DATA_DIR,
                     "/usr/local/share:/usr/share");

    char gtk2_rc[1024];
    if (path_fmt(gtk2_rc, sizeof gtk2_rc, "%s/themes/%s/gtk-2.0/gtkrc",
                 GALAXY_DATA_DIR, DEFAULT_CONFIG_GTK_THEME))
        setenv("GTK2_RC_FILES", gtk2_rc, 1);

    x11_gtk_theme_init();

    env_prepend_path("XCURSOR_PATH", GALAXY_DATA_DIR "/icons",
                     "/usr/share/icons:/usr/local/share/icons:"
                     "/usr/X11R6/lib/X11/icons");
}

/* ------------------------------------------------------------------ */
/* Lock modifiers                                                      */
/* ------------------------------------------------------------------ */

/*
 * The modifier combinations every binding must tolerate.  Caps is
 * LockMask; NumLock and ScrollLock are looked up in the server's
 * modifier map instead of assuming Mod2/Mod5 (Mod5 is usually
 * AltGr/Level3 and ScrollLock is often Mod3 or unmapped).
 */
static unsigned lock_combos[8] = { 0 };
static size_t lock_combo_count = 1;

static unsigned modmask_for_keysym(KeySym sym, const XModifierKeymap *map)
{
    KeyCode kc = XKeysymToKeycode(dpy, sym);
    if (!kc || !map)
        return 0;
    for (int mod = 0; mod < 8; mod++)
        for (int k = 0; k < map->max_keypermod; k++)
            if (map->modifiermap[mod * map->max_keypermod + k] == kc)
                return 1u << mod;
    return 0;
}

static void x11_lock_init(void);
static void x11_idle_init(void);

static void x11_lock_init(void)
{
    XModifierKeymap *map = XGetModifierMapping(dpy);
    unsigned candidates[3] = {
        LockMask,        modmask_for_keysym(XK_Num_Lock, map),
        modmask_for_keysym(XK_Scroll_Lock, map),
    };
    if (map)
        XFreeModifiermap(map);
    else
        candidates[1] = Mod2Mask;           /* conventional fallback */

    unsigned masks[3];
    size_t n = 0;
    for (size_t i = 0; i < 3; i++) {
        if (!candidates[i])
            continue;
        bool dup = false;
        for (size_t j = 0; j < n; j++)
            dup |= masks[j] == candidates[i];
        if (!dup)
            masks[n++] = candidates[i];
    }

    lock_combo_count = (size_t)1 << n;
    for (size_t combo = 0; combo < lock_combo_count; combo++) {
        unsigned m = 0;
        for (size_t bit = 0; bit < n; bit++)
            if (combo & ((size_t)1 << bit))
                m |= masks[bit];
        lock_combos[combo] = m;
    }
}

/* ------------------------------------------------------------------ */
/* Connection                                                          */
/* ------------------------------------------------------------------ */

static bool x11_connect(void)
{
    dpy = XOpenDisplay(nullptr);
    if (!dpy)
        return false;
    nscreen = DefaultScreen(dpy);
    root = RootWindow(dpy, nscreen);
    sw = DisplayWidth(dpy, nscreen);
    sh = DisplayHeight(dpy, nscreen);
    x11_lock_init();
    x11_idle_init();      /* IDLETIME first; XScreenSaver fallback */
    /* the XSETTINGS manager claim also moved to backend_x11_theme_init():
     * its publication carries the configured [gtk]/[icons] themes, and
     * the config is only read after the display is open */

    /* 32-bit ARGB visual for glass surfaces when a compositor is up */
    XVisualInfo vinfo;
    if (XMatchVisualInfo(dpy, nscreen, 32, TrueColor, &vinfo)) {
        g_have_argb = true;
        g_argb_visual = vinfo.visual;
        g_argb_cmap = XCreateColormap(dpy, root, vinfo.visual, AllocNone);
    }
    return true;
}

static void x11_disconnect(void)
{
    if (dpy) {
        if (xsettings_window != None) {
            XDestroyWindow(dpy, xsettings_window);
            xsettings_window = None;
        }
        XCloseDisplay(dpy);
    }
    dpy = nullptr;
    cursor_cache_count = 0;          /* cursors died with the display */
    if (xcursor.lib)
        dlclose(xcursor.lib);
    xcursor.lib = nullptr;
    xcursor.load_cursor = nullptr;
    xcursor.set_theme = nullptr;
    xcursor.tried = false;
}

static int x11_fd(void)
{
    return dpy ? ConnectionNumber(dpy) : -1;
}

/* ------------------------------------------------------------------ */
/* Event translation                                                   */
/* ------------------------------------------------------------------ */

static bool x11_pending(void)
{
    return XPending(dpy) > 0;
}

static bool x11_next(void *native_event)
{
    XNextEvent(dpy, native_event);
    return true;
}

/* Translate the native modifier mask (identical bits on X11 — see the
 * GMOD_* contract) and fill a GalaxyPointerEvent from a button or
 * motion event. */
static void fill_pointer(GalaxyPointerEvent *p, Window window, int x, int y,
                         int rx, int ry, unsigned button, unsigned state)
{
    *p = (GalaxyPointerEvent){
        .window = window, .x = x, .y = y, .root_x = rx, .root_y = ry,
        .button = button, .modifiers = state,
    };
}

/* Keysym -> Unicode for the ranges that matter for text entry:
 * Latin-1, direct-Unicode keysyms (0x01000000 | cp) and keypad digits. */
static uint32_t keysym_to_unicode(KeySym ks)
{
    if (ks >= 0x20 && ks <= 0x7e)
        return (uint32_t)ks;
    if (ks >= 0xa0 && ks <= 0xff)
        return (uint32_t)ks;
    if ((ks & 0xff000000UL) == 0x01000000UL)
        return (uint32_t)(ks & 0x00ffffffUL);
    if (ks >= XK_KP_0 && ks <= XK_KP_9)
        return (uint32_t)('0' + (ks - XK_KP_0));
    switch (ks) {
    case XK_KP_Add:      return '+';
    case XK_KP_Subtract: return '-';
    case XK_KP_Multiply: return '*';
    case XK_KP_Divide:   return '/';
    case XK_KP_Decimal:  return '.';
    case XK_KP_Space:    return ' ';
    case XK_KP_Equal:    return '=';
    default:             return 0;
    }
}

static bool x11_translate(const void *native_event, GalaxyEvent *out)
{
    const XEvent *e = native_event;
    *out = (GalaxyEvent){ .type = GEV_NONE, .window = e->xany.window };
    switch (e->type) {
    case ButtonPress:
    case ButtonRelease:
        out->type = e->type == ButtonPress ? GEV_POINTER_PRESS
                                           : GEV_POINTER_RELEASE;
        fill_pointer(&out->u.pointer, e->xbutton.window, e->xbutton.x,
                     e->xbutton.y, e->xbutton.x_root, e->xbutton.y_root,
                     e->xbutton.button, e->xbutton.state);
        return true;
    case MotionNotify:
        out->type = GEV_POINTER_MOTION;
        fill_pointer(&out->u.pointer, e->xmotion.window, e->xmotion.x,
                     e->xmotion.y, e->xmotion.x_root, e->xmotion.y_root,
                     0, e->xmotion.state);
        return true;
    case EnterNotify:
        out->type = GEV_POINTER_ENTER;
        fill_pointer(&out->u.pointer, e->xcrossing.window, e->xcrossing.x,
                     e->xcrossing.y, e->xcrossing.x_root, e->xcrossing.y_root,
                     0, e->xcrossing.state);
        return true;
    case LeaveNotify:
        out->type = GEV_POINTER_LEAVE;
        fill_pointer(&out->u.pointer, e->xcrossing.window, e->xcrossing.x,
                     e->xcrossing.y, e->xcrossing.x_root, e->xcrossing.y_root,
                     0, e->xcrossing.state);
        return true;
    case KeyPress:
    case KeyRelease: {
        out->type = e->type == KeyPress ? GEV_KEY_PRESS : GEV_KEY_RELEASE;
        XKeyEvent k = e->xkey;             /* Xlib wants a mutable copy */
        char buf[16];
        KeySym lookup = NoSymbol;
        int len = XLookupString(&k, buf, sizeof buf - 1, &lookup, nullptr);

        uint32_t unicode = 0;
        if (!(k.state & ControlMask)) {
            unicode = keysym_to_unicode(lookup);
            if (!unicode && len == 1 && (unsigned char)buf[0] >= 32 &&
                (unsigned char)buf[0] != 127)
                unicode = (unsigned char)buf[0];
        }
        out->u.key = (GalaxyKeyEvent){
            .window = k.window,
            .keysym = (uint32_t)XLookupKeysym(&k,
                                              (k.state & ShiftMask) ? 1 : 0),
            .unicode = unicode,
            .modifiers = k.state,
        };
        return true;
    }
    case Expose:
        out->type = GEV_EXPOSE;
        out->u.expose = (GalaxyRect){ .x = e->xexpose.x, .y = e->xexpose.y,
                                      .width = e->xexpose.width,
                                      .height = e->xexpose.height };
        return true;
    case MapNotify:
        out->type = GEV_WINDOW_MAP;
        out->u.window = e->xmap.window;
        return true;
    case UnmapNotify:
        out->type = GEV_WINDOW_UNMAP;
        out->u.window = e->xunmap.window;
        return true;
    case DestroyNotify:
        out->type = GEV_WINDOW_DESTROY;
        out->u.window = e->xdestroywindow.window;
        return true;
    case ConfigureNotify:
        out->type = GEV_WINDOW_CONFIGURE;
        /* xany.window is the *parent* for substructure events; name
         * the window that was actually reconfigured. */
        out->window = e->xconfigure.window;
        out->u.configure = (GalaxyRect){ .x = e->xconfigure.x,
                                         .y = e->xconfigure.y,
                                         .width = e->xconfigure.width,
                                         .height = e->xconfigure.height };
        return true;
    default:
        /* RandR output changes surface through the compositor's event
         * base (Compositor/compositor.c owns the RandR select); the
         * neutral loop learns about them via GEV_OUTPUT_CHANGE emitted
         * there.  Everything else (focus tracking is pointer-driven
         * in this WM) has no neutral meaning. */
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* Surfaces                                                            */
/* ------------------------------------------------------------------ */

/*
 * backend_surface_create() — the one window-creation path for shell
 * surfaces.  Glass surfaces get the 32-bit ARGB visual when a
 * compositor is running and the server has one; the software path
 * inherits the screen visual so translucency is flattened (the same
 * policy the modules' inline code applied before this moved here).
 */
GWindow backend_surface_create(const GalaxySurfaceDesc *desc)
{
    XSetWindowAttributes attrs = { 0 };
    if (desc->events & GEM_EXPOSE)      attrs.event_mask |= ExposureMask;
    if (desc->events & GEM_PRESS)       attrs.event_mask |= ButtonPressMask;
    if (desc->events & GEM_RELEASE)     attrs.event_mask |= ButtonReleaseMask;
    if (desc->events & GEM_MOTION)      attrs.event_mask |= PointerMotionMask;
    if (desc->events & GEM_LEAVE)       attrs.event_mask |= LeaveWindowMask;
    if (desc->events & GEM_ENTER)       attrs.event_mask |= EnterWindowMask;
    if (desc->events & GEM_KEY_PRESS)   attrs.event_mask |= KeyPressMask;
    if (desc->events & GEM_KEY_RELEASE) attrs.event_mask |= KeyReleaseMask;
    attrs.background_pixmap = None;
    attrs.override_redirect = desc->unmanaged ? True : False;

    if (desc->glass && g_composite && g_have_argb) {
        attrs.colormap = g_argb_cmap;
        attrs.border_pixel = 0;
        return XCreateWindow(dpy, root, desc->x, desc->y,
                             (unsigned)desc->width, (unsigned)desc->height, 0,
                             32, InputOutput, g_argb_visual,
                             CWEventMask | CWBackPixmap | CWOverrideRedirect |
                             CWColormap | CWBorderPixel, &attrs);
    }
    return XCreateWindow(dpy, root, desc->x, desc->y,
                         (unsigned)desc->width, (unsigned)desc->height, 0,
                         CopyFromParent, InputOutput, CopyFromParent,
                         CWEventMask | CWBackPixmap | CWOverrideRedirect,
                         &attrs);
}

void backend_surface_configure(GWindow w, int x, int y, int wd, int ht)
{
    XMoveResizeWindow(dpy, w, x, y, (unsigned)wd, (unsigned)ht);
}

void backend_surface_move(GWindow w, int x, int y)
{
    XMoveWindow(dpy, w, x, y);
}

void backend_surface_map(GWindow w)      { XMapWindow(dpy, w); }
void backend_surface_unmap(GWindow w)    { XUnmapWindow(dpy, w); }
void backend_surface_raise(GWindow w)    { XRaiseWindow(dpy, w); }

void backend_surface_destroy(GWindow w)
{
    XDestroyWindow(dpy, w);
}

void backend_surface_input_region(GWindow w, const GalaxyRect *rects,
                                  int count)
{
    /* XShape input region: an empty set makes the surface
     * click-through (scrim / wallpaper pattern); rectangles restrict
     * input to where the surface actually has content. */
    if (!rects || count <= 0) {
        XShapeCombineRectangles(dpy, w, ShapeInput, 0, 0,
                                nullptr, 0, ShapeSet, Unsorted);
        return;
    }

    XRectangle stack_rects[16];
    XRectangle *xr = (size_t)count <= sizeof stack_rects / sizeof *stack_rects
        ? stack_rects
        : xmalloc((size_t)count * sizeof *xr);
    for (int i = 0; i < count; i++) {
        xr[i].x = (short)rects[i].x;
        xr[i].y = (short)rects[i].y;
        xr[i].width = (unsigned short)rects[i].width;
        xr[i].height = (unsigned short)rects[i].height;
    }
    XShapeCombineRectangles(dpy, w, ShapeInput, 0, 0, xr, count,
                            ShapeSet, Unsorted);
    if (xr != stack_rects)
        free(xr);
}

/* ------------------------------------------------------------------ */
/* Outputs (RandR)                                                     */
/* ------------------------------------------------------------------ */

/*
 * x11_outputs() — enumerate the connected monitors through RandR
 * (XRRGetMonitors, the same API family the compositor uses for the
 * refresh rate).  Returns the monitor count; fills <out> up to <cap>
 * entries when out is non-null.
 */
static int x11_outputs(GalaxyOutput *out, int cap)
{
    int n = 0;
    XRRMonitorInfo *monitors = XRRGetMonitors(dpy, root, True, &n);
    if (!monitors || n <= 0) {
        /* No RandR monitor records (plain Xvfb, or a driver that does
         * not define monitor geometry): the screen itself is the one
         * output, so the display applet and the multiple-display
         * feature still work instead of reporting nothing. */
        if (out && cap > 0) {
            snprintf(out[0].name, sizeof out[0].name, "SCREEN-0");
            out[0].x = 0;
            out[0].y = 0;
            out[0].width = sw;
            out[0].height = sh;
            out[0].primary = true;
        }
        if (monitors)
            XRRFreeMonitors(monitors);
        return 1;
    }
    if (out && cap > 0) {
        int fill = n < cap ? n : cap;
        for (int i = 0; i < fill; i++) {
            char *name = XGetAtomName(dpy, monitors[i].name);
            snprintf(out[i].name, sizeof out[i].name, "%s",
                     name ? name : "?");
            if (name)
                XFree(name);
            out[i].x = monitors[i].x;
            out[i].y = monitors[i].y;
            out[i].width = monitors[i].width;
            out[i].height = monitors[i].height;
            out[i].primary = (monitors[i].primary != 0);
        }
    }
    XRRFreeMonitors(monitors);
    return n;
}

/* ------------------------------------------------------------------ */
/* Grabs                                                               */
/* ------------------------------------------------------------------ */

/* Grabs fail asynchronously with BadAccess when another client already
 * holds the key/button.  Trap that for the duration of a grab so the
 * caller gets a clean false instead of a fatal default handler. */
static bool grab_failed;
static int (*prev_error_handler)(Display *, XErrorEvent *);

static int grab_error_handler(Display *d, XErrorEvent *ev)
{
    if (ev->error_code == BadAccess) {
        grab_failed = true;
        return 0;
    }
    return prev_error_handler ? prev_error_handler(d, ev) : 0;
}

static void grab_guard_begin(void)
{
    XSync(dpy, False);                 /* flush unrelated errors first */
    grab_failed = false;
    prev_error_handler = XSetErrorHandler(grab_error_handler);
}

static bool grab_guard_end(void)
{
    XSync(dpy, False);
    XSetErrorHandler(prev_error_handler);
    return !grab_failed;
}

static void ungrab_key_all_locks(KeyCode kc, unsigned mods)
{
    for (size_t j = 0; j < lock_combo_count; j++)
        XUngrabKey(dpy, kc, mods | lock_combos[j], root);
}

/*
 * x11_grab_key() — grab <keysym> with <mods> on the root window for
 * every combination of Caps/Num/ScrollLock, so the binding survives
 * any lock state.  False when the keysym has no keycode on this
 * layout (an input-method keyboard, a headless test) or another
 * client already owns the binding.
 */
static bool x11_grab_key(unsigned mods, uint32_t keysym)
{
    KeyCode kc = XKeysymToKeycode(dpy, (KeySym)keysym);
    if (!kc)
        return false;
    grab_guard_begin();
    for (size_t j = 0; j < lock_combo_count; j++)
        XGrabKey(dpy, kc, mods | lock_combos[j], root, False,
                 GrabModeAsync, GrabModeAsync);
    if (!grab_guard_end()) {
        ungrab_key_all_locks(kc, mods);
        return false;
    }
    return true;
}

static void x11_ungrab_key(unsigned mods, uint32_t keysym)
{
    KeyCode kc = XKeysymToKeycode(dpy, (KeySym)keysym);
    if (kc)
        ungrab_key_all_locks(kc, mods);
}

/*
 * x11_grab_timestamp() — a fresh server timestamp for grab requests.
 *
 * CurrentTime (0) in XGrabKeyboard/XGrabPointer means "the last event
 * the connection saw" — which on an idle connection can predate the
 * grab by minutes, and on some servers makes the grab itself fail
 * (GrabInvalidTime) or be outranked by another client's grab taken
 * with a newer timestamp.  That was the intermittent "polkit dialog
 * / lock screen never appeared or ate no input" family: the grab
 * request succeeded-or-failed depending on what the connection
 * happened to have seen last.  A zero-length property append forces a
 * PropertyNotify carrying a current server time (the same trick
 * x11_server_time() uses for selection ownership).
 */
static Time x11_grab_timestamp(void)
{
    return backend_x11_timestamp();
}

static bool x11_grab_keyboard(void)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        if (XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync,
                          x11_grab_timestamp()) == GrabSuccess)
            return true;
        /* the attempt may collide with another client's grab change
         * mid-flight; a brief backoff and a fresh timestamp retry */
        usleep(20000);
    }
    return false;
}

static void x11_ungrab_keyboard(void)
{
    XUngrabKeyboard(dpy, CurrentTime);
}

/*
 * x11_grab_pointer() — the modal grab used by popovers and dropdowns:
 * every press/release/motion event is routed to (and named after)
 * <window> until released, so a click outside the popup still arrives
 * as a press on it and dismisses it.  window 0 grabs on the root.
 */
static bool x11_grab_pointer(GWindow window, unsigned events)
{
    unsigned mask = 0;
    if (events & GEM_PRESS)   mask |= ButtonPressMask;
    if (events & GEM_RELEASE) mask |= ButtonReleaseMask;
    if (events & GEM_MOTION)  mask |= PointerMotionMask;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (XGrabPointer(dpy, window ? (Window)window : root, False,
                         mask ? mask : (ButtonPressMask | ButtonReleaseMask |
                                       PointerMotionMask),
                         GrabModeAsync, GrabModeAsync, None, None,
                         x11_grab_timestamp()) == GrabSuccess)
            return true;
        usleep(20000);
    }
    return false;
}

static void x11_ungrab_pointer(void)
{
    XUngrabPointer(dpy, CurrentTime);
}

/*
 * x11_grab_button() — grab <button> with <mods> so frame decoration
 * receives the optional Super gesture before the client.  Like key
 * grabs it is registered under every lock combination, otherwise the
 * gesture stops working while NumLock or CapsLock is on.  The root
 * event is discarded when its subwindow is application content.
 */
static bool x11_grab_button(unsigned button, unsigned mods)
{
    grab_guard_begin();
    for (size_t j = 0; j < lock_combo_count; j++)
        XGrabButton(dpy, button, mods | lock_combos[j], root, True,
                    ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                    GrabModeAsync, GrabModeAsync, None, None);
    if (!grab_guard_end()) {
        for (size_t j = 0; j < lock_combo_count; j++)
            XUngrabButton(dpy, button, mods | lock_combos[j], root);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Window list & workspaces (delegate to the WM core)                  */
/* ------------------------------------------------------------------ */

static int x11_window_count(void)
{
    int n = 0;
    for (Client *c = g_clients; c; c = c->next)
        n++;
    return n;
}

static GWindow x11_focused_window(void)
{
    return g_focused ? g_focused->win : 0;
}

static int x11_workspace_count(void)   { return ws_count; }
static int x11_workspace_current(void) { return ws_current; }

static bool x11_switch_workspace(int index)
{
    if (index < 0 || index >= ws_count)
        return false;
    wm_switch_ws(index, true);
    return true;
}

/* ------------------------------------------------------------------ */
/* Idle (XSync IDLETIME first, XScreenSaver fallback)                  */
/* ------------------------------------------------------------------ */

/*
 * The user-idle source behind session_idle_tick().
 *
 * PRIMARY: the XSync extension's IDLETIME system counter.  It counts
 * milliseconds since the last bit of *user input of any kind* — key,
 * button AND pure pointer motion — which is exactly the "is the user
 * active" question an idle lock wants to ask.  The XScreenSaver idle
 * counter below is the fallback: on several servers it only resets on
 * key/button events, NOT on pointer motion, so a user quietly moving
 * the mouse for minutes appeared fully idle and the shell locked the
 * screen under a moving cursor — the "unexpected lock during mouse
 * use" bug.  IDLETIME also has finer resolution (ms since input, not
 * since the last screensaver state change).
 *
 * libXext (XSync) is a linked dependency of the shell already, so
 * the counter is resolved once at connect; libXss stays a runtime
 * dlopen exactly as before (compositor's libXcomposite pattern).
 */

/* The XScreenSaverInfo layout (only the fields we read) — declared
 * locally so libxss stays a runtime-only dependency, exactly like the
 * compositor's libXcomposite dlopen. */
typedef struct {
    Window window;                 /* screen saver window */
    int state;                     /* ScreenSaverOff/On/Disabled */
    int kind;                      /* Blanked/Internal/External */
    unsigned long til_or_since;    /* ms */
    unsigned long idle;            /* ms — the idle counter we want */
    unsigned long eventMask;
} XssInfo;

static struct {
    void *lib;
    bool tried;
    Bool (*query_info)(Display *, Drawable, XssInfo *);
} xss;

static struct {
    bool tried;
    bool ok;
    XSyncCounter counter;           /* the IDLETIME system counter */
} sync_idle;

/*
 * x11_idle_init() — from x11_connect(): probe the SYNC extension and
 * resolve its IDLETIME system counter once.  Failure leaves sync_idle
 * alone and the XScreenSaver fallback below takes over.
 */
static void x11_idle_init(void)
{
    if (sync_idle.tried)
        return;
    sync_idle.tried = true;
    int ev = 0, err = 0;
    if (!XSyncQueryExtension(dpy, &ev, &err))
        return;
    /* XSyncInitialize also verifies the protocol version is usable */
    int major = 0, minor = 0;
    if (!XSyncInitialize(dpy, &major, &minor))
        return;
    int ncounters = 0;
    XSyncSystemCounter *counters = XSyncListSystemCounters(dpy, &ncounters);
    if (!counters)
        return;
    for (int i = 0; i < ncounters; i++) {
        if (strcmp(counters[i].name, "IDLETIME") == 0) {
            sync_idle.counter = counters[i].counter;
            sync_idle.ok = true;
            break;
        }
    }
    XSyncFreeSystemCounterList(counters);
}

/*
 * x11_sync_idle_ms() — IDLETIME in milliseconds, or (unsigned)-1 when
 * the counter cannot be read this call.  XSyncValue is a 64-bit split
 * int; IDLETIME is monotonic non-negative, so the join cannot wrap.
 */
static unsigned x11_sync_idle_ms(void)
{
    XSyncValue v;
    if (!sync_idle.ok || !XSyncQueryCounter(dpy, sync_idle.counter, &v))
        return (unsigned)-1;
    long long ms = (long long)XSyncValueHigh32(v) * 4294967296LL +
                   (long long)XSyncValueLow32(v);
    if (ms < 0)
        return 0;
    if (ms > 0x7fffffffLL)
        return (unsigned)0x7fffffff;
    return (unsigned)ms;
}

/*
 * x11_xss_idle_ms() — the old XScreenSaver idle counter, dlopened at
 * runtime.  Kept as the fallback: it is the source of record on
 * servers without a SYNC extension (and its ms field shares the
 * resolution needed here).
 */
static unsigned x11_xss_idle_ms(void)
{
    if (!xss.tried) {               /* resolve once, tolerate absence */
        xss.tried = true;
        xss.lib = dlopen("libXss.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (xss.lib) {
            xss.query_info = (Bool (*)(Display *, Drawable, XssInfo *))
                dlsym(xss.lib, "XScreenSaverQueryInfo");
            if (!xss.query_info) {
                dlclose(xss.lib);
                xss.lib = nullptr;
            }
        }
    }
    if (!xss.query_info)
        return (unsigned)-1;
    XssInfo info = { 0 };
    if (!xss.query_info(dpy, root, &info))
        return (unsigned)-1;
    return (unsigned)info.idle;
}

static unsigned x11_idle_seconds(void)
{
    unsigned ms = x11_sync_idle_ms();
    if (ms == (unsigned)-1)
        ms = x11_xss_idle_ms();
    if (ms == (unsigned)-1)
        return 0;
    return ms / 1000;
}

/* ------------------------------------------------------------------ */
/* The vtable                                                          */
/* ------------------------------------------------------------------ */

static GalaxyBackend backend_x11 = {
    .name            = "x11",
    .connect         = x11_connect,
    .disconnect      = x11_disconnect,
    .fd              = x11_fd,
    .pending         = x11_pending,
    .next            = x11_next,
    .translate       = x11_translate,
    .outputs         = x11_outputs,
    .grab_key        = x11_grab_key,
    .ungrab_key      = x11_ungrab_key,
    .grab_keyboard   = x11_grab_keyboard,
    .ungrab_keyboard = x11_ungrab_keyboard,
    .grab_pointer    = x11_grab_pointer,
    .ungrab_pointer  = x11_ungrab_pointer,
    .grab_button     = x11_grab_button,
    .window_count    = x11_window_count,
    .focused_window  = x11_focused_window,
    .workspace_count = x11_workspace_count,
    .workspace_current = x11_workspace_current,
    .switch_workspace  = x11_switch_workspace,
    .idle_seconds    = x11_idle_seconds,
    .lock_screen     = nullptr,     /* section 4: the lock surface */
};

/* The active backend (Include/galaxy/backend.h's global). */
GalaxyBackend *backend = &backend_x11;

bool backend_x11_init(void)
{
    return backend_x11.connect();
}

/*
 * backend_x11_theme_init() — the theme plumbing that needs the config:
 * the session environment (GTK_THEME, XDG_DATA_DIRS, the ~/.config/gtk
 * symlinks) and the XSETTINGS manager claim (Net/ThemeName and friends
 * published from [gtk]/[icons]).  main() calls this once, right after
 * config_load() — the display is already open, the config is in the
 * store, and no child process has been launched yet.
 */
void backend_x11_theme_init(void)
{
    x11_session_theme_init();
    x11_xsettings_init();
}

/*
 * backend_x11_xsettings_refresh() — live theme switch: when the config
 * generation moved (Settings GUI save, SIGHUP reload), re-publish the
 * XSETTINGS blob with a fresh serial; the PropertyNotify on the manager
 * window makes every running GTK client (nm-applet, pasystray, ...)
 * re-read Net/ThemeName and follow the new theme without a restart.
 * Cheap when nothing changed: one integer compare.
 */
void backend_x11_xsettings_refresh(void)
{
    static unsigned published_gen = 0;
    if (xsettings_window == None)
        return;                         /* someone else owns the manager */
    if (published_gen == config_generation())
        return;
    published_gen = config_generation();
    xsettings_publish();
}