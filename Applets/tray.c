/*
 * tray.c — the XEmbed system-tray host (Applets/).
 *
 * Owns the screen's _NET_SYSTEM_TRAY selection and embeds legacy
 * XEmbed icons into a compact, styled panel-side module.
 */
#include "applets.h"
#include "galaxy/cairo_draw.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/prctl.h>

#define TRAY_ICON_SIZE 22
#define TRAY_ICON_GAP   4
#define TRAY_PAD_LEFT  10
#define TRAY_PAD_RIGHT  6
#define TRAY_MAX_ICONS 32

/* The tray never overflows into the popover — it is the "system tray"
 * anchor users expect on the bar — so its width is capped like a real
 * tray: only the first icons that fit in TRAY_MAX_W px are slotted
 * (mapped); the rest stay hidden, exactly like KDE's collapsed tray. */
#define TRAY_MAX_W 200

enum { SYSTEM_TRAY_REQUEST_DOCK = 0, XEMBED_EMBEDDED_NOTIFY = 0,
       XEMBED_MAPPED = 1 };

typedef struct {
    Window win;
    bool mapped;
} TrayIcon;

typedef struct {
    pid_t pid;
    unsigned long long start_time;
} TrayAppletProcess;

static Window s_traywin;
static Atom s_selection, s_manager, s_opcode, s_orientation;
static Atom s_visual, s_xembed, s_xembed_info;
static TrayIcon s_icons[TRAY_MAX_ICONS];
static int s_icon_count;
static bool s_selection_owned;
static TrayAppletProcess s_applet_processes[2];
static size_t s_applet_process_count;

/* Screen x of the host window, assigned by the panel layout (the
 * applet's draw hook).  Kept so tray_layout() can re-position after
 * icon changes without waiting for the next layout pass. */
static int s_pos_x;

/* Window-local x where the SNI zone starts (after the XEmbed icons);
 * pointer events at or right of it belong to the SNI items. */
static int s_xembed_end;

/* Size of the host window's Cairo canvas.  The X window is resized
 * whenever the module width changes; the canvas must follow, or the
 * newly added strip is never painted and shows up as black. */
static int s_cv_w, s_cv_h;

/* Forward declarations — the SNI merge and the relayout hook below. */
static void tray_relayout(void);
static int tray_module_width(void);

static bool same_display(const char *a, const char *b)
{
    size_t an = strlen(a), bn = strlen(b);
    const char *colon = strrchr(a, ':');
    const char *screen = colon ? strchr(colon + 1, '.') : nullptr;
    if (screen)
        an = (size_t)(screen - a);
    colon = strrchr(b, ':');
    screen = colon ? strchr(colon + 1, '.') : nullptr;
    if (screen)
        bn = (size_t)(screen - b);
    return an == bn && strncmp(a, b, an) == 0;
}

static bool process_uses_display(const char *pid)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%.20s/environ", pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;

    char *entry = nullptr;
    size_t cap = 0;
    char display[256] = "";
    ssize_t n;
    while ((n = getdelim(&entry, &cap, '\0', f)) >= 0) {
        if (n >= 8 && strncmp(entry, "DISPLAY=", 8) == 0) {
            snprintf(display, sizeof display, "%s", entry + 8);
            break;
        }
    }
    free(entry);
    fclose(f);
    const char *current = DisplayString(dpy);
    return display[0] && current && same_display(display, current);
}

