/*
 * util.c — allocation, time, process spawning, X error traps (Common/).
 *
 * The small building blocks every other module leans on: checked
 * allocation that never returns NULL, a monotonic millisecond clock,
 * detached command spawning for the launcher, an ICCCM-aware text
 * property reader, and a nesting error-trap for critical sections.
 */
#include "galaxy/galaxy.h"
#include <fcntl.h>
#include <errno.h>
#include <pwd.h>

/*
 * xmalloc() — allocate n bytes, abort the shell on exhaustion.
 * n == 0 is legal and yields a 1-byte block so callers never see NULL
 * for "nothing".  A desktop shell cannot recover from OOM, so exiting
 * with a diagnostic is the only sane failure mode.
 */
void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, GALAXY_NAME ": out of memory (%zu bytes)\n", n);
        exit(1);
    }
    return p;
}

/*
 * xrealloc() — checked realloc, same contract as xmalloc().
 */
void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        fprintf(stderr, GALAXY_NAME ": out of memory (%zu bytes)\n", n);
        exit(1);
    }
    return q;
}

/*
 * xstrdup() — checked strdup; NULL in, NULL out (callers treat a NULL
 * property as "unset", so it must stay NULL rather than become "").
 */
char *xstrdup(const char *s)
{
    if (!s)
        return nullptr;
    size_t n = strlen(s) + 1;                /* include the terminator */
    char *d = xmalloc(n);
    memcpy(d, s, n);
    return d;
}

/*
 * now_ms() — monotonic wall clock in milliseconds for UI timers.
 */
unsigned long now_ms(void)
{
    return (unsigned long)(now_us() / 1000ULL);
}

/*
 * now_us() — high-resolution monotonic timestamp for frame pacing.
 */
unsigned long long now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000ULL +
           (unsigned long long)ts.tv_nsec / 1000ULL;
}

/*
 * spawn() — run <cmd> via "/bin/sh -c", detached so the child survives
 * the shell and never becomes a zombie.  A missing HOME is recovered from
 * the current UID's passwd entry for applications such as terminal emulators.
 *
 * Classic double-fork: the first child calls setsid() (new session, so
 * the app never dies with us and does not receive our terminal signals)
 * and then forks the actual app before exiting.  SIGCHLD is SIG_IGN
 * (see util_install_error_handler), so the intermediate child is
 * reaped by the kernel; we still waitpid() it defensively.  The app's
 * stdio is redirected to /dev/null — it is a GUI program; a stray
 * stdout write must never block it on a full pipe.
 */
void spawn(const char *cmd)
{
    if (!cmd || !*cmd)                       /* nothing to run */
        return;
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return;
    }
    if (pid == 0) {                          /* intermediate child */
        setsid();                            /* detach: own session */
        if (fork() == 0) {                    /* the actual app */
            const char *home = getenv("HOME");
            if (!home || home[0] != '/') {
                long buf_size = sysconf(_SC_GETPW_R_SIZE_MAX);
                if (buf_size < 0)
                    buf_size = 16384;
                char *buf = malloc((size_t)buf_size);
                if (!buf) {
                    perror(GALAXY_NAME ": allocate passwd lookup buffer");
                    _exit(126);
                }

                struct passwd pwd, *entry = nullptr;
                int lookup_error = getpwuid_r(getuid(), &pwd, buf,
                                              (size_t)buf_size, &entry);
                if (lookup_error != 0) {
                    errno = lookup_error;
                    perror(GALAXY_NAME ": look up current user's home directory");
                    free(buf);
                    _exit(126);
                }
                if (!entry || !entry->pw_dir || entry->pw_dir[0] != '/') {
                    fprintf(stderr, GALAXY_NAME
                            ": no absolute home directory for uid %ld\n",
                            (long)getuid());
                    free(buf);
                    _exit(126);
                }
                if (setenv("HOME", entry->pw_dir, 1) != 0) {
                    perror(GALAXY_NAME ": set HOME for launched app");
                    free(buf);
                    _exit(126);
                }
                free(buf);
            }

            const char *display_name = DisplayString(dpy);
            if (!display_name || !*display_name) {
                fputs(GALAXY_NAME ": cannot determine the X display for a launched app\n",
                      stderr);
                _exit(126);
            }
            if (setenv("DISPLAY", display_name, 1) != 0 ||
                    setenv("XDG_SESSION_TYPE", "x11", 1) != 0 ||
                    setenv("GDK_BACKEND", "x11", 1) != 0 ||
                    setenv("QT_QPA_PLATFORM", "xcb", 1) != 0 ||
                    setenv("SDL_VIDEODRIVER", "x11", 1) != 0 ||
                    setenv("MOZ_ENABLE_WAYLAND", "0", 1) != 0 ||
                    unsetenv("WAYLAND_DISPLAY") != 0 ||
                    unsetenv("WAYLAND_SOCKET") != 0) {
                perror(GALAXY_NAME ": configure X11 environment for launched app");
                _exit(126);
            }
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);  /* swallow stdio */
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > 2)
                    close(devnull);
            }
            execl("/bin/sh", "sh", "-c", cmd, (char *)nullptr);
            _exit(127);                       /* exec failed */
        }
        _exit(0);                             /* reaped by SIG_IGN/waitpid */
    }
    waitpid(pid, nullptr, 0);   /* reap the intermediate fork */
}

/* ------------------------------------------------------------------ */
/* X error traps (the XWayland connection)                            */
/* ------------------------------------------------------------------ */

/*
 * trap_depth — how many xtrap_push() sections are currently open.
 * While > 0 the error handler below swallows every async X error:
 * the caller has declared those errors expected and harmless.  With
 * the XWayland connection down (never started, crashed) the traps
 * are pure no-ops — only the XEmbed tray host still talks X.
 */
static int trap_depth = 0;

/*
 * galaxy_error_handler() — the shell-wide X error handler.
 * Inside a trap: silence (expected errors, e.g. talking to a tray
 * plug that just died).  Outside a trap: silent unless GALAXY_DEBUG
 * is set in the environment.
 */
static int galaxy_error_handler(Display *display, XErrorEvent *e)
{
    (void)display;
    if (trap_depth > 0)
        return 0;                            /* expected: swallow */
    if (getenv("GALAXY_DEBUG")) {
        char buf[256];
        if (dpy)
            XGetErrorText(dpy, e->error_code, buf, sizeof buf);
        else
            snprintf(buf, sizeof buf, "?");
        fprintf(stderr, GALAXY_NAME ": X error %d on resource 0x%lx: %s\n",
                e->error_code, e->resourceid, buf);
    }
    return 0;
}

/*
 * xtrap_push() — open a critical section.  Every X call until the
 * matching xtrap_pop() may fail without killing the shell.
 */
void xtrap_push(void)
{
    ++trap_depth;
    if (dpy)
        XSetErrorHandler(galaxy_error_handler);
}

/*
 * xtrap_pop() — close a critical section.  XSync first so errors from
 * requests already in flight are still caught inside the trap.
 */
void xtrap_pop(void)
{
    if (dpy)
        XSync(dpy, False);
    if (trap_depth > 0)
        --trap_depth;
    if (trap_depth == 0 && dpy)
        XSetErrorHandler(galaxy_error_handler);
}

/*
 * util_install_error_handler() — main() calls this once before any
 * module runs.  Also marks every spawned child auto-reaped (SIGCHLD →
 * SIG_IGN) so launcher apps never leave zombies behind.
 */
void util_install_error_handler(void)
{
    if (dpy)
        XSetErrorHandler(galaxy_error_handler);
    signal(SIGCHLD, SIG_IGN);    /* auto-reap spawned children */
}
