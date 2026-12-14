/*
 * polkit.c — the org.freedesktop.PolicyKit1 authentication agent
 * (Common/, section 4).
 *
 * Privileged actions ask polkitd for authorization; when the answer is
 * "authenticate as an admin", polkitd calls the registered
 * authentication agent of the session.  This module is that agent: it
 * registers on the SHARED system bus (Common/systembus.c, exactly like
 * Common/logind.c and Common/upower.c) with
 * Authority.RegisterAuthenticationAgent((sa{sv}) subject, s locale, o
 * path), where the subject is "system-bus-name" carrying the shell's
 * own unique bus name — the only subject the authority accepts from a
 * caller.  The object path /org/galaxyshell/PolkitAgent then receives
 *
 *   AuthenticationAgent.BeginAuthentication(s action_id, s message,
 *                                           s icon, a{ss} details,
 *                                           s cookie, a(sa{sv}) identities)
 *   AuthenticationAgent.CancelAuthentication(s cookie)
 *
 * (the names and shapes verified against the polkit source,
 * polkitagentlistener.c: "StartAuthentication" with object-path
 * identities never shipped — the released protocol, 0.105 through
 * 126, is BeginAuthentication with (sa{sv}) identity structs).
 *
 * BeginAuthentication pops ONE modal themed dialog (a centered Gruvbox
 * card over a dark scrim, keyboard+pointer grabs held — the OSD/lock.c
 * pattern): the authority's message, the identity's user name, a dot
 * password field, an error flash and Cancel/Authenticate buttons.  The
 * method call is answered only when the interaction ENDS, mirroring
 * polkitagentlistener, so the authority keeps the check pending while
 * the user retries; a success answer is an empty method return, a
 * dismissal is org.freedesktop.PolicyKit1.Error.Cancelled (the
 * authority maps that to "dialog dismissed").
 *
 * Submitting spawns the setuid root helper polkit-agent-helper-1 (or
 * the GALAXY_POLKIT_HELPER override the tests use) with the USER NAME
 * as argv[1]; the cookie goes on the first stdin line (never argv —
 * CVE-2015-4625) and the password as the next, which is exactly the
 * order the helper's getline() cookie read and PAM conversation
 * expect.  Its stdout lines — PAM_PROMPT_ECHO_OFF/PAM_TEXT_INFO/
 * PAM_ERROR_MSG prompts and the verdicts SUCCESS / FAILURE — decide
 * the flash text and the deferred reply; the helper itself reports the
 * result to the authority over D-Bus before printing SUCCESS, so the
 * empty reply we send then completes the check as granted.
 *
 * Without polkitd on the system bus (containers, minimal X sessions,
 * the test sandbox when no mock is running) the agent stays dormant —
 * one stderr line, no registration, no dialog.
 */
#include "galaxy/galaxy.h"
#include "galaxy/draw.h"
#include <dbus/dbus.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <pwd.h>
#include "galaxy/cairo_draw.h"

#define POLKIT_DEST        "org.freedesktop.PolicyKit1"
#define POLKIT_AUTHORITY   "/org/freedesktop/PolicyKit1/Authority"
#define POLKIT_AUTH_IFACE  "org.freedesktop.PolicyKit1.Authority"
#define POLKIT_AGENT_IFACE "org.freedesktop.PolicyKit1.AuthenticationAgent"
#define POLKIT_AGENT_PATH  "/org/galaxyshell/PolkitAgent"
#define POLKIT_HELPER      "/usr/lib/polkit-1/polkit-agent-helper-1"
#define POLKIT_CANCELLED   "org.freedesktop.PolicyKit1.Error.Cancelled"

#define POLKIT_PASS_MAX 96
#define POLKIT_MSG_MAX  184

static GWindow s_window;                  /* the modal dialog surface   */
static bool s_active;                     /* dialog is up               */
static bool s_registered;                 /* the authority knows us     */
static char s_cookie[128];                /* the pending session cookie */
static char s_username[64];               /* identity to authenticate    */
static char s_message[POLKIT_MSG_MAX + 1];/* the authority's prompt text */
static char s_password[POLKIT_PASS_MAX];
static int  s_pass_len;
static char s_error[96];                  /* last failure message       */
static DBusMessage *s_pending;             /* BeginAuthentication call
                                           * whose reply is deferred
                                           * until the dialog ends      */

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