static bool tray_applet_running(const char *name, bool *other_display)
{
    *other_display = false;
    DIR *proc = opendir("/proc");
    if (!proc) {
        perror(GALAXY_NAME ": cannot inspect running processes");
        return false;
    }

    struct dirent *entry;
    while ((entry = readdir(proc))) {
        if (!isdigit((unsigned char)entry->d_name[0]))
            continue;
        char path[64];
        snprintf(path, sizeof path, "/proc/%.20s/comm", entry->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        char process_name[64] = "";
        bool found = fgets(process_name, sizeof process_name, f) != nullptr;
        fclose(f);
        if (found) {
            process_name[strcspn(process_name, "\n")] = '\0';
            if (strcmp(process_name, name) == 0) {
                if (process_uses_display(entry->d_name)) {
                    closedir(proc);
                    return true;
                }
                *other_display = true;
            }
        }
    }
    closedir(proc);
    return false;
}

static void tray_announce_manager(void)
{
    XEvent announce = {0};
    announce.xclient.type = ClientMessage;
    announce.xclient.display = dpy;
    announce.xclient.window = root;
    announce.xclient.message_type = s_manager;
    announce.xclient.format = 32;
    announce.xclient.data.l[0] = CurrentTime;
    announce.xclient.data.l[1] = s_selection;
    announce.xclient.data.l[2] = s_traywin;
    XSendEvent(dpy, root, False, StructureNotifyMask, &announce);
}

static bool executable_in_path(const char *name)
{
    const char *path = getenv("PATH");
    if (!path || !*path)
        return false;

    char *dirs = xstrdup(path);
    char *save = nullptr;
    bool found = false;
    for (char *dir = strtok_r(dirs, ":", &save); dir;
         dir = strtok_r(nullptr, ":", &save)) {
        char full[1024];
        if (snprintf(full, sizeof full, "%s/%s", *dir ? dir : ".", name) <
                    (int)sizeof full &&
                access(full, X_OK) == 0) {
            found = true;
            break;
        }
    }
    free(dirs);
    return found;
}

static bool tray_process_start_time(pid_t pid, unsigned long long *start_time)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%ld/stat", (long)pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;

    char *line = nullptr;
    size_t capacity = 0;
    bool found = false;
    if (getline(&line, &capacity, f) >= 0) {
        char *cursor = strrchr(line, ')');
        if (cursor && cursor[1] == ' ') {
            cursor += 2;
            for (int field = 3; field <= 22; field++) {
                while (*cursor == ' ')
                    cursor++;
                char *token = cursor;
                while (*cursor && *cursor != ' ' && *cursor != '\n')
                    cursor++;
                char delimiter = *cursor;
                *cursor = '\0';
                if (field == 22) {
                    errno = 0;
                    char *end = nullptr;
                    unsigned long long value = strtoull(token, &end, 10);
                    found = errno == 0 && end != token && *end == '\0';
                    if (found)
                        *start_time = value;
                }
                *cursor = delimiter;
                if (!delimiter)
                    break;
            }
        }
    }
    free(line);
    fclose(f);
    return found;
}

static void tray_launch_applet(const char *name, bool use_dbus_session)
{
    pid_t parent_pid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        perror(GALAXY_NAME ": could not start tray applet");
        return;
    }
    if (pid == 0) {
        if (prctl(PR_SET_PDEATHSIG, SIGTERM) < 0) {
            perror(GALAXY_NAME ": could not set tray applet exit signal");
            _exit(126);
        }
        if (getppid() != parent_pid)
            _exit(0);
        const char *display = DisplayString(dpy);
        if (!display || setenv("DISPLAY", display, 1) != 0 ||
                setenv("XDG_SESSION_TYPE", "x11", 1) != 0 ||
                setenv("GDK_BACKEND", "x11", 1) != 0 ||
                setenv("QT_QPA_PLATFORM", "xcb", 1) != 0 ||
                setenv("SDL_VIDEODRIVER", "x11", 1) != 0 ||
                setenv("MOZ_ENABLE_WAYLAND", "0", 1) != 0 ||
                unsetenv("WAYLAND_DISPLAY") != 0 ||
                unsetenv("WAYLAND_SOCKET") != 0) {
            perror(GALAXY_NAME ": could not configure tray applet environment");
            _exit(126);
        }
        int devnull = open("/dev/null", O_RDWR);
        if (devnull < 0) {
            perror(GALAXY_NAME ": could not open /dev/null for tray applet");
            _exit(126);
        }
        if (dup2(devnull, STDIN_FILENO) < 0 ||
                dup2(devnull, STDOUT_FILENO) < 0) {
            perror(GALAXY_NAME ": could not redirect tray applet output");
            _exit(126);
        }
        if (devnull > STDERR_FILENO)
            close(devnull);
        if (use_dbus_session)
            execlp("dbus-run-session", "dbus-run-session", "--", name,
                   (char *)nullptr);
        else
            execlp(name, name, (char *)nullptr);
        perror(GALAXY_NAME ": could not execute tray applet");
        _exit(127);
    }
    if (s_applet_process_count <
            sizeof s_applet_processes / sizeof s_applet_processes[0]) {
        unsigned long long start_time;
        if (tray_process_start_time(pid, &start_time))
            s_applet_processes[s_applet_process_count++] =
                (TrayAppletProcess){ .pid = pid, .start_time = start_time };
    }
}

