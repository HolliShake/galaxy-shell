/*
 * lock.c — the fullscreen screen lock (OSD/, section 4).
 *
 * One override-redirect surface covering the whole screen, drawn as
 * an opaque dark card so nothing of the session shows through, with
 * keyboard and pointer grabs held until authentication succeeds.
 *
 * Authentication runs through PAM's setgid password checker:
 * /usr/sbin/unix_chkpwd (the same helper pam_unix uses), invoked as
 * "unix_chkpwd <user> nullok" with the typed password NUL-terminated
 * on stdin — exactly the byte stream pam_unix writes to the helper
 * (password bytes, then one '\0', no newline; the helper's
 * pam_read_passwords() splits stdin on the NUL), so no root rights
 * are needed to verify the local user's password.
 * GALAXY_LOCK_HELPER overrides the checker command — used by the tests
 * to avoid locking a test session behind a real password — with the
 * same stdin bytes: read the password with IFS= read -r -d ''.
 *
 * Shown by the idle timer ([session] lock_minutes), the lock
 * keybinding ([keys] lock), the D-Bus Control.Lock method, and
 * logind's PrepareForSleep (lock-on-suspend).
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <errno.h>
#include <pwd.h>
#include "galaxy/cairo_draw.h"

#define LOCK_PASS_MAX 96

static GWindow s_window;                 /* the fullscreen surface   */
static bool s_active;
static char s_password[LOCK_PASS_MAX];
static int  s_pass_len;
static char s_error[96];                 /* last failure message     */
static bool s_auth_running;              /* one helper at a time     */

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

/*
 * draw_lock() — the lock card: opaque dark backdrop (the session must
 * not bleed through), a centered glass card with the prompt, the
 * password field as dots, and the failure flash.
 */
static void draw_lock(void)
{
    if (!s_window)
        return;
    int W = sw, H = sh;
    gdraw_clear(s_window);
    gdraw_fill(s_window, theme_color_alpha(PAL_BG, 0xff), 0, 0, W, H);

    int card_w = 420, card_h = s_error[0] ? 240 : 210;
    if (card_w > W - 40)
        card_w = W - 40;
    int cx = (W - card_w) / 2, cy = (H - card_h) / 2;
    gdraw_round_rect(s_window, theme_color_alpha(PAL_FRAME_BG, 0xff),
                     theme_color_alpha(PAL_FRAME, 0x90),
                     cx, cy, card_w, card_h, 16);

    GFont *big = gfont_get(FONT_OSD_BIG);
    if (big) {
        const char *title = GALAXY_NAME " — locked";
        gdraw_text(s_window, big,
                   cx + (card_w - gfont_text_width(big, title)) / 2,
                   cy + 52, title, theme_color(PAL_TEXT));
    }
    GFont *body = gfont_get(FONT_PANEL);
    if (body) {
        const char *prompt = "Enter your password to unlock";
        gdraw_text(s_window, body,
                   cx + (card_w - gfont_text_width(body, prompt)) / 2,
                   cy + 96, prompt, theme_color(PAL_TEXT_DIM));
    }

    /* the password field: a pill with one dot per typed character */
    int field_w = card_w - 80, field_h = 36;
    int fx = cx + 40, fy = cy + 116;
    gdraw_round_rect(s_window, theme_color_alpha(PAL_BG, 0xff),
                     theme_color_alpha(PAL_FRAME, 0xb4),
                     fx, fy, field_w, field_h, field_h / 2);
    GFont *dots = gfont_get(FONT_PANEL);
    if (dots) {
        char dotsbuf[LOCK_PASS_MAX * 2];
        int n = 0;
        for (int i = 0; i < s_pass_len && n < (int)sizeof dotsbuf - 2; i++) {
            dotsbuf[n++] = '*';
            dotsbuf[n++] = ' ';
        }
        dotsbuf[n] = '\0';
        gdraw_text(s_window, dots,
                   fx + 20 + (field_w - 40 -
                              gfont_text_width(dots, dotsbuf)) / 2,
                   fy + field_h / 2 + 5, dotsbuf, theme_color(PAL_TEXT));
    }

    if (s_error[0] && body) {
        gdraw_text(s_window, body,
                   cx + (card_w - gfont_text_width(body, s_error)) / 2,
                   cy + 186, s_error, theme_color(PAL_DANGER));
    }
    gdraw_flush(s_window);
}

/* ------------------------------------------------------------------ */
/* Authentication                                                      */
/* ------------------------------------------------------------------ */

