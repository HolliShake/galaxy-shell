/*
 * tray.c — the XEmbed system-tray host (Applets/).
 *
 * Owns the screen's _NET_SYSTEM_TRAY selection and embeds legacy
 * XEmbed icons (GTK status icons, Qt, nm-applet when it falls back to
 * GtkStatusIcon) into a compact, styled panel-side container.  The
 * StatusNotifierItem host (Applets/sni.c) merges its icons into the
 * same module.
 *
 * How the pieces fit together:
 *
 *   dock requests   Clients ask for docking with a SYSTEM_TRAY_REQUEST_DOCK
 *                   client message, addressed either to the tray selection
 *                   owner (the form GTK and Qt use) or to the root window
 *                   (the form of the original specification).  Both are
 *                   accepted; the plug is reparented into the host window and
 *                   acknowledged with an _XEMBED EMBEDDED_NOTIFY.
 *   visibility      A plug is shown while its _XEMBED_INFO property carries
 *                   the XEMBED_MAPPED flag.  The host — not the client — maps
 *                   and unmaps the plug, and never guesses: the echo of our
 *                   own XUnmapWindow is ignored, so an icon hidden by the
 *                   200 px cap can come back later.
 *   stacking        The host is a separate override-redirect window of the
 *                   XWayland server.  Its composited surface is placed by
 *                   the backend over the strip this module paints on its
 *                   own scene canvas (the two share one rectangle: the
 *                   canvas carries the panel styling + the SNI icons, the
 *                   X window carries the embedded plugs on top).
 *   event ownership tray_dispatch() consumes every X event of the host and
 *                   of its plugs (delivered through our own XWayland
 *                   connection), so the compositor never frames a plug;
 *                   the SNI zone's presses arrive through the shell's own
 *                   surface and router.
 *   applets         nm-applet and pasystray are started with the tray and
 *                   supervised: a crash or a failed start is followed by a
 *                   restart after an exponential delay, while a clean exit
 *                   after a stable life is taken for a deliberate quit.
 */
#include "applets.h"
#include "galaxy/cairo_draw.h"
#include "galaxy/wayland_internal.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/resource.h>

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

/*
 * Applet supervision.  A tray applet that dies is restarted after
 * TRAY_RESTART_MIN_MS; the wait doubles after every consecutive failure up
 * to TRAY_RESTART_MAX_MS, so an applet that cannot start for a real reason
 * (no session bus, a missing service) no longer flaps at one launch per
 * second.  A run of TRAY_RECOVER_MS counts as a success and clears the
 * failure count.  An applet that exits cleanly after living at least
 * TRAY_STABLE_MS is assumed to have been quit on purpose — pasystray has a
 * "Quit" entry — and is left alone for the rest of the session.
 */
#define TRAY_RESTART_MIN_MS  1000
#define TRAY_RESTART_MAX_MS 30000
#define TRAY_RECOVER_MS     30000
#define TRAY_STABLE_MS      10000
/* An instance we did not start leaves no exit status behind; wait this long
 * before starting one, so a service that is restarting itself is not
 * doubled. */
#define TRAY_GONE_GRACE_MS   2000

enum { SYSTEM_TRAY_REQUEST_DOCK = 0, XEMBED_EMBEDDED_NOTIFY = 0,
       XEMBED_MAPPED = 1 };

/*
 * One embedded XEmbed client.  <visible> is what the client wants (its
 * _XEMBED_INFO flags); <shown> is what the host currently does with it.
 * The two differ while an icon wants to be seen but the tray is full.
 */
typedef struct {
    Window win;
    bool visible;
    bool shown;
} TrayIcon;

/* One supervised tray applet; see the supervision comment above. */
typedef struct {
    const char *name;              /* executable; also its /proc comm name  */
    const char *role;             /* what it provides, for diagnostics      */
    pid_t pid;                     /* supervisor we forked; 0 = none         */
    int status_fd;                 /* its exit-status pipe; -1 = none        */
    unsigned long started_ms;      /* when our instance was started          */
    unsigned failures;             /* consecutive failed starts              */
    unsigned long next_try_ms;     /* earliest time of the next start        */
    bool running;                  /* seen by the latest /proc scan          */
    bool other_display;             /* an instance runs on another display     */
    unsigned long gone_ms;         /* 0 = seen running; else when it went   */
    bool user_quit;                /* exited cleanly: stay down              */
} TrayApplet;

static Window s_traywin;          /* the XEmbed host (an XWayland window)  */
static GWindow s_surf;           /* the strip's own scene canvas          */
static bool s_tray_pending;      /* XWayland not up when tray_init ran    */
static Visual *s_argb_visual;    /* a 32-bit visual on the XWayland display */
static Colormap s_argb_cmap;
static Atom s_selection, s_manager, s_opcode, s_orientation;
static Atom s_visual, s_xembed, s_xembed_info;
static TrayIcon s_icons[TRAY_MAX_ICONS];
static int s_icon_count;
static bool s_selection_owned;

static TrayApplet s_applets[] = {
    { .name = "nm-applet", .role = "network", .status_fd = -1 },
    { .name = "pasystray", .role = "audio",   .status_fd = -1 },
};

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
static TrayIcon *tray_find_icon(Window w);

static int tray_pad_left(void)
{
    /* Powerline: the chevron container's tail notch cuts
     * applet_status_chevron_depth() px into the window's left edge at
     * mid-height (filled by the previous status segment's head slant
     * through the transparent host), so the icons need at least that
     * much padding to clear it — the old fixed 12 undershot the up to
     * 16 px notch on tall panels and the first icon clipped into the
     * wedge. */
    return applet_status_powerline()
        ? applet_status_chevron_depth() : TRAY_PAD_LEFT;
}