static void tray_start_applet(const char *name, const char *role)
{
    bool other_display;
    if (tray_applet_running(name, &other_display)) {
        tray_announce_manager();
        XFlush(dpy);
        return;
    }
    if (!executable_in_path(name)) {
        fprintf(stderr, GALAXY_NAME
                ": %s is not installed; %s tray controls are unavailable\n",
                name, role);
        return;
    }
    if (other_display && executable_in_path("dbus-run-session")) {
        tray_launch_applet(name, true);
        return;
    }
    if (other_display)
        fprintf(stderr, GALAXY_NAME
                ": %s is active on another display, but dbus-run-session "
                "is unavailable; a second instance may not start\n", name);
    tray_launch_applet(name, false);
}

static void tray_stop_applets(void)
{
    for (size_t i = 0; i < s_applet_process_count; i++) {
        TrayAppletProcess *process = &s_applet_processes[i];
        unsigned long long start_time;
        if (!tray_process_start_time(process->pid, &start_time) ||
                start_time != process->start_time ||
                getpgid(process->pid) != process->pid)
            continue;
        if (kill(-process->pid, SIGTERM) < 0 && errno != ESRCH)
            perror(GALAXY_NAME ": could not stop tray applet");
    }
    s_applet_process_count = 0;
}

static TrayIcon *tray_find_icon(Window w)
{
    for (int i = 0; i < s_icon_count; i++)
        if (s_icons[i].win == w)
            return &s_icons[i];
    return nullptr;
}

static bool tray_icon_mapped(Window w)
{
    Atom type;
    int format;
    unsigned long nitems, bytes_after;
    unsigned char *data = nullptr;
    bool mapped = true;
    if (XGetWindowProperty(dpy, w, s_xembed_info, 0, 2, False,
                           s_xembed_info, &type, &format, &nitems,
                           &bytes_after, &data) == Success &&
            data && format == 32 && nitems >= 2) {
        unsigned long *info = (unsigned long *)data;
        mapped = (info[1] & XEMBED_MAPPED) != 0;
    }
    if (data)
        XFree(data);
    return mapped;
}

/* How many icons fit in the capped zone, and the width they use. */
static int tray_visible_count(void)
{
    int max_fit = (TRAY_MAX_W - TRAY_PAD_LEFT - TRAY_PAD_RIGHT +
                   TRAY_ICON_GAP) /
                  (TRAY_ICON_SIZE + TRAY_ICON_GAP);
    if (max_fit < 1)
        max_fit = 1;
    int visible = 0, width = 0;
    for (int i = 0; i < s_icon_count && visible < max_fit; i++) {
        if (s_icons[i].mapped) {
            visible++;
            width += TRAY_ICON_SIZE;
        }
    }
    return width ? TRAY_PAD_LEFT + width + TRAY_PAD_RIGHT +
                   (visible - 1) * TRAY_ICON_GAP : 0;
}

