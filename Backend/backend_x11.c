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
 *   - grabs: lock-tolerant key grabs (all 8 lock combinations),
 *     keyboard/pointer grabs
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
#include <sys/stat.h>
#include <unistd.h>

#include <X11/keysym.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/shape.h>

#ifndef GALAXY_DATA_DIR
#define GALAXY_DATA_DIR "/usr/local/share"
#endif

#define GALAXY_GTK_THEME_NAME "Gruvbox-Orange-Dark"
#define GALAXY_CURSOR_THEME_NAME "Gruvbox-Charcoal"

/* ------------------------------------------------------------------ */
/* Connection                                                          */
/* ------------------------------------------------------------------ */

static struct {
    void *lib;
    Cursor (*load_cursor)(Display *, const char *);
} xcursor;

static void gtk_theme_link(const char *destination, const char *source)
{
    struct stat st;
    if (lstat(destination, &st) == 0) {
        if (S_ISLNK(st.st_mode)) {
            char target[1024];
            ssize_t length = readlink(destination, target, sizeof target - 1);
            if (length >= 0) {
                target[length] = '\0';
                if (strcmp(target, source) == 0)
                    return;
            }
        }
        if (S_ISDIR(st.st_mode)) {
            fprintf(stderr, GALAXY_NAME
                    ": GTK theme path is a directory; leaving %s unchanged\n",
                    destination);
            return;
        }
        if (unlink(destination) != 0)
            return;
    }
    if (symlink(source, destination) != 0 && errno != EEXIST)
        fprintf(stderr, GALAXY_NAME
                ": could not activate GTK theme file %s: %s\n",
                destination, strerror(errno));
}

static void x11_gtk_theme_init(void)
{
    const char *config_home = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char root[1024], gtk3[1152], gtk4[1152];
    if (config_home && *config_home == '/')
        snprintf(root, sizeof root, "%s", config_home);
    else if (home && *home)
        snprintf(root, sizeof root, "%s/.config", home);
    else
        return;

    if (mkdir(root, 0755) != 0 && errno != EEXIST)
        return;

    snprintf(gtk3, sizeof gtk3, "%s/gtk-3.0", root);
    if (mkdir(gtk3, 0755) != 0 && errno != EEXIST)
        return;

    const char *gtk3_files[] = { "gtk.css", "gtk-dark.css" };
    char source[1200], destination[1300];
    for (size_t i = 0; i < sizeof gtk3_files / sizeof gtk3_files[0]; i++) {
        snprintf(source, sizeof source, "%s/themes/%s/gtk-3.0/%s",
                 GALAXY_DATA_DIR, GALAXY_GTK_THEME_NAME, gtk3_files[i]);
        struct stat st;
        if (lstat(source, &st) != 0) {
            fprintf(stderr, GALAXY_NAME
                    ": GTK3 theme resource is unavailable at %s: %s\n",
                    source, strerror(errno));
            continue;
        }
        snprintf(destination, sizeof destination, "%s/%s", gtk3,
                 gtk3_files[i]);
        gtk_theme_link(destination, source);
    }

    snprintf(gtk4, sizeof gtk4, "%s/gtk-4.0", root);
    if (mkdir(gtk4, 0755) != 0 && errno != EEXIST)
        return;

    const char *files[] = { "gtk-dark.css", "assets" };
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        snprintf(source, sizeof source, "%s/themes/%s/gtk-4.0/%s",
                 GALAXY_DATA_DIR, GALAXY_GTK_THEME_NAME, files[i]);
        struct stat st;
        if (lstat(source, &st) != 0) {
            if (errno != ENOENT)
                fprintf(stderr, GALAXY_NAME
                        ": could not inspect GTK4 theme file %s: %s\n",
                        source, strerror(errno));
            continue;                  /* assets are optional */
        }
        snprintf(destination, sizeof destination, "%s/%s", gtk4, files[i]);
        gtk_theme_link(destination, source);
    }

    snprintf(source, sizeof source, "%s/themes/%s/gtk-4.0/"
             "adwaita-gtk4-override.css", GALAXY_DATA_DIR,
             GALAXY_GTK_THEME_NAME);
    struct stat st;
    if (lstat(source, &st) != 0) {
        fprintf(stderr, GALAXY_NAME
                ": libadwaita GTK4 override is unavailable at %s: %s\n",
                source, strerror(errno));
        return;
    }
    snprintf(destination, sizeof destination, "%s/gtk.css", gtk4);
    gtk_theme_link(destination, source);
}

