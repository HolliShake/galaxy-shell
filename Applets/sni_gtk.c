/*
 * sni_gtk.c — the native-GTK DBusMenu popover (Applets/).
 *
 * The shell draws SNI menus itself (sni_menu.c) — pixel-perfect in the
 * Gruvbox canvas, but a pasystray or nm-applet menu rendered by the
 * shell can never look like what those GTK apps would show themselves:
 * their checkmarks, radio groups, fonts, icon sizes and hover states
 * come from the GTK theme.  So when a native-GTK helper binary is
 * available, the menu of a menu-bearing item is delegated to it: the
 * standalone GTK3 program Tools/galaxy-sni-menu, which connects to the
 * same session bus, fetches the item's com.canonical.dbusmenu layout
 * and shows it as a real GtkMenu — themed by the very GTK theme those
 * apps expect.  That is what "popovers respect the GTK theme" means:
 * not emulating GTK in Cairo, but letting GTK draw them.
 *
 * The helper is optional: built by `make` only when pkg-config finds
 * gtk+-3.0 (nothing in the shell itself links GTK).  It is looked up
 * through the GALAXY_SNI_GTK_HELPER override (how the test suite
 * fakes it), next to the shell's own executable and on PATH as
 * "galaxy-sni-menu"; when nothing is found the shell falls back to its
 * own drawn menu — exactly the behavior before this module.
 *
 * Spawn contract (argv): <bus name> <object path> <x> <y> <button>
 * <time>, where <x,y> are root-window coordinates and button/time
 * identify the initiating press. The helper owns the rest: it pops up
 * there, grabs, sends the AboutToShow/Event calls and exits when the
 * menu is dismissed. Like every launched app it is detached (setsid)
 * and started with a clean descriptor table, so it never keeps the
 * shell's X and D-Bus sockets open.
 *
 * FALLBACK (the "popover does not work on the bare metal" fix): the
 * spawn used to be fire-and-forget — a helper that could not start
 * (GTK runtime missing on a machine that never installed it, no
 * session bus, a display the helper could not open) or crashed before
 * showing anything left NOTHING on screen, because the shell had
 * already decided the menu was "handled".  Now the helper is handed a
 * readiness pipe on fd 3: it writes "R" once its GtkMenu is actually
 * mapped. A separate stderr pipe captures the helper's first startup
 * diagnostic, including errors emitted before main() by the dynamic
 * loader. EOF without readiness means the shell draws its own menu
 * instead of leaving the user with a dead click; the diagnostic is
 * shown on stderr and as an OSD message.
 */
#include "galaxy/galaxy.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

/* The double-spawn guard is OWNERSHIP, not a timer: the shell claims
 * the _GALAXY_SNI_MENU_S<n> selection on the tray host window the
 * moment it spawns the helper, and the helper transfers that ownership
 * onto its own menu window once the menu is mapped (the X server
 * releases it when the helper process exits, so a dismissed menu frees
 * the slot at once).  A click while ANYONE owns the selection means a
 * popover is up — or one is coming up: consume it, spawn nothing.  A
 * time-based guard could not know that: its window sometimes
 * swallowed the click that should have reopened a just-dismissed menu
 * (the "intermittent popup failure"), and it never guarded the gap
 * between spawn and first map. */
#define MENU_SELECTION_FMT "_GALAXY_SNI_MENU_S%d"

static Atom s_menu_selection;

static Atom menu_selection_atom(void)
{
    if (!s_menu_selection) {
        char name[64];
        snprintf(name, sizeof name, MENU_SELECTION_FMT, nscreen);
        s_menu_selection = XInternAtom(dpy, name, False);
    }
    return s_menu_selection;
}

/* a popover is up (the helper's menu) or one is in flight (tray host) */
static bool menu_owned(void)
{
    return XGetSelectionOwner(dpy, menu_selection_atom()) != None;
}