int applet_tray_width(void)
{
    if (!s_traywin || !s_selection_owned)
        return 0;
    return tray_module_width();
}

/*
 * tray_module_width() — the merged tray width: the XEmbed zone (if
 * any icons are docked) plus the StatusNotifierItem slots.  Modern
 * SNI apps and legacy XEmbed apps share one module and one overflow
 * rule (the 200 px cap below applies to the XEmbed zone only).
 */
static int tray_module_width(void)
{
    int width = tray_visible_count();
    int sni_icons = sni_count();
    if (sni_icons)
        width += (width ? TRAY_ICON_GAP : TRAY_PAD_LEFT) +
                 sni_icons * TRAY_ICON_SIZE + TRAY_PAD_RIGHT;
    return width;
}

/*
 * tray_notify_layout() — a StatusNotifierItem arrived or left: re-slot
 * the module and let the panel layout follow (the right segment's
 * width changed).  The public counterpart of the static
 * tray_relayout() — the SNI host calls it after every item change.
 */
void tray_notify_layout(void)
{
    tray_relayout();
}

/*
 * tray_layout() — slot the icons after a change and ask the panel for
 * a fresh layout (the right segment's width changed, so the clock and
 * friends must shift).  panel_update() calls back into
 * applet_tray_draw()/tray_layout() — safe: tray_layout() never calls
 * panel_update() itself, so there is no recursion.
 */
static void tray_layout(void)
{
    if (!s_traywin || !s_selection_owned)
        return;

    /* XEmbed slots, then StatusNotifierItem icons after them — the
     * modern (SNI) and legacy (XEmbed) trays share one module. */
    int xembed = tray_visible_count();       /* 0 = none; incl. padding */
    int sni_icons = sni_count();
    int width = 0;
    if (xembed)
        width += xembed;
    if (sni_icons) {
        width += xembed ? TRAY_ICON_GAP : TRAY_PAD_LEFT;
        width += sni_icons * TRAY_ICON_SIZE + TRAY_PAD_RIGHT;
    }
    if (!width) {
        XMoveResizeWindow(dpy, s_traywin, sw + 1, 0, 1,
                          (unsigned)panel_height());
        XMapWindow(dpy, s_traywin);
        return;
    }
    int x = s_pos_x;
    if (x + width > sw)                     /* never run off the screen */
        x = sw - width;
    if (x < 0)
        x = 0;
    int H = panel_height();
    XMoveResizeWindow(dpy, s_traywin, x, 0, (unsigned)width,
                      (unsigned)H);

    /* Keep the Cairo canvas the same size as the window.  Without
     * this the canvas stays at its old width when an icon docks, the
     * new strip is never painted, and the ARGB window shows it black. */
    if (width != s_cv_w || H != s_cv_h) {
        gdraw_resize(s_traywin, width, H);
        galaxy_cairo_resize(s_traywin, width, H);
        s_cv_w = width;
        s_cv_h = H;
    }

    gdraw_fill(s_traywin,
               g_composite && g_have_argb
                   ? gcolor(0, 0, 0, 0) : theme_color(PAL_PANEL),
               0, 0, width, H);
    gdraw_panel_module(s_traywin, 0, (H - 24) / 2, width, 24, PAL_AQUA);

    int slot = 0;
    int max_fit = (TRAY_MAX_W - TRAY_PAD_LEFT - TRAY_PAD_RIGHT +
                   TRAY_ICON_GAP) /
                  (TRAY_ICON_SIZE + TRAY_ICON_GAP);
    if (max_fit < 1)
        max_fit = 1;
    int used = 0;
    for (int i = 0; i < s_icon_count; i++) {
        if (!s_icons[i].mapped)
            continue;
        if (used >= max_fit) {              /* beyond the cap: hidden */
            XUnmapWindow(dpy, s_icons[i].win);
            continue;
        }
        int ix = TRAY_PAD_LEFT + slot * (TRAY_ICON_SIZE + TRAY_ICON_GAP);
        int iy = (panel_height() - TRAY_ICON_SIZE) / 2;
        XMoveResizeWindow(dpy, s_icons[i].win, ix, iy,
                          TRAY_ICON_SIZE, TRAY_ICON_SIZE);
        slot++;
        used++;
    }

    /* where the SNI zone starts (window-local): right after the
     * XEmbed icons' zone, minus its trailing padding */
    s_xembed_end = xembed
        ? xembed - TRAY_PAD_RIGHT + TRAY_ICON_GAP
        : TRAY_PAD_LEFT;

    gdraw_flush(s_traywin);
    if (sni_icons)
        sni_paint(s_traywin, s_xembed_end,
                  (panel_height() - TRAY_ICON_SIZE) / 2);

    XMapWindow(dpy, s_traywin);
}