static void x11_cursor_theme_init(void)
{
    /* GalaxyShell owns the session, so applications launched from it
     * should inherit the same cursor selection. */
    setenv("XCURSOR_THEME", GALAXY_CURSOR_THEME_NAME, 1);
    setenv("GTK_THEME", GALAXY_GTK_THEME_NAME, 1);
    char gtk_theme_path[2048];
    const char *existing_theme_path = getenv("GTK_THEME_PATH");
    int theme_path_length = snprintf(
        gtk_theme_path, sizeof gtk_theme_path, "%s/themes%s%s",
        GALAXY_DATA_DIR,
        existing_theme_path && *existing_theme_path ? ":" : "",
        existing_theme_path && *existing_theme_path ? existing_theme_path : "");
    if (theme_path_length < 0 ||
        (size_t)theme_path_length >= sizeof gtk_theme_path) {
        fprintf(stderr, GALAXY_NAME
                ": GTK theme search path is too long\n");
    } else if (setenv("GTK_THEME_PATH", gtk_theme_path, 1) != 0) {
        fprintf(stderr, GALAXY_NAME
                ": could not set GTK theme search path: %s\n",
                strerror(errno));
    }
    char gtk2_rc[1024];
    snprintf(gtk2_rc, sizeof gtk2_rc, "%s/themes/%s/gtk-2.0/gtkrc",
             GALAXY_DATA_DIR, GALAXY_GTK_THEME_NAME);
    setenv("GTK2_RC_FILES", gtk2_rc, 1);
    x11_gtk_theme_init();
    if (!getenv("XCURSOR_PATH")) {
        const char *path = GALAXY_DATA_DIR
                           "/icons:/usr/share/icons:"
                           "/usr/local/share/icons:/usr/X11R6/lib/X11/icons";
        setenv("XCURSOR_PATH", path, 0);
    }
}

