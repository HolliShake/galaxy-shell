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
 * fakes it) and on PATH as "galaxy-sni-menu"; when nothing is found
 * the shell falls back to its own drawn menu — exactly the behavior
 * before this module.
 *
 * Spawn contract (argv): <bus name> <object path> <x> <y>, where <x,y>
 * are the root-window coordinates of the click.  The helper owns the
 * rest: it pops up there, grabs, sends the AboutToShow/Event calls and
 * exits when the menu is dismissed.  Like every launched app it is
 * detached (setsid) and started with a clean descriptor table, so it
 * never keeps the shell's X and D-Bus sockets open.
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
#include <unistd.h>

/* One popover per click burst: the helper needs a moment to install its
 * grab, and a double click must not stack two menus.  A second click
 * inside the guard window is treated as handled (one menu is coming). */
#define RESPAWN_GUARD_MS 400

static unsigned long s_last_spawn_ms;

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
 * Finally "galaxy-sni-menu" is searched on PATH (covers a tree that puts
 * Tools/ on PATH and any other installed location).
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
/* Spawn                                                               */
/* ------------------------------------------------------------------ */

/*
 * close_fds() — the forked helper must not inherit the shell's X and
 * D-Bus sockets (same reasoning as the tray applets in tray.c: a ghost
 * helper would keep a dead shell's bus name and display alive).  /proc
 * gives the exact table; the rlimit scan is the fallback.
 */
static void close_fds(void)
{
    DIR *fds = opendir("/proc/self/fd");
    if (fds) {
        struct dirent *entry;
        int own = dirfd(fds);
        while ((entry = readdir(fds)))
            if (isdigit((unsigned char)entry->d_name[0])) {
                int fd = atoi(entry->d_name);
                if (fd > STDERR_FILENO && fd != own)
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
bool sni_gtk_menu_spawn(int slot, int px, int py)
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

    unsigned long now = now_ms();
    if (s_last_spawn_ms && now - s_last_spawn_ms < RESPAWN_GUARD_MS)
        return true;                        /* one popover is already up */
    s_last_spawn_ms = now;

    /* the click position in root coordinates: where the helper pops up */
    int root_x = px, root_y = py;
    if (tray_window() != None) {
        Window child;
        XTranslateCoordinates(dpy, tray_window(), root, px, py,
                              &root_x, &root_y, &child);
    } else {
        root_y = panel_height() - 6;        /* bar area: just inside it */
    }

    char xs[16], ys[16];
    snprintf(xs, sizeof xs, "%d", root_x);
    snprintf(ys, sizeof ys, "%d", root_y);
    char *const argv[] = { helper, service, path, xs, ys, nullptr };

    pid_t pid = fork();
    if (pid < 0) {
        perror(GALAXY_NAME ": could not fork the GTK menu helper");
        return false;                       /* fall back to the drawn menu */
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        close_fds();                        /* a clean descriptor table */
        setsid();                           /* detach from the shell */
        execv(helper, argv);                /* the environment stays:
                                             * DISPLAY and the session bus */
        _exit(127);                         /* could not start: the shell
                                             * will draw it itself next
                                             * time the user clicks */
    }
    return true;
}