/*
 * tray_relayout() — re-slot the icons after a change and ask the
 * panel for a fresh layout (the right segment's width changed, so
 * the clock and friends must shift).  panel_update() calls back into
 * applet_tray_draw()/tray_layout() — safe: tray_layout() never calls
 * panel_update() itself, so there is no recursion.
 */
static void tray_relayout(void)
{
    tray_layout();
    panel_update();
}

static void tray_remove_icon(Window w, bool reparent)
{
    int index = -1;
    for (int i = 0; i < s_icon_count; i++)
        if (s_icons[i].win == w) {
            index = i;
            break;
        }
    if (index < 0)
        return;

    if (reparent) {
        XUnmapWindow(dpy, w);
        XReparentWindow(dpy, w, root, 0, 0);
        XRemoveFromSaveSet(dpy, w);
    }
    for (int i = index; i + 1 < s_icon_count; i++)
        s_icons[i] = s_icons[i + 1];
    s_icon_count--;
    tray_relayout();
}

static void tray_dock_icon(Window w)
{
    if (tray_find_icon(w) || s_icon_count >= TRAY_MAX_ICONS)
        return;

    XWindowAttributes wa;
    if (!XGetWindowAttributes(dpy, w, &wa) || wa.class != InputOutput)
        return;

    XSelectInput(dpy, w, StructureNotifyMask | PropertyChangeMask);
    XAddToSaveSet(dpy, w);
    XSetWindowBorderWidth(dpy, w, 0);
    XReparentWindow(dpy, w, s_traywin, 0, 0);

    TrayIcon *icon = &s_icons[s_icon_count++];
    icon->win = w;
    icon->mapped = tray_icon_mapped(w);

    XEvent embedded = {0};
    embedded.xclient.type = ClientMessage;
    embedded.xclient.display = dpy;
    embedded.xclient.window = w;
    embedded.xclient.message_type = s_xembed;
    embedded.xclient.format = 32;
    embedded.xclient.data.l[0] = CurrentTime;
    embedded.xclient.data.l[1] = XEMBED_EMBEDDED_NOTIFY;
    embedded.xclient.data.l[2] = 0;
    embedded.xclient.data.l[3] = s_traywin;
    embedded.xclient.data.l[4] = 0;
    XSendEvent(dpy, w, False, NoEventMask, &embedded);

    if (icon->mapped)
        XMapWindow(dpy, w);
    else
        XUnmapWindow(dpy, w);
    tray_relayout();
}

static void tray_update_icon(Window w)
{
    TrayIcon *icon = tray_find_icon(w);
    if (!icon)
        return;
    icon->mapped = tray_icon_mapped(w);
    if (icon->mapped)
        XMapWindow(dpy, w);
    else
        XUnmapWindow(dpy, w);
    tray_relayout();
}

/*
 * tray_init() — claim the per-screen tray selection and announce the
 * XEmbed manager to clients on the root window.
 */