static int tray_pad_right(void)
{
    /* Same for the head slant at the right edge: the fill reaches the
     * window edge only at mid-height, so the last icon needs depth px
     * to stay clear of the slant at every row. */
    return applet_status_powerline()
        ? applet_status_chevron_depth() : TRAY_PAD_RIGHT;
}

/* ------------------------------------------------------------------ */
/* Applet discovery and supervision                                     */
/* ------------------------------------------------------------------ */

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

/*
 * tray_scan_applets() — one pass over /proc answering, for every applet:
 * is a process of that name running on this display?  A process of the
 * name on another display means a second instance needs a private
 * session bus to register with our watcher instead of fighting for the
 * bus name.  All applets are looked up in the same pass, since this
 * runs on every maintenance tick.
 */
static void tray_scan_applets(void)
{
    size_t count = sizeof s_applets / sizeof s_applets[0];
    DIR *proc = opendir("/proc");
    if (!proc)
        return;                            /* keep the previous observation */

    for (size_t i = 0; i < count; i++) {
        s_applets[i].running = false;
        s_applets[i].other_display = false;
    }
    size_t found = 0;
    struct dirent *entry;
    while (found < count && (entry = readdir(proc))) {
        if (!isdigit((unsigned char)entry->d_name[0]))
            continue;
        char path[64];
        snprintf(path, sizeof path, "/proc/%.20s/comm", entry->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        char process_name[64] = "";
        bool found_name = fgets(process_name, sizeof process_name, f) != nullptr;
        fclose(f);
        if (!found_name)
            continue;
        process_name[strcspn(process_name, "\n")] = '\0';
        for (size_t i = 0; i < count; i++) {
            if (strcmp(process_name, s_applets[i].name) != 0)
                continue;
            if (process_uses_display(entry->d_name)) {
                s_applets[i].running = true;
                found++;
            } else {
                s_applets[i].other_display = true;
            }
        }
    }
    closedir(proc);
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

/* The restart delay after <failures> consecutive failed starts. */
static unsigned long tray_backoff_ms(unsigned failures)
{
    unsigned long delay = TRAY_RESTART_MIN_MS;
    for (unsigned i = 1; i < failures && delay < TRAY_RESTART_MAX_MS; i++)
        delay *= 2;
    if (delay > TRAY_RESTART_MAX_MS)
        delay = TRAY_RESTART_MAX_MS;
    return delay;
}

/* "exited with status 1", "was killed by signal 15", … for diagnostics. */
static const char *tray_exit_text(int status, char *buf, size_t size)
{
    if (WIFSIGNALED(status))
        snprintf(buf, size, "was killed by signal %d", WTERMSIG(status));
    else if (WIFEXITED(status))
        snprintf(buf, size, "exited with status %d", WEXITSTATUS(status));
    else
        snprintf(buf, size, "ended without an exit status");
    return buf;
}

/*
 * tray_close_fds() — drop what a forked applet must not inherit: every
 * descriptor above stderr except <keep> (the status pipe the supervisor
 * still writes to; -1 for none).  Without this the applet keeps a duplicate
 * of the shell's X and D-Bus sockets, and the X server and the bus take the
 * shell for alive as long as an applet runs: after a crash the dead shell's
 * panel and tray selection stayed on screen and owned, and a restarted shell
 * found the tray taken by a ghost.  The /proc listing is exact; its own
 * directory handle is skipped and closed again.
 */
static void tray_close_fds(int keep)
{
    DIR *fds = opendir("/proc/self/fd");
    if (fds) {
        struct dirent *entry;
        int own = dirfd(fds);
        while ((entry = readdir(fds)))
            if (isdigit((unsigned char)entry->d_name[0])) {
                int fd = atoi(entry->d_name);
                if (fd > STDERR_FILENO && fd != keep && fd != own)
                    close(fd);
            }
        closedir(fds);
        return;
    }
    struct rlimit nofile;           /* no /proc: the table's declared size */
    if (getrlimit(RLIMIT_NOFILE, &nofile) != 0 || nofile.rlim_cur == RLIM_INFINITY)
        return;
    int last = nofile.rlim_cur > 65536 ? 65536 : (int)nofile.rlim_cur;
    for (int fd = STDERR_FILENO + 1; fd < last; fd++)
        if (fd != keep)
            close(fd);
}

/*
 * tray_applet_exec() — the applet side of a launch: a plain X11 session
 * environment, stdin/stdout parked on /dev/null (stderr stays connected
 * so an applet's own diagnostics reach the session log) and the exec.
 * Called from forked children only; never returns.
 */
static void tray_applet_exec(const char *name, bool private_bus)
{
    tray_close_fds(-1);             /* the status pipe is the supervisor's */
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
    /* The icon and GTK themes reach the supervised applets through the
     * shell's XSETTINGS (Net/ThemeName / Net/IconThemeName), which is
     * the one source of truth; GTK_THEME is only the fallback channel
     * GTK also reads — belt and suspenders for a child whose XSETTINGS
     * handshake did not land.  Overwrite, so the value is exactly the
     * CONFIGURED theme ([gtk] theme): an inherited stale GTK_THEME
     * used to silently win over the config and give the applet a
     * different theme than its menus (see the XSETTINGS publication in
     * Backend/backend_x11.c — both read the same key). */
    const char *gtk_theme = cfg_str("gtk.theme", DEFAULT_CONFIG_GTK_THEME);
    if (gtk_theme && *gtk_theme &&
            setenv("GTK_THEME", gtk_theme, 1) != 0) {
        perror(GALAXY_NAME ": could not export GTK_THEME for tray applet");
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
    if (private_bus)
        /* another instance of the same applet owns its bus name on the
         * session bus: give this one a bus of its own */
        execlp("dbus-run-session", "dbus-run-session", "--", name,
               (char *)nullptr);
    else
        execlp(name, name, (char *)nullptr);
    perror(GALAXY_NAME ": could not execute tray applet");
    _exit(127);
}

/*
 * tray_launch_applet() — start <app> detached, through a small supervisor.
 *
 * The shell ignores SIGCHLD (Common/util.c), which auto-reaps every child
 * and discards its exit status.  So the applet is not forked directly:
 * the child we fork becomes a supervisor that starts a new session, runs
 * the applet, waits for it (SIGCHLD restored to its default, which makes
 * the status collectable) and writes that one status word to a pipe
 * before exiting.  tray_applet_collect() reads it on a later tick.  Both
 * ends are close-on-exec: the applet inherits neither, and the pipe
 * reaches EOF the moment the supervisor is gone.  Neither of them keeps a
 * descriptor of the shell itself (tray_close_fds), so a shell that dies
 * takes its windows and selections with it instead of leaving a ghost
 * panel and a ghost tray owner on the screen.
 */
static void tray_launch_applet(TrayApplet *app, bool private_bus)
{
    int status_pipe[2];
    if (pipe(status_pipe) != 0) {
        perror(GALAXY_NAME ": could not create the tray applet status pipe");
        app->next_try_ms = now_ms() + TRAY_RESTART_MAX_MS;
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(status_pipe[0]);
        close(status_pipe[1]);
        perror(GALAXY_NAME ": could not start tray applet");
        app->next_try_ms = now_ms() + TRAY_RESTART_MAX_MS;
        return;
    }
    if (pid == 0) {
        close(status_pipe[0]);
        fcntl(status_pipe[1], F_SETFD, FD_CLOEXEC);
        tray_close_fds(status_pipe[1]);   /* the applet starts with a clean table */
        /* a supervisor has no business reacting to the shell's signals */
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        if (setsid() < 0) {
            perror(GALAXY_NAME ": could not detach tray applet");
            _exit(126);
        }
        signal(SIGCHLD, SIG_DFL);
        pid_t app_pid = fork();
        if (app_pid == 0)
            tray_applet_exec(app->name, private_bus);   /* never returns */
        int status = 0;
        if (app_pid < 0) {
            perror(GALAXY_NAME ": could not start tray applet");
            _exit(126);
        }
        while (waitpid(app_pid, &status, 0) < 0 && errno == EINTR)
            ;
        if (write(status_pipe[1], &status, sizeof status) != (ssize_t)sizeof status)
            _exit(125);                     /* EOF without a status = failure */
        _exit(0);
    }
    close(status_pipe[1]);
    /* The status is collected from the main loop (tray_tick), so the read
     * end must never block it: a plain read() waits here until the applet
     * exits, and freezes the whole shell — no input at all — meanwhile. */
    if (fcntl(status_pipe[0], F_SETFL, O_NONBLOCK) != 0 ||
            fcntl(status_pipe[0], F_SETFD, FD_CLOEXEC) != 0) {
        perror(GALAXY_NAME ": could not set up the tray applet status pipe");
        close(status_pipe[0]);
        return;
    }
    app->pid = pid;
    app->status_fd = status_pipe[0];
    app->started_ms = now_ms();
    app->gone_ms = 0;
}

/*
 * tray_applet_collect() — a launched applet has ended: pick up its exit
 * status and decide what happens next (see the supervision comment).
 * <now> is the caller's clock reading, so the delay bookkeeping stays
 * consistent across the tick.
 */
static void tray_applet_collect(TrayApplet *app, unsigned long now)
{
    int status = 0;
    ssize_t n = read(app->status_fd, &status, sizeof status);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return;                            /* the supervisor is still waiting */

    close(app->status_fd);
    app->status_fd = -1;
    app->pid = 0;
    app->running = false;
    app->gone_ms = now;
    if (n != (ssize_t)sizeof status)
        status = 127 << 8;                  /* supervisor died before reporting */

    unsigned long lived = app->started_ms ? now - app->started_ms : 0;
    bool clean = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (clean && lived >= TRAY_STABLE_MS) {
        app->user_quit = true;
        fprintf(stderr, GALAXY_NAME ": %s exited on its own; start it again "
                "to get its tray icon back\n", app->name);
        return;
    }

    /* a long-lived instance that still failed gets a fresh count */
    app->failures = lived >= TRAY_RECOVER_MS ? 1 : app->failures + 1;
    unsigned long delay = tray_backoff_ms(app->failures);
    app->next_try_ms = now + delay;
    char how[64];
    fprintf(stderr, GALAXY_NAME ": tray applet %s %s after %lu ms; "
            "restarting in %lu ms\n", app->name,
            tray_exit_text(status, how, sizeof how), lived, delay);
}

/*
 * tray_start_applet() — make sure <app> has an instance on this display.
 * An instance that is already running may have come up before the tray
 * did and failed to find one; the manager announcement lets it dock.
 */
static void tray_start_applet(TrayApplet *app)
{
    if (app->running) {
        tray_announce_manager();
        XFlush(dpy);
        return;
    }
    if (!executable_in_path(app->name)) {
        fprintf(stderr, GALAXY_NAME
                ": %s is not installed; %s tray controls are unavailable\n",
                app->name, app->role);
        return;
    }
    if (app->other_display && executable_in_path("dbus-run-session")) {
        tray_launch_applet(app, true);
        return;
    }
    if (app->other_display)
        fprintf(stderr, GALAXY_NAME
                ": %s is active on another display, but dbus-run-session "
                "is unavailable; a second instance may not start\n", app->name);
    tray_launch_applet(app, false);
}

/*
 * tray_applet_check() — the per-tick decision for one applet: pick up the
 * exit of an instance we launched, and start a new one when the applet is
 * gone and the delay has elapsed.  Order of the guards matters:
 *
 *   1. a running instance settles it;
 *   2. an applet the user quit stays down;
 *   3. a launched instance that has not reported its exit is alive — the
 *      /proc scan cannot see it until the applet has exec'd;
 *   4. an instance that just vanished gets a grace period (restart races);
 *   5. the exponential delay after failures.
 */
static void tray_applet_check(TrayApplet *app, unsigned long now)
{
    if (app->status_fd >= 0)
        tray_applet_collect(app, now);

    if (app->running) {
        app->gone_ms = 0;
        if (app->failures && app->started_ms &&
                now - app->started_ms >= TRAY_RECOVER_MS)
            app->failures = 0;
        return;
    }
    if (app->user_quit || app->status_fd >= 0)
        return;
    if (!app->gone_ms) {                   /* first tick without it */
        app->gone_ms = now;
        return;
    }
    if (now - app->gone_ms < TRAY_GONE_GRACE_MS || now < app->next_try_ms)
        return;
    if (executable_in_path(app->name))
        tray_start_applet(app);
}

/* ------------------------------------------------------------------ */
/* Icons and layout                                                     */
/* ------------------------------------------------------------------ */

static TrayIcon *tray_find_icon(Window w)
{
    for (int i = 0; i < s_icon_count; i++)
        if (s_icons[i].win == w)
            return &s_icons[i];
    return nullptr;
}

/*
 * tray_icon_mapped() — does the plug's _XEMBED_INFO carry XEMBED_MAPPED?
 * XEmbed hands the mapping decision to the embedder through this flag.
 * A plug without the property (a client that predates the convention) is
 * taken as visible; a docked plug without the flag is kept unmapped
 * until the client raises it or maps itself.
 */
static bool tray_icon_mapped(Window w)
{
    Atom type = None;
    int format = 0;
    unsigned long nitems = 0, bytes_after = 0;
    unsigned char *data = nullptr;
    bool mapped = true;
    if (XGetWindowProperty(dpy, w, s_xembed_info, 0, 2, False, XA_CARDINAL,
                           &type, &format, &nitems, &bytes_after,
                           &data) == Success) {
        if (data && type == XA_CARDINAL && format == 32 && nitems >= 2)
            mapped = (((unsigned long *)data)[1] & XEMBED_MAPPED) != 0;
        if (data)
            XFree(data);
    }
    return mapped;
}

/* How many icons fit in the capped zone. */
static int tray_max_fit(void)
{
    int max_fit = (TRAY_MAX_W - tray_pad_left() - tray_pad_right() +
                   TRAY_ICON_GAP) / (TRAY_ICON_SIZE + TRAY_ICON_GAP);
    return max_fit < 1 ? 1 : max_fit;
}

/* The width the visible (slotted) icons use; 0 when there is none. */
static int tray_visible_count(void)
{
    int visible = 0;
    for (int i = 0; i < s_icon_count && visible < tray_max_fit(); i++)
        if (s_icons[i].visible)
            visible++;
    return visible ? tray_pad_left() + visible * TRAY_ICON_SIZE +
           tray_pad_right() + (visible - 1) * TRAY_ICON_GAP : 0;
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
        width += (width ? TRAY_ICON_GAP : tray_pad_left()) +
                 sni_icons * TRAY_ICON_SIZE + tray_pad_right();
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
 *
 * Every visible icon up to the cap gets a 22 px slot and is mapped; the
 * others are unmapped.  <shown> is cleared before XUnmapWindow so the
 * UnmapNotify echo can be told from a plug withdrawing itself.
 */
static void tray_layout(void)
{
    if (!s_traywin || !s_selection_owned)
        return;

    /* XEmbed slots, then StatusNotifierItem icons after them — the
     * modern (SNI) and legacy (XEmbed) trays share one module. */
    int xembed = tray_visible_count();      /* 0 = none; incl. padding */
    int sni_icons = sni_count();
    int width = 0;
    if (xembed)
        width += xembed;
    if (sni_icons) {
        width += xembed ? TRAY_ICON_GAP : tray_pad_left();
        width += sni_icons * TRAY_ICON_SIZE + tray_pad_right();
    }
    if (!width) {
        XMoveResizeWindow(dpy, s_traywin, sw + 1, 0, 1,
                          (unsigned)panel_height());
        XMapWindow(dpy, s_traywin);
        backend_surface_unmap(s_surf);
        galaxy_xwayland_place_tray(s_traywin, sw + 1, 0, 1,
                                   panel_height());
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
    /* keep the backend's scene placement of the host in step */
    galaxy_xwayland_place_tray(s_traywin, x, 0, width, H);

    /* Keep the strip's scene canvas the same size as the module. */
    backend_surface_configure(s_surf, x, 0, width, H);
    if (width != s_cv_w || H != s_cv_h) {
        gdraw_resize(s_surf, width, H);
        galaxy_cairo_resize(s_surf, width, H);
        s_cv_w = width;
        s_cv_h = H;
    }

    gdraw_fill(s_surf, gcolor(0, 0, 0, 0), 0, 0, width, H);
    if (applet_status_powerline()) {
        int depth = applet_status_chevron_depth();
        GalaxyPoint points[6] = {
            { 0, 0 },
            { width - depth, 0 },
            { width, H / 2 },
            { width - depth, H },
            { 0, H },
            { depth, H / 2 },
        };
        gdraw_polygon(s_surf, points, 6, theme_color(PAL_AQUA));
    } else {
        gdraw_panel_module(s_surf, 0, (H - 24) / 2, width, 24, PAL_AQUA);
    }

    int slot = 0;
    int max_fit = tray_max_fit();
    for (int i = 0; i < s_icon_count; i++) {
        TrayIcon *icon = &s_icons[i];
        if (icon->visible && slot < max_fit) {
            int ix = tray_pad_left() + slot * (TRAY_ICON_SIZE + TRAY_ICON_GAP);
            int iy = (panel_height() - TRAY_ICON_SIZE) / 2;
            /* plugs position INSIDE the host window's X space */
            XMoveResizeWindow(dpy, icon->win,
                              ix, iy, TRAY_ICON_SIZE, TRAY_ICON_SIZE);
            if (!icon->shown)
                XMapWindow(dpy, icon->win);
            icon->shown = true;
            slot++;
        } else if (icon->shown) {           /* hidden by the cap or withdrawn */
            icon->shown = false;            /* before the request: the echo
                                               must not look like a withdrawal */
            XUnmapWindow(dpy, icon->win);
        }
    }

    /* where the SNI zone starts (window-local): right after the
     * XEmbed icons' zone, minus its trailing padding */
    s_xembed_end = xembed
        ? xembed - tray_pad_right() + TRAY_ICON_GAP
        : tray_pad_left();

    gdraw_flush(s_surf);
    if (sni_icons)
        sni_paint(s_surf, s_xembed_end,
                  (panel_height() - TRAY_ICON_SIZE) / 2);

    backend_surface_map(s_surf);
    XMapWindow(dpy, s_traywin);
}

/*
 * tray_relayout() — re-slot the icons after a change and ask the panel
 * for a fresh layout (the right segment's width changed, so the clock
 * and friends must shift).  panel_update() calls back into
 * applet_tray_draw()/tray_layout() — safe: tray_layout() never calls
 * panel_update() itself, so there is no recursion.
 */
static void tray_relayout(void)
{
    tray_layout();
    panel_update();
}

/* A plug asked to be seen (or not); re-slot only when that changed. */
static void tray_set_icon_visible(TrayIcon *icon, bool visible)
{
    if (icon->visible == visible)
        return;
    icon->visible = visible;
    tray_relayout();
}

/*
 * tray_remove_icon() — forget a plug.  <reparent> additionally hands it
 * back to the root (a managed exit; a destroyed window has no parent
 * to return to).
 */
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

/*
 * tray_configure_notify() — answer a plug's redirected ConfigureRequest.
 * The slot owns a plug's geometry, so the request is not granted; ICCCM
 * 4.1.5 then requires a synthetic ConfigureNotify with the geometry in
 * force, or the client would wait for an answer that never comes (GtkPlug
 * sizes itself and places its tooltips from these events).
 */
static void tray_configure_notify(Window w)
{
    XWindowAttributes wa;
    xtrap_push();                          /* the plug may have died meanwhile */
    bool have = XGetWindowAttributes(dpy, w, &wa) != 0;
    xtrap_pop();

    XEvent ev = {0};
    ev.xconfigure.type = ConfigureNotify;
    ev.xconfigure.display = dpy;
    ev.xconfigure.event = w;
    ev.xconfigure.window = w;
    ev.xconfigure.send_event = True;
    ev.xconfigure.override_redirect = have ? wa.override_redirect : False;
    ev.xconfigure.x = have ? wa.x : 0;
    ev.xconfigure.y = have ? wa.y : 0;
    ev.xconfigure.width = have ? wa.width : TRAY_ICON_SIZE;
    ev.xconfigure.height = have ? wa.height : TRAY_ICON_SIZE;
    ev.xconfigure.border_width = have ? wa.border_width : 0;
    XSendEvent(dpy, w, False, StructureNotifyMask, &ev);
}

/*
 * tray_dock_icon() — embed a client window in the tray host.
 *
 * A plug that was already mapped when it asked for docking reached the
 * window manager first and got a frame; that frame is dropped here,
 * before the reparenting, so no later event can hand the plug back to
 * the root.  The _XEMBED EMBEDDED_NOTIFY tells the plug where it landed
 * (most toolkits map themselves only after it); the _XEMBED_INFO flags
 * then decide whether the host shows it right away.
 */
static void tray_dock_icon(Window w)
{
    if (!w || w == root || w == s_traywin || !s_selection_owned)
        return;
    if (tray_find_icon(w) || s_icon_count >= TRAY_MAX_ICONS)
        return;

    XWindowAttributes wa;
    xtrap_push();                          /* a request for a dead window */
    bool have = XGetWindowAttributes(dpy, w, &wa) != 0;
    xtrap_pop();
    if (!have || wa.class != InputOutput)
        return;

    Client *c = wm_find_client(w);
    bool framed = c != nullptr;
    if (c)
        wm_unmanage(c, false);             /* it belongs in the tray now */

    XSelectInput(dpy, w, StructureNotifyMask | PropertyChangeMask);
    XAddToSaveSet(dpy, w);                 /* survive us if we crash */
    XSetWindowBorderWidth(dpy, w, 0);
    XReparentWindow(dpy, w, s_traywin, 0, 0);

    TrayIcon *icon = &s_icons[s_icon_count++];
    icon->win = w;
    icon->visible = tray_icon_mapped(w);
    /* A plug that was already mapped (it was a framed client, or it
     * mapped itself before asking) starts hidden inside the host; the
     * layout below maps it again when its XEMBED_MAPPED flag allows. */
    if (framed || wa.map_state == IsViewable)
        XUnmapWindow(dpy, w);
    icon->shown = false;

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

    tray_relayout();
}

/*
 * tray_init() — claim the per-screen tray selection and announce the
 * XEmbed manager to clients on the root window.  Then make sure the two
 * tray applets the desktop depends on are running.
 */
void tray_init(void)
{
    /* XWayland may not be up yet (the server is spawned asynchronously):
     * remember the request and come back when the connection exists —
     * backend_xwayland_connect() calls tray_reconnect() then. */
    if (!dpy) {
        s_tray_pending = true;
        return;
    }
    s_tray_pending = false;
    char name[64];
    snprintf(name, sizeof name, "_NET_SYSTEM_TRAY_S%d", nscreen);
    s_selection = XInternAtom(dpy, name, False);
    s_manager = XInternAtom(dpy, "MANAGER", False);
    s_opcode = XInternAtom(dpy, "_NET_SYSTEM_TRAY_OPCODE", False);
    s_orientation = XInternAtom(dpy, "_NET_SYSTEM_TRAY_ORIENTATION", False);
    s_visual = XInternAtom(dpy, "_NET_SYSTEM_TRAY_VISUAL", False);
    s_xembed = XInternAtom(dpy, "_XEMBED", False);
    s_xembed_info = XInternAtom(dpy, "_XEMBED_INFO", False);

    /* a 32-bit visual on the XWayland display for the transparent host */
    XVisualInfo vinfo;
    if (XMatchVisualInfo(dpy, nscreen, 32, TrueColor, &vinfo)) {
        s_argb_visual = vinfo.visual;
        s_argb_cmap = XCreateColormap(dpy, root, vinfo.visual, AllocNone);
    }

    XSetWindowAttributes attrs = {0};
    attrs.override_redirect = True;
    attrs.event_mask = SubstructureRedirectMask | SubstructureNotifyMask |
                       StructureNotifyMask | PropertyChangeMask |
                       ButtonPressMask | ButtonReleaseMask |
                       PointerMotionMask | LeaveWindowMask;
    attrs.border_pixel = 0;
    if (s_argb_visual) {
        attrs.colormap = s_argb_cmap;
        attrs.background_pixel = 0;   /* fully transparent: the strip this
                                       * module paints lives UNDER the X
                                       * host on our own scene canvas, so
                                       * the host shows only the plugs */
        s_traywin = XCreateWindow(dpy, root, 0, 0, 1,
                                  panel_height(), 0, 32, InputOutput,
                                  s_argb_visual,
                                  CWEventMask | CWBackPixel |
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

    /* the strip this module paints: our own scene canvas surface */
    GalaxySurfaceDesc desc = surface_desc(0, 0, 1, panel_height(),
                                          GEM_EXPOSE | GEM_PRESS |
                                          GEM_RELEASE | GEM_MOTION,
                                          true, true);
    s_surf = backend_surface_create(&desc);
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

    /* NO passive button grab over the tray — deliberately.  The
     * legacy XEmbed plugs (GtkStatusIcon clients like nm-applet)
     * receive button presses through the X Input 2 selections GTK
     * makes on the plug window, INDEPENDENT of the core event mask
     * (a core XGetWindowAttributes shows no ButtonPressMask, yet the
     * real press reaches the applet — verified live).  A passive
     * XGrabButton on this host used to intercept those presses so a
     * synthetic press could be forwarded instead, on the theory that
     * the applet's fresh menu would otherwise eat the pending
     * release; but a synthetic XSendEvent press can never carry a
     * real grab, and the doubled (real-plus-synthetic) press made
     * applet menus pop and instantly deactivate on the next click
     * (the "nm-applet, pasystray not triggering when clicked"
     * report).  Without the grab the plugs get REAL input natively —
     * exactly what every stand-alone tray gives them — while the
     * SNI zone (drawn by this shell) still receives its presses
     * through the host's own ButtonPressMask selection below. */

    unsigned long orientation = 0;
    XChangeProperty(dpy, s_traywin, s_orientation, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&orientation, 1);
    /* XWayland always composites, so an ARGB visual is available
     * whenever the display has one (see tray_visual_setup). */
    unsigned long visual_id = XVisualIDFromVisual(
        s_argb_visual ? s_argb_visual : DefaultVisual(dpy, nscreen));
    XChangeProperty(dpy, s_traywin, s_visual,
                    XInternAtom(dpy, "VISUALID", False), 32,
                    PropModeReplace, (unsigned char *)&visual_id, 1);
    /* The embedder's own _XEMBED_INFO (version 0, no flags) is how a plug
     * tells an XEmbed-aware host from a plain reparenting window. */
    unsigned long embedder_info[2] = { 0, 0 };
    XChangeProperty(dpy, s_traywin, s_xembed_info, XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)embedder_info, 2);

    tray_announce_manager();
    tray_layout();
    XFlush(dpy);                              /* publish manager before app launch */
    tray_scan_applets();
    for (size_t i = 0; i < sizeof s_applets / sizeof s_applets[0]; i++)
        tray_start_applet(&s_applets[i]);
}

/*
 * tray_reconnect() — XWayland became ready after tray_init() ran: run
 * the deferred startup now.
 */
void tray_reconnect(void)
{
    if (s_tray_pending && dpy)
        tray_init();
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
 * tray_tick() — keep the tray services present.  The helpers are
 * detached from GalaxyShell, but a desktop session is barely usable when
 * one exits unexpectedly, so every applet is accounted for on the
 * panel's one-second maintenance tick (see tray_applet_check()).
 */
void tray_tick(void)
{
    if (!s_selection_owned)
        return;
    tray_scan_applets();
    unsigned long now = now_ms();
    for (size_t i = 0; i < sizeof s_applets / sizeof s_applets[0]; i++)
        tray_applet_check(&s_applets[i], now);
}

/*
 * tray_window() — return the root child used to host embedded icons.
 */
GWindow tray_window(void)
{
    return s_traywin;
}

/*
 * tray_surface() — the strip's scene canvas (the shell's own surface).
 * The SNI zone is drawn and clicked here; the plugs live on the X side.
 */
GWindow tray_surface(void)
{
    return s_surf;
}

/*
 * tray_owns_window() — is <w> the tray host or one of its plugs?  The
 * window manager leaves these alone: a plug is content of the bar, not a
 * toplevel application window.
 */
bool tray_owns_window(GWindow w)
{
    return w != None && (w == s_traywin || w == s_surf ||
                         tray_find_icon((Window)w) != nullptr);
}

/* The XWayland XID side of the ownership question: the compositor must
 * not adopt the host window as a managed client — the backend places
 * its surface over this module's strip instead.  The tray HOST window
 * only; docked XEmbed plugs are answered by tray_embeds_xwayland_window
 * (they are managed by this module's host, not the WM and not the
 * backend's scene chrome — routing them into the backend's host watch
 * used to tear the host scene node down again on every plug). */
bool tray_owns_xwayland_window(unsigned long xid)
{
    return xid != 0 && xid == s_traywin;
}

/* A docked XEmbed plug: the compositor must leave it alone entirely. */
bool tray_embeds_xwayland_window(unsigned long xid)
{
    return xid != 0 && xid != s_traywin &&
           tray_find_icon((Window)xid) != nullptr;
}

/*
 * tray_fill_fds() — the XWayland connection's fd (the XEmbed events).
 */
int tray_fill_fds(fd_set *set)
{
    (void)set;
    if (!dpy || !s_selection_owned)
        return -1;
    int fd = ConnectionNumber(dpy);
    if (fd >= 0)
        FD_SET(fd, set);
    return fd;
}

/*
 * tray_dispatch_pending() — drain the XWayland connection: every
 * queued X event goes through tray_dispatch (dock requests, plug
 * notifications, plug input echoes).
 */
void tray_dispatch_pending(void)
{
    if (!dpy || !s_selection_owned)
        return;
    while (XPending(dpy)) {
        XEvent e;
        XNextEvent(dpy, &e);
        tray_dispatch(&e);
    }
    XFlush(dpy);
}

/*
 * tray_restack() — raise the host window.  The host shares the bar's
 * strip but is its own window, so every raise of the panel must be
 * followed by this one or the full-width panel covers the tray slots.
 */
void tray_restack(void)
{
    if (s_traywin && s_selection_owned) {
        XRaiseWindow(dpy, s_traywin);
        /* the backend re-places the host's scene surface on top of the
         * client layer, next to this strip */
        galaxy_xwayland_raise_tray();
    }
    if (s_surf)
        backend_surface_raise(s_surf);
}

/*
 * tray_sni_zone_x() — screen x of the first StatusNotifierItem slot.
 * The menu popup anchors under it.  Meaningful only while the host
 * shows SNI icons; 0 otherwise.
 */
int tray_sni_zone_x(void)
{
    return s_traywin ? s_pos_x + s_xembed_end : 0;
}

/*
 * tray_dispatch() — handle XEmbed dock requests and the embedded
 * clients' map, size, property, reparent and destruction events, plus
 * the pointer events of the host's own StatusNotifierItem zone.
 *
 * Returns true when the event was the tray's business — the main loop
 * then stops there and the window manager never sees it (it used to
 * treat a plug's map request like any new toplevel).  What is consumed:
 *
 *   • a SYSTEM_TRAY_REQUEST_DOCK message, whichever window it was
 *     addressed to and whichever client sent it;
 *   • MapRequest / ConfigureRequest / ReparentNotify whose parent is the
 *     host, and every event of a window in the host's save set;
 *   • ButtonPress / MotionNotify / LeaveNotify on the host itself.
 *
 * The visibility rule: the _XEMBED_INFO flags and a map request make a
 * plug visible; a plug unmapping itself makes it invisible until it asks
 * again.  An unmap the host issued is recognised by <shown> and ignored.
 */

bool tray_dispatch(XEvent *e)
{
    if (!s_traywin)
        return false;

    switch (e->type) {
    case ClientMessage:
        if (e->xclient.message_type != s_opcode || e->xclient.format != 32)
            break;
        if (e->xclient.window != s_traywin && e->xclient.window != root)
            break;
        if (e->xclient.data.l[1] == SYSTEM_TRAY_REQUEST_DOCK) {
            tray_dock_icon((Window)e->xclient.data.l[2]);
            return true;
        }
        return true;                    /* BEGIN/END_MESSAGE: not ours, nor the WM's */

    case MapRequest: {
        if (e->xmaprequest.parent != s_traywin)
            break;
        TrayIcon *icon = tray_find_icon(e->xmaprequest.window);
        if (icon) {
            /* the plug maps itself inside the host: that is a request to be seen */
            tray_set_icon_visible(icon, true);
            return true;
        }
        break;
    }

    case ConfigureRequest:
        if (e->xconfigurerequest.parent != s_traywin)
            break;
        if (tray_find_icon(e->xconfigurerequest.window)) {
            tray_configure_notify(e->xconfigurerequest.window);
            return true;
        }
        break;

    case PropertyNotify:
        if (e->xproperty.atom == s_xembed_info) {
            TrayIcon *icon = tray_find_icon(e->xproperty.window);
            if (icon) {
                tray_set_icon_visible(icon, tray_icon_mapped(icon->win));
                return true;
            }
        }
        break;

    case UnmapNotify: {
        TrayIcon *icon = tray_find_icon(e->xunmap.window);
        if (icon && icon->shown) {          /* the plug withdrew itself */
            icon->shown = false;
            tray_set_icon_visible(icon, false);
        }
        if (icon)
            return true;
        break;
    }

    case DestroyNotify:
        if (tray_find_icon(e->xdestroywindow.window)) {
            tray_remove_icon(e->xdestroywindow.window, false);
            return true;
        }
        break;

    case ReparentNotify:
        if (e->xreparent.window == s_traywin)
            break;                          /* the host itself moved */
        if (e->xreparent.parent == s_traywin)
            return true;                    /* a plug landed in the host */
        if (tray_find_icon(e->xreparent.window)) {
            tray_remove_icon(e->xreparent.window, false);   /* taken away */
            return true;
        }
        break;

    case SelectionClear:
        if (e->xselectionclear.selection == s_selection) {
            s_selection_owned = false;
            tray_relayout();
            return true;
        }
        break;

    case ButtonPress:
    case ButtonRelease:
    case MotionNotify:
    case LeaveNotify:
        /* the SNI zone of the host window: clicks/wheel route to the
         * item, motion drives its tooltip dwell timer.  A press that
         * lands in the XEmbed zone is NONE OF OUR BUSINESS: the plug
         * under the pointer receives the real press itself through
         * the X Input 2 selections its toolkit made on the plug
         * window (the host also gets a core copy because it selects
         * ButtonPressMask — both deliveries are normal, and the
         * applet must never see a second, synthetic press on top of
         * the real one; the old forward made its menu pop and
         * instantly deactivate).  The event is consumed here so the
         * window manager never sees it either.
         *
         * SNI clicks open their popover on the RELEASE: the press arms
         * (sni_button), the release fires (sni_release).  A menu that
         * maps while the initiating button is still down gets its grab
         * cancelled by the pending release — the popover flashed away
         * under the finger, the "tray clicks do nothing" report.  The
         * host is a top-level override-redirect window, so these
         * releases were simply discarded before this mask was added —
         * nobody below or beside us was listening for them. */
        if (e->xany.window != s_traywin)
            break;
        if (e->type == LeaveNotify)
            sni_leave();
        else if (e->type == ButtonPress) {
            if (e->xbutton.x >= s_xembed_end)
                sni_button(e->xbutton.x, e->xbutton.y, s_xembed_end,
                           e->xbutton.button, e->xbutton.time);
        } else if (e->type == ButtonRelease) {
            if (getenv("GALAXY_SNI_DEBUG"))
                fprintf(stderr, GALAXY_NAME ": tray release x=%d y=%d "
                        "button=%u xembed_end=%d\n",
                        e->xbutton.x, e->xbutton.y, e->xbutton.button,
                        s_xembed_end);
            sni_release(e->xbutton.x, e->xbutton.y, e->xbutton.button);
        } else
            sni_motion(e->xmotion.x, s_xembed_end);
        return true;
    }
    return false;
}

/*
 * tray_shutdown() — release the tray selection and return icon windows to
 * the root. Tray applets are detached session services and survive a panel
 * restart so they can dock with the next tray manager.
 */
void tray_shutdown(void)
{
    for (size_t i = 0; i < sizeof s_applets / sizeof s_applets[0]; i++) {
        if (s_applets[i].status_fd >= 0) {
            close(s_applets[i].status_fd);   /* a later status report is dropped */
            s_applets[i].status_fd = -1;
            s_applets[i].pid = 0;
        }
    }
    if (!s_traywin)
        return;
    for (int i = 0; i < s_icon_count; i++) {
        XUnmapWindow(dpy, s_icons[i].win);
        XReparentWindow(dpy, s_icons[i].win, root, 0, 0);
        XRemoveFromSaveSet(dpy, s_icons[i].win);
    }
    if (XGetSelectionOwner(dpy, s_selection) == s_traywin)
        XSetSelectionOwner(dpy, s_selection, None, CurrentTime);
    XDestroyWindow(dpy, s_traywin);
    s_traywin = None;
    if (s_surf) {
        gdraw_forget(s_surf);
        backend_surface_destroy(s_surf);
        s_surf = 0;
    }
    s_icon_count = 0;
    s_selection_owned = false;
    s_cv_w = s_cv_h = 0;
}

/*
 * applet_tray_draw() — position the host window at the layout-assigned
 * cursor; icons paint themselves as child windows.  In powerline mode
 * tray_layout() paints a self-contained chevron container behind them.
 * The next layout pass re-reads applet_tray_width(), so the neighbors
 * shift when an icon docks or undocks.
 */
int applet_tray_draw(GWindow w, int x)
{
    (void)w;
    if (!s_traywin || !s_selection_owned)
        return x;
    s_pos_x = x;
    tray_layout();
    return x + applet_tray_width();
}