/* the shell's proxy claim while the spawn is in flight; the helper
 * takes it over onto its menu window when the menu maps */
static void menu_claim(void)
{
    XSetSelectionOwner(dpy, menu_selection_atom(), tray_window(),
                       CurrentTime);
}

/* nobody owns the popover slot: after a fallback, or for a helper that
 * never spoke the ownership protocol */
static void menu_release(void)
{
    XSetSelectionOwner(dpy, menu_selection_atom(), None, CurrentTime);
}

/* How long the shell waits for the helper's readiness status before it
 * gives up and draws the menu itself.  EOF/exit falls back IMMEDIATELY
 * (the helper is gone, nothing is coming); only a helper that is still
 * ALIVE AND STARTING gets this full window.  A real GTK program's
 * first spawn on a production machine can pay fontconfig cache
 * generation, the theme parse and cold page cache well past a second —
 * falling back at 900 ms made exactly those machines draw the menu
 * themselves ("the shell manually draws the popup menu") even though
 * a perfectly good native popover was a moment away.  2.5 s keeps the
 * drawn fallback appearing in well under the 60 s helper safety net
 * while every warm spawn (the common case, ~150-400 ms) is untouched.
 * The timeout still kills the helper — a late menu can never double
 * with the drawn fallback. */
#define HELPER_READY_TIMEOUT_MS 2500

/* ------------------------------------------------------------------ */
/* Helper lookup                                                       */
/* ------------------------------------------------------------------ */

/*
 * helper_path() — resolve the GTK popover helper into <out>.
 *
 * The GALAXY_SNI_GTK_HELPER override is authoritative: an override that
 * is not executable is a hard miss (no further search — the override is
 * what the tests point at).
 *
 * Next the helper is looked up NEXT TO THE SHELL'S OWN EXECUTABLE: a
 * dev tree runs ./galaxy from the source root with the helper sitting
 * in Tools/ next to it (and after `make install` both live together in
 * $(PREFIX)/bin).  Only relying on PATH used to miss exactly that
 * layout: the helper was built, but no Tools/ directory was on PATH, so
 * the shell silently fell back to drawing the menu itself — the popover
 * that "never" looked like GTK.  Candidates:
 *   <exe dir>/galaxy-sni-menu        (installed layout, $(PREFIX)/bin)
 *   <exe dir>/Tools/galaxy-sni-menu  (dev tree: shell at the root)
 * Finally "galaxy-sni-menu" is searched on PATH (the DM-launched
 * primary session finds the installed helper exactly this way).
 */
static bool helper_next_to_exe(char *out, size_t cap)
{
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0)
        return false;
    exe[n] = '\0';
    char *slash = strrchr(exe, '/');
    if (!slash)
        return false;
    *slash = '\0';                            /* the directory of the shell */

    static const char *const names[] = {
        "galaxy-sni-menu", "Tools/galaxy-sni-menu",
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char cand[PATH_MAX * 2];
        snprintf(cand, sizeof cand, "%s/%s", exe, names[i]);
        if (access(cand, X_OK) == 0) {
            snprintf(out, cap, "%s", cand);
            return true;
        }
    }
    return false;
}