void tray_init(void)
{
    char name[64];
    snprintf(name, sizeof name, "_NET_SYSTEM_TRAY_S%d", nscreen);
    s_selection = XInternAtom(dpy, name, False);
    s_manager = XInternAtom(dpy, "MANAGER", False);
    s_opcode = XInternAtom(dpy, "_NET_SYSTEM_TRAY_OPCODE", False);
    s_orientation = XInternAtom(dpy, "_NET_SYSTEM_TRAY_ORIENTATION", False);
    s_visual = XInternAtom(dpy, "_NET_SYSTEM_TRAY_VISUAL", False);
    s_xembed = XInternAtom(dpy, "_XEMBED", False);
    s_xembed_info = XInternAtom(dpy, "_XEMBED_INFO", False);

    XSetWindowAttributes attrs = {0};
    attrs.override_redirect = True;
    attrs.event_mask = SubstructureRedirectMask | SubstructureNotifyMask |
                       StructureNotifyMask | PropertyChangeMask |
                       ButtonPressMask | PointerMotionMask | LeaveWindowMask;
    attrs.background_pixmap = None;
    attrs.colormap = g_argb_cmap;
    attrs.border_pixel = 0;

    if (g_composite && g_have_argb) {
        s_traywin = XCreateWindow(dpy, root, 0, 0, 1,
                                  panel_height(), 0, 32, InputOutput,
                                  g_argb_visual,
                                  CWEventMask | CWBackPixmap |
                                  CWOverrideRedirect | CWColormap |
                                  CWBorderPixel, &attrs);
    } else {
        GalaxyColor bg = theme_color(PAL_PANEL);
        XColor color = {
            .red = (short)(bg.r * 65535.0 + 0.5),
            .green = (short)(bg.g * 65535.0 + 0.5),
            .blue = (short)(bg.b * 65535.0 + 0.5),
            .flags = DoRed | DoGreen | DoBlue,
        };
        if (!XAllocColor(dpy, DefaultColormap(dpy, nscreen), &color))
            color.pixel = BlackPixel(dpy, nscreen);
        attrs.background_pixel = color.pixel;
        s_traywin = XCreateWindow(dpy, root, 0, 0, 1,
                                  panel_height(), 0, CopyFromParent,
                                  InputOutput, CopyFromParent,
                                  CWEventMask | CWBackPixel |
                                  CWOverrideRedirect, &attrs);
    }
    s_cv_w = s_cv_h = 0;                      /* canvas not sized yet */

    XSetSelectionOwner(dpy, s_selection, s_traywin, CurrentTime);
    XSync(dpy, False);
    if (XGetSelectionOwner(dpy, s_selection) != s_traywin) {
        fprintf(stderr, GALAXY_NAME ": system tray selection is already owned\n");
        XDestroyWindow(dpy, s_traywin);
        s_traywin = None;
        return;
    }
    s_selection_owned = true;

    unsigned long orientation = 0;
    XChangeProperty(dpy, s_traywin, s_orientation, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&orientation, 1);
    unsigned long visual_id = XVisualIDFromVisual(
        g_composite && g_have_argb ? g_argb_visual : DefaultVisual(dpy, nscreen));
    XChangeProperty(dpy, s_traywin, s_visual,
                    XInternAtom(dpy, "VISUALID", False), 32,
                    PropModeReplace, (unsigned char *)&visual_id, 1);

    tray_announce_manager();
    tray_layout();
    XFlush(dpy);                              /* publish manager before app launch */
    tray_start_applet("nm-applet", "network");
    tray_start_applet("pasystray", "audio");
}

/*
 * tray_panel_update() — keep the separate tray host aligned with the
 * clock and vertically centered in the panel.
 */
void tray_panel_update(void)
{
    tray_layout();
}

/*
 * tray_window() — return the root child used to host embedded icons.
 */
Window tray_window(void)
{
    return s_traywin;
}

/*
 * tray_dispatch() — handle XEmbed dock requests and the embedded
 * clients' map, size, property, reparent and destruction events.
 */