/*
 * run_checker() — run the password checker with the password as its
 * stdin, in EXACTLY the contract pam_unix speaks.  Default: PAM's
 * unix_chkpwd; GALAXY_LOCK_HELPER overrides the whole command.
 * Returns true (accepted) / false (rejected or failed to run).
 *
 * The real /usr/sbin/unix_chkpwd is exec'd DIRECTLY as
 * "unix_chkpwd <user> nullok" — argv[2] is one of nullok/nonull, and
 * anything else makes it exit PAM_SYSTEM_ERR before reading stdin
 * (unix_chkpwd.c: option is strcmp'd, no shell ever runs).  Spawning
 * it through "sh -c '…' worked, but a shell in the middle of an
 * authentication path is one quoting slip away from disaster, so the
 * default path execs the checker itself.
 *
 * THE STDIN CONTRACT (the "always incorrect password" bug): pam_unix
 * writes the password as write(fd, passwd, len) + write(fd, "", 1) —
 * the password is NUL-TERMINATED, with NO newline (support.c sends
 * exactly those two writes), and pam_read_passwords() splits stdin on
 * the NUL byte: with no '\0' in the stream it reports "no password
 * supplied" and the checker verifies a BLANK password, so every
 * attempt failed on real hardware.  (The in-tree test stub read one
 * line, which is why the harness passed while real machines failed.)
 * The password therefore goes out NUL-terminated, and a
 * GALAXY_LOCK_HELPER override gets the SAME bytes — a test stub can
 * read the NUL with IFS= read -r -d '' exactly like pam_unix does.
 *
 * The account name never comes from $USER: the DM-launched primary
 * session exports whatever the display manager chose, and a wrong
 * name makes unix_chkpwd (non-root caller, user-mismatch check in its
 * main) reject before the hash is even read.  getpwuid(getuid()) is
 * the identity the kernel gave the process — the same one pam_unix
 * would use.
 */