/*
 * draw_polkit() — the modal card: a translucent dark scrim over the
 * whole screen (the session dims but stays visible), one rounded
 * Gruvbox card centered on it with the title, the authority's message,
 * the "Password for <user>" line, the dot field, the failure flash and
 * the Cancel / Authenticate buttons (the OSD/lock.c + session_menu
 * confirm styling).
 */
static void draw_polkit(void)
{
    if (!s_window)
        return;
    int W = sw, H = sh;
    gdraw_clear(s_window);
    gdraw_fill(s_window, theme_color_alpha(PAL_BG, 0x88), 0, 0, W, H);

    int card_w = 440, card_h = s_error[0] ? 282 : 248;
    if (card_w > W - 40)
        card_w = W - 40;
    int cx = (W - card_w) / 2, cy = (H - card_h) / 2;
    gdraw_round_rect(s_window, theme_color_alpha(PAL_FRAME_BG, 0xff),
                     theme_color_alpha(PAL_FRAME, 0x90),
                     cx, cy, card_w, card_h, 16);

    GFont *big = gfont_get(FONT_OSD_BIG);
    if (big) {
        const char *title = "Authentication required";
        gdraw_text(s_window, big,
                   cx + (card_w - gfont_text_width(big, title)) / 2,
                   cy + 56, title, theme_color(PAL_TEXT));
    }
    GFont *body = gfont_get(FONT_PANEL);
    if (body) {
        if (s_message[0])
            gdraw_text_ellipsis(s_window, body,
                                cx + 32, cy + 96, card_w - 64, s_message,
                                theme_color_alpha(PAL_TEXT_DIM, 0xff));
        char prompt[160];
        snprintf(prompt, sizeof prompt, "Password for %s:",
                 s_username[0] ? s_username : "the administrator");
        gdraw_text(s_window, body,
                   cx + (card_w - gfont_text_width(body, prompt)) / 2,
                   cy + 118, prompt, theme_color(PAL_TEXT_DIM));
    }

    /* the password field: a pill with one star per typed character */
    int field_w = card_w - 80, field_h = 36;
    int fx = cx + 40, fy = cy + 126;
    gdraw_round_rect(s_window, theme_color_alpha(PAL_BG, 0xff),
                     theme_color_alpha(PAL_FRAME, 0xb4),
                     fx, fy, field_w, field_h, field_h / 2);
    GFont *dots = gfont_get(FONT_PANEL);
    if (dots) {
        char dotsbuf[POLKIT_PASS_MAX * 2];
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

    if (s_error[0] && body)
        gdraw_text(s_window, body,
                   cx + (card_w - gfont_text_width(body, s_error)) / 2,
                   cy + 200, s_error, theme_color(PAL_DANGER));

    /* the buttons: quiet Cancel, primary-weighted Authenticate */
    int by = cy + card_h - 56, bw = 130, bh = 34;
    GFont *label = gfont_get(FONT_OSD_BODY);
    gdraw_round_rect(s_window, theme_color_alpha(PAL_FRAME_BG, 0xff),
                     theme_color_alpha(PAL_FRAME, 0xb4),
                     cx + 40, by, bw, bh, 9);
    gdraw_round_rect(s_window, theme_color_alpha(PAL_PRIMARY, 0x35),
                     theme_color(PAL_PRIMARY),
                     cx + card_w - 40 - bw, by, bw, bh, 9);
    if (label) {
        gdraw_text(s_window, label,
                   cx + 40 + (bw - gfont_text_width(label, "Cancel")) / 2,
                   by + bh / 2 + 5, "Cancel", theme_color(PAL_TEXT));
        gdraw_text(s_window, label,
                   cx + card_w - 40 - bw +
                   (bw - gfont_text_width(label, "Authenticate")) / 2,
                   by + bh / 2 + 5, "Authenticate",
                   theme_color(PAL_ON_PRIMARY));
    }
    gdraw_flush(s_window);
}

/* ------------------------------------------------------------------ */
/* The dialog surface                                                   */
/* ------------------------------------------------------------------ */

/*
 * dialog_show() — one fullscreen unmanaged glass surface (the OSD/lock.c
 * pattern) that paints the scrim and the card, raised over everything
 * with the keyboard and pointer held until the interaction ends.
 */
static void dialog_show(void)
{
    if (!s_window) {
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
    /* focus belt and braces besides the grab (the lock.c fix): a
     * server that rejects the grab still routes keys to the dialog */
    XSetInputFocus(dpy, s_window, RevertToPointerRoot,
                   backend_x11_timestamp());
    if (!backend->grab_keyboard())
        fprintf(stderr, GALAXY_NAME
                ": polkit dialog could not grab the keyboard\n");
    backend->grab_pointer(s_window, GEM_PRESS | GEM_RELEASE | GEM_MOTION);
    draw_polkit();
}

/*
 * dialog_hide() — drop the grabs and the surface mapping and forget the
 * session state; the window itself stays for the next authentication.
 */
static void dialog_hide(void)
{
    if (!s_active)
        return;
    s_active = false;
    backend->ungrab_pointer();
    backend->ungrab_keyboard();
    backend_surface_unmap(s_window);
    s_cookie[0] = '\0';
    s_username[0] = '\0';
    s_message[0] = '\0';
    s_pass_len = 0;
    s_password[0] = '\0';
    s_error[0] = '\0';
}

/* ------------------------------------------------------------------ */
/* The deferred BeginAuthentication reply                              */
/* ------------------------------------------------------------------ */

/*
 * reply_pending() — answer the deferred BeginAuthentication call (its
 * DBusMessage is kept referenced in s_pending) and drop it.  <reply>
 * is a fully built method return or error; a null reply only forgets
 * the call (the connection went away).
 */
static void reply_pending(DBusMessage *reply)
{
    if (s_pending) {
        if (reply && sbus_connection()) {
            dbus_connection_send(sbus_connection(), reply, nullptr);
            dbus_connection_flush(sbus_connection());
        }
        dbus_message_unref(s_pending);
        s_pending = nullptr;
    }
    if (reply)
        dbus_message_unref(reply);
}

/*
 * polkit_cancel() — dismiss the dialog (Escape, the Cancel button, or
 * the authority's CancelAuthentication): the pending call gets the
 * Cancelled error the authority maps to "dialog dismissed", the grabs
 * and the surface go away.
 */
static void polkit_cancel(void)
{
    if (!s_active)
        return;
    reply_pending(s_pending
        ? dbus_message_new_error(s_pending, POLKIT_CANCELLED,
                                 "The authentication dialog was dismissed")
        : nullptr);
    dialog_hide();
}

/* ------------------------------------------------------------------ */
/* The helper                                                          */
/* ------------------------------------------------------------------ */

/*
 * helper_line() — classify one stdout line of the helper: the verdicts
 * (SUCCESS — also accepting the COMPLETE wording some wrappers use —
 * and FAILURE / ERROR ...) and the PAM conversation lines the helper
 * forwards (PAM_ERROR_MSG carries the text to flash; prompts and info
 * lines are ignored, the password was already supplied on stdin).
 */
static void helper_line(const char *line, char *error_text,
                         size_t error_size, bool *saw_success,
                         bool *saw_failure)
{
    if (strcmp(line, "SUCCESS") == 0 || strcmp(line, "COMPLETE") == 0) {
        *saw_success = true;
        return;
    }
    if (strncmp(line, "FAILURE", 7) == 0) {
        *saw_failure = true;
        return;
    }
    if (strncmp(line, "ERROR ", 6) == 0) {
        *saw_failure = true;
        snprintf(error_text, error_size, "%s", line + 6);
        return;
    }
    if (strncmp(line, "PAM_ERROR_MSG ", 14) == 0)
        snprintf(error_text, error_size, "%s", line + 14);
}

/*
 * read_helper_output() — drain the helper's stdout line by line until
 * EOF, collecting the verdict flags and the last error text.
 */
static void read_helper_output(int fd, char *error_text, size_t error_size,
                               bool *saw_success, bool *saw_failure)
{
    char chunk[512];
    char line[256];
    int n = 0;
    ssize_t got;
    while ((got = read(fd, chunk, sizeof chunk)) > 0)
        for (ssize_t i = 0; i < got; i++) {
            if (chunk[i] != '\n') {
                if (n < (int)sizeof line - 1)
                    line[n++] = chunk[i];
                continue;
            }
            line[n] = '\0';
            n = 0;
            helper_line(line, error_text, error_size,
                        saw_success, saw_failure);
        }
    if (n > 0) {                          /* unterminated tail line */
        line[n] = '\0';
        helper_line(line, error_text, error_size, saw_success, saw_failure);
    }
}

/*
 * run_helper() — feed the credentials to the helper and read its
 * verdict.  The spawn mirrors lock.c's checker dance: stdin pipe gets
 * the cookie line then the password line (the real polkit-agent-helper-1
 * reads the cookie first and the PAM conversation the password; the
 * test override simply reads two lines), stdout is drained fully, the
 * shell auto-reap is suspended around waitpid so the exit status is
 * visible.  Returns true when the authentication was granted and,
 * through <error_text>, the failure reason otherwise.
 */
static bool run_helper(char *error_text, size_t error_size)
{
    const char *helper = getenv("GALAXY_POLKIT_HELPER");
    if (!helper || !*helper)
        helper = POLKIT_HELPER;
    const char *user = s_username[0] ? s_username : "root";

    int in_pipe[2], out_pipe[2];
    if (pipe(in_pipe) != 0)
        return false;
    if (pipe(out_pipe) != 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        return false;
    }
    /* the shell auto-reaps children (SIGCHLD is SIG_IGN, Common/util.c);
     * restore the default around the wait so waitpid sees the helper's
     * real exit status — the same dance lock.c does */
    signal(SIGCHLD, SIG_DFL);
    pid_t pid = fork();
    if (pid < 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        signal(SIGCHLD, SIG_IGN);
        return false;
    }
    if (pid == 0) {                      /* the child: the helper proper */
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        execl(helper, helper, user, (char *)nullptr);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    /* stdin protocol: the cookie line first (never argv —
     * CVE-2015-4625), then the password line */
    dprintf(in_pipe[1], "%s\n%s\n", s_cookie, s_password);
    close(in_pipe[1]);

    bool saw_success = false, saw_failure = false;
    error_text[0] = '\0';
    read_helper_output(out_pipe[0], error_text, error_size,
                       &saw_success, &saw_failure);
    close(out_pipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    signal(SIGCHLD, SIG_IGN);
    if (saw_success)
        return true;
    if (saw_failure)
        return false;
    /* no verdict line: fall back to the exit status (the plain test
     * helper is silent and only signals through it) */
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/*
 * polkit_submit() — the typed password went to the helper: granted
 * closes the dialog and answers the pending BeginAuthentication call
 * (the helper already told the authority, so the empty return
 * completes the check as granted); rejected flashes the helper's text
 * and keeps the dialog — and the pending call — open for a retry with
 * the same cookie.
 */
static void polkit_submit(void)
{
    if (!s_active)
        return;
    char error_text[96];
    bool granted = run_helper(error_text, sizeof error_text);
    s_pass_len = 0;
    s_password[0] = '\0';
    if (granted) {
        reply_pending(s_pending
            ? dbus_message_new_method_return(s_pending)
            : nullptr);
        dialog_hide();
        return;
    }
    snprintf(s_error, sizeof s_error, "%s",
             error_text[0] ? error_text : "Authentication failed");
    draw_polkit();
}

/* ------------------------------------------------------------------ */
/* The agent side of the bus                                           */
/* ------------------------------------------------------------------ */

/*
 * identity_uid() — walk one (sa{sv}) identity struct from the
 * BeginAuthentication identities array and return its uid when it is
 * a "unix-user" (the only kind the agent can authenticate; the
 * authority sends admins this way).  Also accepts a "unix-group" or
 * unknown kind without error — the caller then falls back to the
 * generic prompt.
 */
static bool identity_uid(DBusMessageIter *id_struct, unsigned *uid)
{
    if (dbus_message_iter_get_arg_type(id_struct) != DBUS_TYPE_STRING)
        return false;
    const char *kind = nullptr;
    dbus_message_iter_get_basic(id_struct, &kind);
    if (!kind || strcmp(kind, "unix-user") != 0 ||
            !dbus_message_iter_next(id_struct))
        return false;
    if (dbus_message_iter_get_arg_type(id_struct) != DBUS_TYPE_ARRAY)
        return false;
    DBusMessageIter dict;
    dbus_message_iter_recurse(id_struct, &dict);
    while (dbus_message_iter_get_arg_type(&dict) ==
           DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&dict, &entry);
        const char *key = nullptr;
        if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&entry, &key);
        if (key && strcmp(key, "uid") == 0 &&
                dbus_message_iter_next(&entry) &&
                dbus_message_iter_get_arg_type(&entry) ==
                    DBUS_TYPE_VARIANT) {
            DBusMessageIter variant;
            dbus_message_iter_recurse(&entry, &variant);
            if (dbus_message_iter_get_arg_type(&variant) ==
                    DBUS_TYPE_UINT32) {
                dbus_uint32_t value = 0;
                dbus_message_iter_get_basic(&variant, &value);
                *uid = value;
                return true;
            }
        }
        dbus_message_iter_next(&dict);
    }
    return false;
}

/*
 * begin_authentication() — the authority started an authentication:
 * parse the (s s s a{ss} s a(sa{sv})) call, take the first unix-user
 * identity (its uid names the prompt user), keep the cookie, show the
 * modal dialog and hold the call — referenced, the dispatcher drops
 * its own ref on return — for the reply that ends the interaction.
 * Any older pending call (the authority should not overlap, but be
 * safe) is dismissed first.  An empty method return is sent right
 * away ONLY on a malformed call.
 */
static void begin_authentication(DBusMessage *message)
{
    DBusMessageIter args;
    const char *action_id = nullptr, *text = nullptr, *icon = nullptr,
               *cookie = nullptr;
    /* the walk is type-check → read → advance for every argument
     * (s s s a{ss} s a(sa{sv})); the details array is skipped whole */
    if (!dbus_message_iter_init(message, &args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_STRING)
        goto malformed;
    dbus_message_iter_get_basic(&args, &action_id);
    if (!dbus_message_iter_next(&args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_STRING)
        goto malformed;
    dbus_message_iter_get_basic(&args, &text);
    if (!dbus_message_iter_next(&args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_STRING)
        goto malformed;                   /* icon_name: unused */
    dbus_message_iter_get_basic(&args, &icon);
    if (!dbus_message_iter_next(&args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_ARRAY)
        goto malformed;                   /* details a{ss}: unused */
    if (!dbus_message_iter_next(&args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_STRING)
        goto malformed;
    dbus_message_iter_get_basic(&args, &cookie);
    if (!dbus_message_iter_next(&args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_ARRAY)
        goto malformed;                   /* identities a(sa{sv}) */

    unsigned uid = 0;
    bool have_uid = false;
    DBusMessageIter ids;
    dbus_message_iter_recurse(&args, &ids);
    while (dbus_message_iter_get_arg_type(&ids) == DBUS_TYPE_STRUCT) {
        DBusMessageIter id_struct;
        dbus_message_iter_recurse(&ids, &id_struct);
        if (!have_uid)
            have_uid = identity_uid(&id_struct, &uid);
        dbus_message_iter_next(&ids);
    }

    if (s_pending)                        /* stale pending call: dismiss */
        reply_pending(dbus_message_new_error(
            s_pending, POLKIT_CANCELLED, "Superseded by a newer request"));

    snprintf(s_cookie, sizeof s_cookie, "%s",
             cookie ? cookie : "");
    s_username[0] = '\0';
    if (have_uid) {
        struct passwd *pw = getpwuid((uid_t)uid);
        snprintf(s_username, sizeof s_username, "%s",
                 pw && pw->pw_name ? pw->pw_name : "");
    }
    snprintf(s_message, sizeof s_message, "%s",
             text && *text ? text : "");
    fprintf(stderr, GALAXY_NAME
            ": polkit authentication requested (%s, uid %u)\n",
             action_id ? action_id : "?", uid);
    s_pending = dbus_message_ref(message);
    dialog_show();
    return;

malformed:
    fprintf(stderr, GALAXY_NAME
            ": polkit BeginAuthentication: malformed call ignored\n");
}

/*
 * polkit_handler() — the agent's share of the shared system bus: the
 * AuthenticationAgent interface on /org/galaxyshell/PolkitAgent.
 * BeginAuthentication opens the dialog and is answered when it ends;
 * CancelAuthentication is answered at once and, when its cookie is
 * the open one, tears the dialog down.  The sender is not checked —
 * the same stance polkitagentlistener.c takes (the D-Bus policy on
 * the system bus restricts the interface, and the cookie is what the
 * authority actually trusts).
 */
static bool polkit_handler(DBusMessage *message, void *user)
{
    (void)user;
    const char *path = dbus_message_get_path(message);
    if (!path || strcmp(path, POLKIT_AGENT_PATH) != 0)
        return false;

    if (dbus_message_is_method_call(message, POLKIT_AGENT_IFACE,
                                     "BeginAuthentication")) {
        begin_authentication(message);
        return true;
    }
    if (dbus_message_is_method_call(message, POLKIT_AGENT_IFACE,
                                     "CancelAuthentication")) {
        DBusMessage *reply = dbus_message_new_method_return(message);
        if (reply && sbus_connection()) {
            dbus_connection_send(sbus_connection(), reply, nullptr);
            dbus_connection_flush(sbus_connection());
        }
        if (reply)
            dbus_message_unref(reply);
        const char *cookie = nullptr;
        if (dbus_message_get_args(message, nullptr,
                                  DBUS_TYPE_STRING, &cookie,
                                  DBUS_TYPE_INVALID) && cookie &&
                s_active && strcmp(cookie, s_cookie) == 0)
            polkit_cancel();
        return true;
    }
    return false;
}

/*
 * register_agent() — the RegisterAuthenticationAgent call:
 * (sa{sv}) subject, s locale, o object_path, where the subject kind is
 * "system-bus-name" and its "name" property is the shell's OWN unique
 * bus name — the only subject the authority accepts from a caller
 * (polkitbackendauthority.c compares it with the message sender).
 * The blocking round-trip doubles as the probe: any error reply —
 * ServiceUnknown on a polkit-less system included — leaves the agent
 * dormant.
 */
static void register_agent(void)
{
    DBusConnection *bus = sbus_connection();
    const char *unique = dbus_bus_get_unique_name(bus);
    if (!unique)
        return;

    DBusMessage *call = dbus_message_new_method_call(
        POLKIT_DEST, POLKIT_AUTHORITY, POLKIT_AUTH_IFACE,
        "RegisterAuthenticationAgent");
    if (!call)
        return;

    DBusMessageIter args, subject, dict, entry, variant;
    const char *kind = "system-bus-name";
    const char *key = "name";
    dbus_message_iter_init_append(call, &args);
    dbus_message_iter_open_container(&args, DBUS_TYPE_STRUCT, nullptr,
                                     &subject);
    dbus_message_iter_append_basic(&subject, DBUS_TYPE_STRING, &kind);
    dbus_message_iter_open_container(&subject, DBUS_TYPE_ARRAY, "{sv}",
                                     &dict);
    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                     &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s",
                                     &variant);
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &unique);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(&dict, &entry);
    dbus_message_iter_close_container(&subject, &dict);
    dbus_message_iter_close_container(&args, &subject);

    const char *locale = getenv("LC_ALL");
    if (!locale || !*locale)
        locale = getenv("LANG");
    if (!locale || !*locale)
        locale = "C";
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &locale);
    const char *object_path = POLKIT_AGENT_PATH;
    dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH,
                                   &object_path);

    DBusPendingCall *pending = nullptr;
    if (dbus_connection_send_with_reply(bus, call, &pending, 1500) &&
            pending) {
        dbus_pending_call_block(pending);
        DBusMessage *reply = dbus_pending_call_steal_reply(pending);
        s_registered = reply &&
            dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_ERROR;
        if (reply)
            dbus_message_unref(reply);
        dbus_pending_call_unref(pending);
    }
    dbus_message_unref(call);
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

/*
 * polkit_init() — ride the shared system bus (Common/systembus.c);
 * without a system bus the agent is dormant and says so once.  With a
 * bus, the handler is installed first (so no authority call can race
 * the registration) and the registration itself is the authority
 * probe: answered means registered, an error (no polkitd —
 * containers, minimal sessions) means dormant, exactly like the
 * logind ListSeats probe.
 */
void polkit_init(void)
{
    sbus_init();
    if (!sbus_connected()) {
        fprintf(stderr, GALAXY_NAME
                ": polkit agent dormant: no system bus\n");
        return;
    }
    sbus_add_handler(polkit_handler, nullptr);
    register_agent();
    fprintf(stderr, GALAXY_NAME ": polkit %s\n",
            s_registered
                ? "authentication agent registered"
                : "agent dormant: no authority on the system bus");
}

/*
 * polkit_fill_fds() / polkit_dispatch() — the shared system-bus
 * descriptor through the sbus_* pass-throughs (the registration and
 * the agent methods all ride it), the same arrangement logind uses.
 */
int polkit_fill_fds(fd_set *set)
{
    return sbus_fill_fds(set);
}

void polkit_dispatch(fd_set *readable)
{
    sbus_dispatch(readable);
}

/*
 * polkit_shutdown() — close any open interaction the way a dismissal
 * would (the pending call gets its Cancelled answer) and release the
 * dialog surface; the system bus itself belongs to the sbus layer.
 */
void polkit_shutdown(void)
{
    polkit_cancel();
    if (s_window) {
        galaxy_cairo_forget(s_window);
        gdraw_forget(s_window);
        backend_surface_destroy(s_window);
        s_window = 0;
    }
}

/* The modal surface, when it is the one the event names — main.c's
 * routing predicate for press and expose events. */
bool polkit_is_window(GWindow w)
{
    return s_window != 0 && w == s_window;
}

/*
 * polkit_button() — a press on the dialog surface: only the two card
 * buttons act (Cancel dismisses, Authenticate submits); the scrim
 * swallows everything else — the dialog is modal until one of them,
 * Return or Escape ends it.
 */
void polkit_button(const GalaxyPointerEvent *event)
{
    if (!s_active || !event || event->button != GBUTTON_LEFT)
        return;
    int W = sw, H = sh;
    int card_w = 440, card_h = s_error[0] ? 282 : 248;
    if (card_w > W - 40)
        card_w = W - 40;
    int cx = (W - card_w) / 2, cy = (H - card_h) / 2;
    int by = cy + card_h - 56, bw = 130, bh = 34;
    if (event->y < by || event->y >= by + bh)
        return;
    if (event->x >= cx + 40 && event->x < cx + 40 + bw)
        polkit_cancel();
    else if (event->x >= cx + card_w - 40 - bw &&
             event->x < cx + card_w - 40)
        polkit_submit();
}

/*
 * polkit_key() — every key while the dialog holds the keyboard grab:
 * printable characters extend the password, Backspace erases, Return
 * submits, Escape dismisses; everything else is eaten (true) so the
 * rest of the shell never sees keystrokes meant for the agent.  False
 * when the dialog is closed, so main.c can route cheaply.
 */
bool polkit_key(const GalaxyKeyEvent *event)
{
    if (!s_active || !event)
        return false;
    if (event->unicode >= 32 && event->unicode < 127) {
        if (s_pass_len < POLKIT_PASS_MAX - 1) {
            s_password[s_pass_len++] = (char)event->unicode;
            s_password[s_pass_len] = '\0';
            s_error[0] = '\0';
            draw_polkit();
        }
        return true;
    }
    if (event->keysym == GALAXY_KEY_BackSpace) {
        if (s_pass_len > 0)
            s_password[--s_pass_len] = '\0';
        s_error[0] = '\0';
        draw_polkit();
        return true;
    }
    if (event->keysym == GALAXY_KEY_Return) {
        polkit_submit();
        return true;
    }
    if (event->keysym == GALAXY_KEY_Escape) {
        polkit_cancel();
        return true;
    }
    return true;                          /* everything else: eaten */
}

void polkit_expose(GWindow w)
{
    if (s_active && s_window == w)
        draw_polkit();
}