void tray_dispatch(XEvent *e)
{
    if (!s_traywin)
        return;

    switch (e->type) {
    case ClientMessage:
        if (e->xclient.window == s_traywin &&
                e->xclient.message_type == s_opcode &&
                e->xclient.format == 32 &&
                e->xclient.data.l[1] == SYSTEM_TRAY_REQUEST_DOCK)
            tray_dock_icon((Window)e->xclient.data.l[2]);
        break;

    case MapRequest:
        if (e->xmaprequest.parent == s_traywin) {
            TrayIcon *icon = tray_find_icon(e->xmaprequest.window);
            if (icon) {
                icon->mapped = true;
                XMapWindow(dpy, icon->win);
                tray_relayout();
            }
        }
        break;

    case ConfigureRequest:
        if (e->xconfigurerequest.parent == s_traywin) {
            TrayIcon *icon = tray_find_icon(e->xconfigurerequest.window);
            if (icon) {
                icon->mapped = tray_icon_mapped(icon->win);
                tray_relayout();
            }
        }
        break;

    case PropertyNotify:
        if (e->xproperty.atom == s_xembed_info)
            tray_update_icon(e->xproperty.window);
        break;

    case UnmapNotify: {
        TrayIcon *icon = tray_find_icon(e->xunmap.window);
        if (icon) {
            icon->mapped = false;
            tray_relayout();
        }
        break;
    }

    case DestroyNotify:
        tray_remove_icon(e->xdestroywindow.window, false);
        break;

    case ReparentNotify:
        if (e->xreparent.window != s_traywin &&
                e->xreparent.parent != s_traywin)
            tray_remove_icon(e->xreparent.window, false);
        break;

    case SelectionClear:
        if (e->xselectionclear.selection == s_selection) {
            s_selection_owned = false;
            tray_relayout();
        }
        break;

    case ButtonPress:
    case MotionNotify:
    case LeaveNotify:
        /* the SNI zone of the host window: clicks/wheel route to the
         * item, motion drives its tooltip dwell timer.  XEmbed icons
         * are child windows and get their own events. */
        if (e->xany.window == s_traywin) {
            if (e->type == LeaveNotify)
                sni_leave();
            else if (e->type == ButtonPress)
                sni_button(e->xbutton.x, s_xembed_end, e->xbutton.button);
            else
                sni_motion(e->xmotion.x, s_xembed_end);
        }
        break;
    }
}

/*
 * tray_shutdown() — release the tray selection and return externally-owned
 * icon windows to the root. Launched applets receive SIGTERM when this
 * shell process exits.
 */
void tray_shutdown(void)
{
    if (!s_traywin)
        return;
    for (int i = 0; i < s_icon_count; i++) {
        XUnmapWindow(dpy, s_icons[i].win);
        XReparentWindow(dpy, s_icons[i].win, root, 0, 0);
        XRemoveFromSaveSet(dpy, s_icons[i].win);
    }
    if (XGetSelectionOwner(dpy, s_selection) == s_traywin)
        XSetSelectionOwner(dpy, s_selection, None, CurrentTime);
    gdraw_forget(s_traywin);
    XDestroyWindow(dpy, s_traywin);
    tray_stop_applets();
    s_traywin = None;
    s_icon_count = 0;
    s_selection_owned = false;
    s_cv_w = s_cv_h = 0;
}

/*
 * applet_tray_draw() — position the host window at the layout-assigned
 * cursor; icons paint themselves as child windows, so the applet does
 * not draw decorative placeholders.  The next layout pass re-reads
 * applet_tray_width(), so the neighbors (clock) shift when an icon
 * docks or undocks.
 */
int applet_tray_draw(Window w, int x)
{
    (void)w;
    if (!s_traywin || !s_selection_owned)
        return x;
    s_pos_x = x;
    tray_layout();
    return x + applet_tray_width();
}