static bool run_checker(const char *password)
{
    const char *helper = getenv("GALAXY_LOCK_HELPER");
    char user[128] = "nobody";
    {
        struct passwd *pw = getpwuid(getuid());
        if (pw && pw->pw_name)
            snprintf(user, sizeof user, "%s", pw->pw_name);
    }

    int pipefd[2];
    if (pipe(pipefd) != 0)
        return false;
    /* the shell auto-reaps children (SIGCHLD is SIG_IGN, Common/util.c);
     * restore the default around the wait so waitpid can see the
     * checker's real exit status — the same dance tray.c does */
    signal(SIGCHLD, SIG_DFL);
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    if (pid == 0) {                      /* the child */
        close(pipefd[1]);
        dup2(pipefd[0], STDIN_FILENO);
        close(pipefd[0]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        if (helper && *helper)
            execl("/bin/sh", "sh", "-c", helper, nullptr);
        else
            execl("/usr/sbin/unix_chkpwd", "unix_chkpwd", user,
                  "nullok", nullptr);
        _exit(127);
    }
    close(pipefd[0]);
    /* pam_unix's exact byte stream: the password, then the NUL that
     * terminates it for pam_read_passwords — no newline anywhere */
    size_t len = strlen(password);
    if (len > 254)
        len = 254;                     /* PAM_MAX_RESP_SIZE guard */
    bool sent = write(pipefd[1], password, len) == (ssize_t)len &&
                write(pipefd[1], "", 1) == 1;
    (void)sent;                          /* EPIPE just means it died early */
    close(pipefd[1]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    signal(SIGCHLD, SIG_IGN);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/*
 * lock_submit() — verify the typed password: on success unlock, on
 * failure flash the error and clear the field.
 */
static void lock_submit(void)
{
    s_auth_running = true;                /* keep the loop out */
    bool ok = run_checker(s_password);
    s_auth_running = false;
    s_pass_len = 0;
    s_password[0] = '\0';
    if (ok) {
        snprintf(s_error, sizeof s_error, "%s", "");
        lock_screen_hide();
        return;
    }
    snprintf(s_error, sizeof s_error, "%s", "Incorrect password");
    draw_lock();
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

void lock_screen_show(void)
{
    if (s_active)
        return;
    /* Never engage a lock that cannot be unlocked: if neither PAM's
     * unix_chkpwd nor a GALAXY_LOCK_HELPER override is executable the
     * typed password could never be verified, and an idle/suspend
     * lock would freeze the session behind a card that rejects
     * everything (the wake-up lock-in, on machines without
     * libpam-modules-bin). */
    const char *helper = getenv("GALAXY_LOCK_HELPER");
    if (helper && *helper ? access(helper, X_OK) != 0 :
            access("/usr/sbin/unix_chkpwd", X_OK) != 0) {
        fprintf(stderr, GALAXY_NAME
                ": refusing to lock — no password checker available"
                " (install libpam-modules-bin for /usr/sbin/unix_chkpwd"
                " or set GALAXY_LOCK_HELPER)\n");
        osd_message(GALAXY_NAME,
                    "Screen lock unavailable: no password checker "
                    "(install libpam-modules-bin)");        return;
    }
    if (!s_window) {
        /* GEM_PRESS too: with the pointer grab the press events name
         * the lock window, and a click on the card (the way a user
         * "wakes" a locked screen) repaints it instead of leaking to
         * whatever sits underneath when a grab attempt failed. */
        GalaxySurfaceDesc desc = surface_desc(0, 0, sw, sh,
                                              GEM_EXPOSE | GEM_PRESS,
                                              true, true);
        s_window = backend_surface_create(&desc);
    }
    if (!s_window)
        return;
    s_active = true;
    s_pass_len = 0;
    s_password[0] = '\0';
    s_error[0] = '\0';
    backend_surface_configure(s_window, 0, 0, (unsigned)sw, (unsigned)sh);
    gdraw_resize(s_window, sw, sh);
    backend_surface_map(s_window);
    backend_surface_raise(s_window);
    /* Input-focus belt and braces besides the grabs: with the focus on
     * the lock window, keys reach this surface even on the odd server
     * that rejected a grab — the "locked but nothing responds" state
     * (keys eaten by the WM, unlock impossible without a VT switch)
     * needs BOTH the grab and the focus to fail before it can happen. */
    XSetInputFocus(dpy, s_window, RevertToPointerRoot, backend_x11_timestamp());
    if (!backend->grab_keyboard())
        fprintf(stderr, GALAXY_NAME
                ": lock could not grab the keyboard\n");
    backend->grab_pointer(s_window, 0);
    draw_lock();
    ipc_emit_lock(true);
}

void lock_screen_hide(void)
{
    if (!s_active)
        return;
    s_active = false;
    backend->ungrab_pointer();
    backend->ungrab_keyboard();
    backend_surface_unmap(s_window);
    XResetScreenSaver(dpy);        /* un-blank if the idle blanker ran */
    ipc_emit_lock(false);
}

/*
 * lock_screen_resume() — the system woke up while locked (logind's
 * PrepareForSleep(false)): the X server may have dropped the grabs
 * across the VT switch and something may have raised above the lock
 * surface meanwhile, so re-assert both grabs, re-raise the card and
 * repaint it — the session stays locked until authentication.
 */
void lock_screen_resume(void)
{
    if (!s_active)
        return;
    backend_surface_raise(s_window);
    if (!backend->grab_keyboard())
        fprintf(stderr, GALAXY_NAME
                ": lock could not re-grab the keyboard after wake\n");
    backend->grab_pointer(s_window, 0);
    XResetScreenSaver(dpy);
    draw_lock();
}

bool lock_screen_active(void)
{
    return s_active;
}

bool lock_screen_is_window(GWindow w)
{
    return s_active && s_window == w;
}

void lock_screen_expose(GWindow w)
{
    if (s_active && s_window == w)
        draw_lock();
}

/*
 * lock_screen_key() — every key while locked goes here (the keyboard
 * grab delivers to the lock surface).  Printable characters extend
 * the password, Backspace erases, Return submits; Escape does nothing
 * — the session stays locked until authentication succeeds.
 */
bool lock_screen_key(const GalaxyKeyEvent *e)
{
    if (!s_active || !e)
        return false;
    if (e->unicode >= 32 && e->unicode < 127) {
        if (s_pass_len < LOCK_PASS_MAX - 1) {
            s_password[s_pass_len++] = (char)e->unicode;
            s_password[s_pass_len] = '\0';
            s_error[0] = '\0';
            draw_lock();
        }
        return true;
    }
    if (e->keysym == 0xff08) {           /* Backspace */
        if (s_pass_len > 0)
            s_password[--s_pass_len] = '\0';
        s_error[0] = '\0';
        draw_lock();
        return true;
    }
    if (e->keysym == 0xff0d) {           /* Return */
        lock_submit();
        return true;
    }
    return true;                          /* everything else: eaten */
}

void lock_screen_shutdown(void)
{
    if (s_active)
        lock_screen_hide();
    if (s_window) {
        galaxy_cairo_forget(s_window);
        gdraw_forget(s_window);
        backend_surface_destroy(s_window);
        s_window = 0;
    }
}

/*
 * session_idle_tick() — once per second with the user's idle time:
 * after [session] lock_minutes of inactivity the screen locks; after
 * [session] blank_minutes the display blanks (XActivateScreenSaver —
 * the server decides what "blank" means, DPMS on real hardware).
 * Zero disables a timer; the lock never unlocks on activity, only
 * through authentication.
 */
void session_idle_tick(unsigned idle_seconds)
{
    int lock_min = cfg_int("session.lock_minutes",
                           DEFAULT_CONFIG_SESSION_LOCK_MINUTES, 0, 240);
    int blank_min = cfg_int("session.blank_minutes",
                            DEFAULT_CONFIG_SESSION_BLANK_MINUTES, 0, 240);
    if (lock_min > 0 && !s_active &&
            idle_seconds >= (unsigned)(lock_min * 60))
        lock_screen_show();
    static bool s_blank_done;            /* blank once per idle period */
    if (idle_seconds < 2)                 /* fresh activity: re-arm */
        s_blank_done = false;
    if (blank_min > 0 && !s_blank_done &&
            idle_seconds >= (unsigned)(blank_min * 60)) {
        s_blank_done = true;
        XActivateScreenSaver(dpy);
    }
}