static bool helper_path(char *out, size_t cap)
{
    const char *env = getenv("GALAXY_SNI_GTK_HELPER");
    if (env && *env) {
        if (access(env, X_OK) == 0) {
            snprintf(out, cap, "%s", env);
            return true;
        }
        return false;
    }
    if (helper_next_to_exe(out, cap))
        return true;

    const char *path_env = getenv("PATH");
    if (!path_env || !*path_env)
        return false;

    char dirs[4096];
    snprintf(dirs, sizeof dirs, "%s", path_env);
    char *dir = dirs;
    while (dir) {
        char *colon = strchr(dir, ':');
        if (colon)
            *colon = '\0';
        if (*dir) {                         /* empty PATH entries are cwd */
            char cand[PATH_MAX * 2];
            snprintf(cand, sizeof cand, "%s/galaxy-sni-menu", dir);
            if (access(cand, X_OK) == 0) {
                snprintf(out, cap, "%s", cand);
                return true;
            }
        }
        dir = colon ? colon + 1 : nullptr;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Readiness watch                                                     */
/* ------------------------------------------------------------------ */

/*
 * The one in-flight helper spawn. The helper writes "R" to fd 3 when
 * its menu is mapped; stderr is captured independently for a useful
 * fallback diagnosis. EOF without readiness means the popover is not
 * coming: fall back to the drawn menu.
 */
static struct {
    int      fd;                     /* the read end; -1 = none        */
    int      error_fd;               /* helper stderr; -1 = closed     */
    pid_t    pid;                    /* for a kill(), were it needed   */
    int      slot;                   /* the item to redraw for         */
    int      x, w;                   /* drawn-menu anchor (slot box)   */
    unsigned long deadline_ms;       /* give up drawing after this     */
    bool     warned;                /* this spawn already fell back   */
    bool     has_diagnostic;
    bool     diagnostic_complete;
    size_t   diagnostic_len;
    char     diagnostic[256];
} s_watch = { .fd = -1, .error_fd = -1 };

static void watch_clear_fd(void)
{
    if (s_watch.fd >= 0) {
        close(s_watch.fd);
        s_watch.fd = -1;
    }
    if (s_watch.error_fd >= 0) {
        close(s_watch.error_fd);
        s_watch.error_fd = -1;
    }
}

static void watch_read_stderr(void)
{
    if (s_watch.error_fd < 0)
        return;
    char bytes[256];
    for (;;) {
        ssize_t got = read(s_watch.error_fd, bytes, sizeof bytes);
        if (got > 0) {
            for (ssize_t i = 0; i < got && !s_watch.diagnostic_complete; i++) {
                if (bytes[i] == '\n') {
                    s_watch.diagnostic_complete = true;
                    break;
                }
                if (s_watch.diagnostic_len + 1 < sizeof s_watch.diagnostic) {
                    s_watch.diagnostic[s_watch.diagnostic_len++] = bytes[i];
                    s_watch.diagnostic[s_watch.diagnostic_len] = '\0';
                    s_watch.has_diagnostic = true;
                }
            }
            continue;
        }
        if (got == 0) {
            close(s_watch.error_fd);
            s_watch.error_fd = -1;
        } else if (errno == EINTR) {
            continue;
        }
        return;
    }
}

/*
 * watch_fail() — the helper will not produce a popover: say why and
 * draw the shell's own menu for the same item (the click still gets
 * its menu, the applet stays usable — nm-applet's networks keep being
 * reachable).  <why> goes to stderr AND the OSD: a bare-metal session
 * has no console attached to read log files from, so the diagnosis has
 * to be visible where the user is looking.
 */
static void watch_fail(const char *why)
{
    if (s_watch.warned)
        return;                            /* already fell back once */
    s_watch.warned = true;
    char detail[384];
    if (s_watch.has_diagnostic && s_watch.diagnostic[0])
        snprintf(detail, sizeof detail, "%s: %s", why, s_watch.diagnostic);
    else
        snprintf(detail, sizeof detail, "%s", why);
    /* the helper is not producing a popover: it must not produce a
     * LATE one either — a timed-out spawn that still mapped its menu
     * after the drawn fallback opened used to leave TWO menus on
     * screen (the other "intermittent" popover report).  Kill it and
     * free the ownership slot so the next click starts clean. */
    if (s_watch.pid > 0)
        kill(s_watch.pid, SIGTERM);
    menu_release();
    fprintf(stderr, GALAXY_NAME ": native-GTK tray menu unavailable (%s)"
            " — drawing the shell's own menu instead\n", detail);
    osd_message(GALAXY_NAME, detail);
    int slot = s_watch.slot;
    if (slot >= 0)
        sni_menu_open(slot, s_watch.x, 22 /* SNI icon width, as sni.c passes */);
}

/*
 * sni_gtk_watch_fds() / sni_gtk_dispatch() — the main loop's share of
 * the readiness contract: the pipe becomes readable (the byte, or EOF
 * when the helper exits early) or the deadline passes, and the shell
 * either forgets the spawn (the popover is up) or falls back.
 */
int sni_gtk_watch_fds(fd_set *set)
{
    if (s_watch.fd < 0 && s_watch.error_fd < 0)
        return -1;
    int maxfd = -1;
    if (s_watch.fd >= 0) {
        FD_SET(s_watch.fd, set);
        maxfd = s_watch.fd;
    }
    if (s_watch.error_fd >= 0) {
        FD_SET(s_watch.error_fd, set);
        if (s_watch.error_fd > maxfd)
            maxfd = s_watch.error_fd;
    }
    return maxfd;
}

void sni_gtk_dispatch(fd_set *readable)
{
    if (s_watch.error_fd >= 0 &&
            FD_ISSET(s_watch.error_fd, readable))
        watch_read_stderr();
    if (s_watch.fd >= 0 && FD_ISSET(s_watch.fd, readable)) {
        char status;
        ssize_t got = read(s_watch.fd, &status, 1);
        if (got == 1 && status == 'R') {
            close(s_watch.fd);
            s_watch.fd = -1;
            watch_read_stderr();
            /* the GtkMenu is mapped.  The helper claims the selection
             * before writing this byte; an older helper leaves our
             * proxy claim in place. */
            if (XGetSelectionOwner(dpy, menu_selection_atom()) ==
                    tray_window())
                menu_release();
            return;
        }
        if (got == 0) {
            watch_read_stderr();
            watch_clear_fd();
            watch_fail("helper exited before showing the menu");
        }
    }
    if (s_watch.fd >= 0 &&
            (long)(now_ms() - s_watch.deadline_ms) >= 0) {
        watch_read_stderr();
        watch_clear_fd();
        watch_fail("helper did not show a menu in time");
        /* the helper may still be mid-startup; it is detached and
         * exits by itself (its own 60 s safety net), so the session
         * is not held hostage either way */
    }
}

void sni_gtk_shutdown(void)
{
    watch_clear_fd();
    s_watch.slot = -1;
}

/* ------------------------------------------------------------------ */
/* Spawn                                                               */
/* ------------------------------------------------------------------ */

/*
 * close_fds() — the forked helper must not inherit the shell's X and
 * D-Bus sockets (same reasoning as the tray applets in tray.c: a ghost
 * helper would keep a dead shell's bus name and display alive).  /proc
 * gives the exact table; the rlimit scan is the fallback.  <keep> is
 * the readiness pipe's write end, already dup'd past the fd table the
 * helper keeps — fd 3, the conventional first free slot.
 */
static void close_fds(int keep)
{
    DIR *fds = opendir("/proc/self/fd");
    if (fds) {
        struct dirent *entry;
        int own = dirfd(fds);
        while ((entry = readdir(fds)))
            if (isdigit((unsigned char)entry->d_name[0])) {
                int fd = atoi(entry->d_name);
                if (fd > STDERR_FILENO && fd != own && fd != keep)
                    close(fd);
            }
        closedir(fds);
        return;
    }
    struct rlimit nofile;
    if (getrlimit(RLIMIT_NOFILE, &nofile) != 0 ||
            nofile.rlim_cur == RLIM_INFINITY)
        return;
    int last = nofile.rlim_cur > 65536 ? 65536 : (int)nofile.rlim_cur;
    for (int fd = STDERR_FILENO + 1; fd < last; fd++)
        if (fd != keep)
            close(fd);
}

/*
 * sni_gtk_menu_spawn() — hand the menu of the item in <slot> to the
 * native-GTK helper.  <px, py> are the press coordinates on the tray
 * host window (as sni_button receives them); they are translated to
 * root coordinates for the popup position.  Returns true when the helper
 * was launched (or was launched a moment ago — the guard window);
 * false when there is no helper to run and the caller should fall back
 * to its own drawn menu.
 *
 * The [tray] menu config gates it: "native" (the default) prefers
 * the GTK helper — a nm-applet/pasystray menu only looks right in the
 * GTK theme those applets themselves use — while "shell" forces the
 * shell's own DBusMenu canvas for every item.
 */
bool sni_gtk_menu_spawn(int slot, int px, int py, int fallback_x,
                        unsigned button, Time time)
{
    if (strcmp(cfg_str("tray.menu", DEFAULT_CONFIG_TRAY_MENU), "native") != 0)
        return false;                  /* [tray] menu = shell: own canvas */
    char service[256], path[256];
    char helper[8192];
    if (!sni_item_menu(slot, service, sizeof service, path, sizeof path) ||
            !service[0] || !path[0])
        return false;
    if (!helper_path(helper, sizeof helper)) {
        /* say it once: a missing helper is why the tray menus of
         * nm-applet/pasystray come out drawn by the shell instead of
         * themed by GTK — the most common mis-build out there */
        static bool warned = false;
        if (!warned) {
            warned = true;
            fprintf(stderr,
                    GALAXY_NAME ": no galaxy-sni-menu helper found — "
                    "tray menus (nm-applet, pasystray) will be drawn by "
                    "the shell itself; build Tools/galaxy-sni-menu with "
                    "the GTK3 development files installed to get "
                    "native-GTK menus\n");
        }
        return false;
    }

    /* a popover is already up (helper's menu) or one was just spawned
     * (our proxy claim on the tray host): consume the click — one
     * menu is coming.  This is the deterministic double-spawn guard. */
    if (menu_owned())
        return true;

    /* the click position in root coordinates: where the helper pops up */
    int root_x = px, root_y = py;
    if (tray_window() != None) {
        Window child;
        XTranslateCoordinates(dpy, tray_window(), root, px, py,
                              &root_x, &root_y, &child);
    } else {
        root_y = panel_height() - 6;        /* bar area: just inside it */
    }

    /* readiness says when the menu maps; a second pipe preserves
     * loader/GTK/D-Bus errors that used to disappear into /dev/null. */
    int ready[2];
    if (pipe(ready) != 0)
        return false;                       /* no readiness: do not risk it */
    int errors[2];
    if (pipe(errors) != 0) {
        perror(GALAXY_NAME ": could not capture GTK menu helper errors");
        close(ready[0]);
        close(ready[1]);
        return false;
    }

    char xs[16], ys[16], bs[16], ts[32];
    snprintf(xs, sizeof xs, "%d", root_x);
    snprintf(ys, sizeof ys, "%d", root_y);
    snprintf(bs, sizeof bs, "%u", button);
    snprintf(ts, sizeof ts, "%lu", (unsigned long)time);
    char *const argv[] = { helper, service, path, xs, ys, bs, ts, nullptr };

    pid_t pid = fork();
    if (pid < 0) {
        perror(GALAXY_NAME ": could not fork the GTK menu helper");
        close(ready[0]);
        close(ready[1]);
        close(errors[0]);
        close(errors[1]);
        return false;                       /* fall back to the drawn menu */
    }
    if (pid == 0) {
        close(ready[0]);
        close(errors[0]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        if (errors[1] != STDERR_FILENO) {
            dup2(errors[1], STDERR_FILENO);
            close(errors[1]);
        }
        /* the readiness pipe rides on fd 3 (dup2 past the clean table
         * the helper builds — close_fds(keep) preserves exactly it).
         * Tools/galaxy-sni-menu.c writes status there; the shell reads
         * "R" as "the popover exists". */
        if (ready[1] != 3) {
            dup2(ready[1], 3);
            close(ready[1]);
        }
        if (setenv("GDK_BACKEND", "x11", 1) != 0 ||
                unsetenv("WAYLAND_DISPLAY") != 0) {
            dprintf(STDERR_FILENO, "%s: could not configure the GTK display: %s\n",
                    GALAXY_NAME, strerror(errno));
            _exit(127);
        }
        /* the CONFIGURED theme reaches the helper explicitly: XSETTINGS
         * (Net/ThemeName, published from [gtk] theme) is the primary
         * channel, GTK_THEME the fallback — with overwrite, so a stale
         * inherited value cannot give the tray menus a different
         * theme than everything else on the desktop. */
        const char *gtk_theme =
            cfg_str("gtk.theme", DEFAULT_CONFIG_GTK_THEME);
        if (gtk_theme && *gtk_theme)
            setenv("GTK_THEME", gtk_theme, 1);
        close_fds(3);
        setsid();                           /* detach from the shell */
        execv(helper, argv);                /* the environment stays:
                                             * DISPLAY and the session bus */
        _exit(127);                         /* could not start: the shell
                                             * will draw it itself next
                                             * time the user clicks */
    }
    close(ready[1]);
    close(errors[1]);

    /* claim the popover slot NOW, synchronously with the spawn: a
     * second click inside the same millisecond already sees it owned
     * (no spawn-to-ownership gap a timer would have to cover) */
    menu_claim();

    /* the in-flight watch: on byte -> forget it, on EOF/timeout ->
     * draw the menu for the same item and say why */
    watch_clear_fd();                       /* one spawn at a time */
    s_watch.fd = ready[0];
    s_watch.error_fd = errors[0];
    fcntl(s_watch.fd, F_SETFL, O_NONBLOCK);
    fcntl(s_watch.error_fd, F_SETFL, O_NONBLOCK);
    s_watch.pid = pid;
    s_watch.slot = slot;
    s_watch.x = fallback_x;
    s_watch.deadline_ms = now_ms() + HELPER_READY_TIMEOUT_MS;
    s_watch.warned = false;
    s_watch.has_diagnostic = false;
    s_watch.diagnostic_complete = false;
    s_watch.diagnostic_len = 0;
    s_watch.diagnostic[0] = '\0';
    return true;
}

/*
 * sni_gtk_warmup() — pre-warm the native-GTK helper at shell startup.
 *
 * The FIRST real spawn of a GTK program on a machine pays for
 * fontconfig cache generation and the theme parse; on a slow disk that
 * can exceed the readiness window above, and the shell would draw its
 * own menu even though a perfectly good helper was coming — the
 * "menus are sometimes drawn by the shell" half of the intermittent
 * popup reports.  One throwaway run of the helper in --warmup mode at
 * startup (before the user has anything to click) does that work
 * ahead of time; every later spawn starts with the caches hot and
 * lands well inside the window.  Fire and forget: no pipe, /dev/null
 * everywhere, detached, nothing waits for it.
 */
void sni_gtk_warmup(void)
{
    static bool done = false;
    if (done)
        return;
    done = true;

    char helper[8192];
    if (!helper_path(helper, sizeof helper))
        return;                      /* no helper: nothing to pre-warm */

    pid_t pid = fork();
    if (pid < 0)
        return;
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        if (setenv("GDK_BACKEND", "x11", 1) != 0 ||
                unsetenv("WAYLAND_DISPLAY") != 0)
            _exit(127);
        const char *gtk_theme =
            cfg_str("gtk.theme", DEFAULT_CONFIG_GTK_THEME);
        if (gtk_theme && *gtk_theme)
            setenv("GTK_THEME", gtk_theme, 1);
        close_fds(-1);               /* no readiness pipe this time */
        setsid();
        char *const argv[] = { helper, "--warmup", nullptr };
        execv(helper, argv);
        _exit(127);
    }
    /* the parent does not wait: the warm-up is a background nicety */
}