Cursor galaxy_cursor(const char *name, unsigned fallback_shape)
{
    if (!xcursor.lib) {
        xcursor.lib = dlopen("libXcursor.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (xcursor.lib)
            xcursor.load_cursor =
                (Cursor (*)(Display *, const char *))
                dlsym(xcursor.lib, "XcursorLibraryLoadCursor");
    }
    Cursor cursor = xcursor.load_cursor
        ? xcursor.load_cursor(dpy, name)
        : None;
    return cursor != None
        ? cursor
        : XCreateFontCursor(dpy, fallback_shape);
}

static bool x11_connect(void)
{
    dpy = XOpenDisplay(nullptr);
    if (!dpy)
        return false;
    x11_cursor_theme_init();
    nscreen = DefaultScreen(dpy);
    root = RootWindow(dpy, nscreen);
    sw = DisplayWidth(dpy, nscreen);
    sh = DisplayHeight(dpy, nscreen);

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
    if (dpy)
        XCloseDisplay(dpy);
    dpy = nullptr;
    if (xcursor.lib) {
        dlclose(xcursor.lib);
        xcursor.lib = nullptr;
        xcursor.load_cursor = nullptr;
    }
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
        const XKeyEvent *k = &e->xkey;
        char buf[8];
        int len = XLookupString((XKeyEvent *)k, buf, sizeof buf - 1,
                                nullptr, nullptr);
        out->u.key = (GalaxyKeyEvent){
            .window = k->window,
            .keysym = (uint32_t)XLookupKeysym(
                (XKeyEvent *)k, (k->state & ShiftMask) ? 1 : 0),
            .unicode = (len >= 1 && (unsigned char)buf[0] >= 32 &&
                        buf[0] != 127) ? (uint32_t)(unsigned char)buf[0] : 0,
            .modifiers = k->state,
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
    attrs.event_mask = 0;
    if (desc->events & GEM_EXPOSE)      attrs.event_mask |= ExposureMask;
    if (desc->events & GEM_PRESS)       attrs.event_mask |= ButtonPressMask;
    if (desc->events & GEM_RELEASE)     attrs.event_mask |= ButtonReleaseMask;
    if (desc->events & GEM_MOTION)       attrs.event_mask |= PointerMotionMask;
    if (desc->events & GEM_LEAVE)        attrs.event_mask |= LeaveWindowMask;
    if (desc->events & GEM_ENTER)        attrs.event_mask |= EnterWindowMask;
    if (desc->events & GEM_KEY_PRESS)    attrs.event_mask |= KeyPressMask;
    if (desc->events & GEM_KEY_RELEASE)  attrs.event_mask |= KeyReleaseMask;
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
    if (!rects || count <= 0)
        XShapeCombineRectangles(dpy, w, ShapeInput, 0, 0,
                                nullptr, 0, ShapeSet, Unsorted);
    else {
        XRectangle *xr = xmalloc((size_t)count * sizeof *xr);
        for (int i = 0; i < count; i++) {
            xr[i].x = (short)rects[i].x;
            xr[i].y = (short)rects[i].y;
            xr[i].width = (unsigned short)rects[i].width;
            xr[i].height = (unsigned short)rects[i].height;
        }
        XShapeCombineRectangles(dpy, w, ShapeInput, 0, 0, xr, count,
                                ShapeSet, Unsorted);
        free(xr);
    }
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
    if (!monitors)
        return 0;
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

/* The lock modifiers every binding must tolerate: the WM's Super+S
 * died the moment NumLock was on before this table existed. */
static const unsigned lock_mods[] = { 0, LockMask, Mod2Mask, Mod5Mask,
                                       Mod2Mask | LockMask,
                                       Mod5Mask | LockMask,
                                       Mod2Mask | Mod5Mask,
                                       Mod2Mask | Mod5Mask | LockMask };

/*
 * x11_grab_key() — grab <keysym> with <mods> on the root window for
 * every combination of Caps/Num/ScrollLock, so the binding survives
 * any lock state.  False when the keysym has no keycode on this
 * layout (an input-method keyboard, a headless test).
 */
static bool x11_grab_key(unsigned mods, uint32_t keysym)
{
    KeyCode kc = XKeysymToKeycode(dpy, (KeySym)keysym);
    if (!kc)
        return false;
    for (size_t j = 0; j < sizeof lock_mods / sizeof lock_mods[0]; j++)
        XGrabKey(dpy, kc, mods | lock_mods[j], root, False,
                 GrabModeAsync, GrabModeAsync);
    return true;
}

static void x11_ungrab_key(unsigned mods, uint32_t keysym)
{
    KeyCode kc = XKeysymToKeycode(dpy, (KeySym)keysym);
    if (!kc)
        return;
    for (size_t j = 0; j < sizeof lock_mods / sizeof lock_mods[0]; j++)
        XUngrabKey(dpy, kc, mods | lock_mods[j], root);
}

static bool x11_grab_keyboard(void)
{
    return XGrabKeyboard(dpy, root, False, GrabModeAsync, GrabModeAsync,
                         CurrentTime) == GrabSuccess;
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
    return XGrabPointer(dpy, window ? (Window)window : root, False,
                        mask ? mask : (ButtonPressMask | ButtonReleaseMask |
                                      PointerMotionMask),
                        GrabModeAsync, GrabModeAsync, None, None,
                        CurrentTime) == GrabSuccess;
}

static void x11_ungrab_pointer(void)
{
    XUngrabPointer(dpy, CurrentTime);
}

/*
 * x11_grab_button() — grab <button> with <mods> so frame decoration
 * receives the optional Super gesture before the client. The root event
 * is discarded when its subwindow is application content.
 */
static bool x11_grab_button(unsigned button, unsigned mods)
{
    XGrabButton(dpy, button, mods, root, True,
                ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                GrabModeAsync, GrabModeAsync, None, None);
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
/* Idle (XScreenSaver via runtime dlopen — the compositor's pattern)    */
/* ------------------------------------------------------------------ */

/* The XScreenSaverInfo layout (only the fields we read) — declared
 * locally so libxss stays a runtime-only dependency, exactly like the
 * compositor's libXcomposite dlopen. */
typedef struct {
    Window window;                 /* screen saver window */
    int state;                     /* ScreenSaverOff/On/Disabled */
    int kind;                      /* Blanked/Internal/External */
    unsigned long til_or_since;   /* ms */
    unsigned long idle;            /* ms — the idle counter we want */
    unsigned long eventMask;
} XssInfo;

static struct {
    void *lib;
    Bool (*query_info)(Display *, Drawable, XssInfo *);
} xss;

static unsigned x11_idle_seconds(void)
{
    if (!xss.query_info) {          /* resolve once, tolerate absence */
        xss.lib = dlopen("libXss.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!xss.lib)
            return 0;
        xss.query_info = (Bool (*)(Display *, Drawable, XssInfo *))
            dlsym(xss.lib, "XScreenSaverQueryInfo");
        if (!xss.query_info) {
            dlclose(xss.lib);
            xss.lib = nullptr;
            return 0;
        }
    }
    XssInfo info;
    if (!xss.query_info(dpy, root, &info))
        return 0;
    return (unsigned)(info.idle / 1000);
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
    if (!backend_x11.connect())
        return false;
    return true;
}
