/*
 * logind.c — the org.freedesktop.login1 client (Common/, section 4).
 *
 * Session power actions over D-Bus instead of shelling out: Suspend,
 * PowerOff, Reboot and TerminateSession, each with an asynchronous
 * completion callback that keeps the OSD error reporting the old
 * systemctl path had.  While the connection lives, the PrepareForSleep
 * signal is watched: the shell locks the screen when the system is
 * about to sleep, holding a "delay" sleep inhibitor so the system
 * gives the lock a moment to paint before it freezes.
 *
 * When logind is not reachable (no system bus, no login1 service —
 * containers, the test sandbox) every action transparently falls back
 * to the legacy async systemctl command, so behavior on logind-less
 * systems is exactly what it was.
 */
#include "galaxy/galaxy.h"
#include <dbus/dbus.h>

#define LOGIN1_DEST  "org.freedesktop.login1"
#define LOGIN1_PATH  "/org/freedesktop/login1"
#define LOGIN1_IFACE "org.freedesktop.login1.Manager"

/* The legacy command wrapper's status marker (same contract the old
 * session_menu shelling-out produced). */
#define SESSION_STATUS_MARKER "__GALAXY_SESSION_STATUS="

static int s_inhibitor_fd = -1;          /* held "sleep" delay lock   */
static bool s_available = false;         /* login1 answered its probe */

/* ------------------------------------------------------------------ */
/* Async completion plumbing                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    LogindDone done;
    void *user;
} PowerCall;

/*
 * power_reply() — a Manager method's answer: ok on a normal reply,
 * the D-Bus error text on an error reply.
 */
static void power_reply(DBusPendingCall *pending, void *user)
{
    PowerCall *ctx = user;
    DBusMessage *reply = dbus_pending_call_steal_reply(pending);
    bool ok = reply &&
        dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_ERROR;
    const char *message = "The logind request failed";
    if (!ok && reply) {
        const char *msg = nullptr;
        if (dbus_message_get_args(reply, nullptr,
                                  DBUS_TYPE_STRING, &msg,
                                  DBUS_TYPE_INVALID) && msg)
            message = msg;
    }
    if (ctx->done)
        ctx->done(ctx->user, ok, ok ? nullptr : message);
    if (reply)
        dbus_message_unref(reply);
    free(ctx);
    dbus_pending_call_unref(pending);
}

/*
 * manager_call() — one async Manager method (boolean or string arg).
 */
static void manager_call(const char *method, int arg_type, void *arg,
                         LogindDone done, void *user)
{
    DBusConnection *bus = sbus_connection();
    if (!bus)
        return;                     /* caller checks availability */
    DBusMessage *call = dbus_message_new_method_call(
        LOGIN1_DEST, LOGIN1_PATH, LOGIN1_IFACE, method);
    if (!call)
        return;
    dbus_message_append_args(call, arg_type, arg, DBUS_TYPE_INVALID);
    PowerCall *ctx = xmalloc(sizeof *ctx);
    ctx->done = done;
    ctx->user = user;
    DBusPendingCall *pending = nullptr;
    if (!dbus_connection_send_with_reply(bus, call, &pending, 8000) ||
            !pending) {
        if (done)
            done(user, false, "Could not send the logind request");
        free(ctx);
        dbus_message_unref(call);
        return;
    }
    if (!dbus_pending_call_set_notify(pending, power_reply, ctx,
                                      nullptr)) {
        if (done)
            done(user, false, "Could not watch the logind request");
        dbus_pending_call_unref(pending);
        free(ctx);
    }
    dbus_message_unref(call);
}

/* ------------------------------------------------------------------ */
/* Fallback: the legacy async commands (no logind available)          */
/* ------------------------------------------------------------------ */

/*
 * fallback_done() — parse the legacy wrapper's output (text before the
 * marker, status in the marker line) into the LogindDone contract.
 */
static void fallback_done(void *user, const char *output)
{
    PowerCall *ctx = user;
    const char *marker = strstr(output, SESSION_STATUS_MARKER);
    if (!marker) {
        if (ctx->done)
            ctx->done(ctx->user, false,
                      *output ? output : "No result was returned");
        free(ctx);
        return;
    }
    char *end = nullptr;
    long status = strtol(marker + strlen(SESSION_STATUS_MARKER),
                         &end, 10);
    if (end == marker + strlen(SESSION_STATUS_MARKER)) {
        if (ctx->done)
            ctx->done(ctx->user, false, "Could not read the result");
        free(ctx);
        return;
    }
    if (status == 0) {
        if (ctx->done)
            ctx->done(ctx->user, true, nullptr);
    } else {
        char details[192];
        size_t length = (size_t)(marker - output);
        if (length >= sizeof details)
            length = sizeof details - 1;
        memcpy(details, output, length);
        while (length && (details[length - 1] == '\n' ||
                         details[length - 1] == '\r'))
            length--;
        details[length] = '\0';
        if (ctx->done)
            ctx->done(ctx->user, false,
                      details[0] ? details : "The command failed");
    }
    free(ctx);
}

static bool fallback_run(const char *command, LogindDone done, void *user)
{
    char wrapped[384];
    int written = snprintf(wrapped, sizeof wrapped,
            "%s 2>&1; printf '%s%%d\\n' \"$?\"",
            command, SESSION_STATUS_MARKER);
    if (written < 0 || (size_t)written >= sizeof wrapped)
        return false;
    PowerCall *ctx = xmalloc(sizeof *ctx);
    ctx->done = done;
    ctx->user = user;
    if (!syspoll_start(wrapped, fallback_done, ctx)) {
        free(ctx);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* PrepareForSleep + the sleep inhibitor                               */
/* ------------------------------------------------------------------ */

static void take_inhibitor(void)
{
    DBusConnection *bus = sbus_connection();
    if (!bus || s_inhibitor_fd >= 0)
        return;
    DBusMessage *call = dbus_message_new_method_call(
        LOGIN1_DEST, LOGIN1_PATH, LOGIN1_IFACE, "Inhibit");
    if (!call)
        return;
    const char *what = "sleep";
    const char *who = GALAXY_NAME;
    const char *why = "Lock the screen before suspend";
    const char *mode = "delay";
    dbus_message_append_args(call,
                             DBUS_TYPE_STRING, &what,
                             DBUS_TYPE_STRING, &who,
                             DBUS_TYPE_STRING, &why,
                             DBUS_TYPE_STRING, &mode,
                             DBUS_TYPE_INVALID);
    DBusPendingCall *pending = nullptr;
    if (dbus_connection_send_with_reply(bus, call, &pending, 2000) &&
            pending) {
        dbus_pending_call_block(pending);
        DBusMessage *reply = dbus_pending_call_steal_reply(pending);
        if (reply && dbus_message_get_type(reply) !=
                     DBUS_MESSAGE_TYPE_ERROR) {
            int fd = -1;
            if (dbus_message_get_args(reply, nullptr,
                                      DBUS_TYPE_UNIX_FD, &fd,
                                      DBUS_TYPE_INVALID) && fd >= 0)
                s_inhibitor_fd = fd;    /* owned until shutdown */
        }
        if (reply)
            dbus_message_unref(reply);
        dbus_pending_call_unref(pending);
    }
    dbus_message_unref(call);
}

/*
 * release_inhibitor() — let the pending suspend proceed: the "delay"
 * lock only needs to hold logind back for the moment the lock card
 * needs to paint, and lock_screen_show() paints synchronously; once
 * it has, the fd is closed and logind moves on without waiting out
 * InhibitDelayMaxSec.  Re-taken on the wake side.
 */
static void release_inhibitor(void)
{
    if (s_inhibitor_fd < 0)
        return;
    close(s_inhibitor_fd);
    s_inhibitor_fd = -1;
}

static bool logind_handler(DBusMessage *message, void *user)
{
    (void)user;
    if (dbus_message_is_signal(message, LOGIN1_IFACE, "PrepareForSleep")) {
        dbus_bool_t start = FALSE;
        if (!dbus_message_get_args(message, nullptr,
                                   DBUS_TYPE_BOOLEAN, &start,
                                   DBUS_TYPE_INVALID))
            return true;
        if (start) {
            /* about to sleep: lock the screen now — the card painted
             * synchronously in lock_screen_show(), so the delay
             * inhibitor can go and suspend proceeds at once */
            lock_screen_show();
            release_inhibitor();
        } else {
            /* woke up: the lock may have lost its grabs across the VT
             * switch — re-assert it, and arm the inhibitor again for
             * the next suspend */
            lock_screen_resume();
            take_inhibitor();
        }
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

bool logind_available(void)
{
    return sbus_connected() && s_available;
}

void logind_init(void)
{
    sbus_init();
    if (!sbus_connected())
        return;                      /* no system bus: legacy path */
    sbus_add_handler(logind_handler, nullptr);

    DBusError error;
    dbus_error_init(&error);
    dbus_bus_add_match(sbus_connection(),
        "type='signal',interface='" LOGIN1_IFACE "',"
        "member='PrepareForSleep'", &error);
    dbus_error_free(&error);

    /* probe once: a quick ListSeats round-trip tells us whether a
     * real login1 lives on this bus (a mock in the tests, systemd on
     * a real machine, nothing on logind-less systems) */
    DBusMessage *call = dbus_message_new_method_call(
        LOGIN1_DEST, LOGIN1_PATH, LOGIN1_IFACE, "ListSeats");
    if (!call)
        return;
    DBusPendingCall *pending = nullptr;
    if (dbus_connection_send_with_reply(sbus_connection(), call,
                                        &pending, 1500) && pending) {
        dbus_pending_call_block(pending);
        DBusMessage *reply = dbus_pending_call_steal_reply(pending);
        s_available = reply &&
            dbus_message_get_type(reply) != DBUS_MESSAGE_TYPE_ERROR;
        if (reply)
            dbus_message_unref(reply);
        dbus_pending_call_unref(pending);
    }
    dbus_message_unref(call);
    fprintf(stderr, GALAXY_NAME ": logind probe %s\n",
            s_available ? "answered" : "not answered");
    if (s_available) {
        take_inhibitor();
        fprintf(stderr, GALAXY_NAME ": logind session control enabled\n");
    }
}

int logind_fill_fds(fd_set *set)
{
    return sbus_fill_fds(set);
}

void logind_dispatch(fd_set *readable)
{
    sbus_dispatch(readable);
}

void logind_shutdown(void)
{
    if (s_inhibitor_fd >= 0) {
        close(s_inhibitor_fd);
        s_inhibitor_fd = -1;
    }
}


/*
 * logind_set_brightness() — Manager.SetBrightness (the GNOME path; it
 * needs no udev rules and honors multi-seat).  Fire-and-forget with a
 * sysfs fallback for logind-less systems or a declining polkit: the
 * brightness applet re-reads sysfs on its next tick either way.
 * Signature: (u type, s name, u brightness) — type 2 = "raw" backlight
 * as GNOME's gsd uses with the sysfs class name.
 */
void logind_set_brightness(int percent, const char *device)
{
    if (percent < 0)
        percent = 0;
    if (percent > 100)
        percent = 100;
    char path[192];
    snprintf(path, sizeof path, "/sys/class/backlight/%s/brightness",
             device && *device ? device : "");
    char maxpath[192];
    snprintf(maxpath, sizeof maxpath,
             "/sys/class/backlight/%s/max_brightness",
             device && *device ? device : "");

    if (logind_available()) {
        DBusConnection *bus = sbus_connection();
        if (bus) {
            DBusMessage *call = dbus_message_new_method_call(
                LOGIN1_DEST, LOGIN1_PATH, LOGIN1_IFACE, "SetBrightness");
            if (call) {
                dbus_uint32_t kind = 2;            /* "raw" backlight   */
                char *name = (char *)(uintptr_t)device;
                long maxv = 0;
                FILE *f = fopen(maxpath, "r");
                if (f) {
                    if (fscanf(f, "%ld", &maxv) != 1)
                        maxv = 0;
                    fclose(f);
                }
                if (maxv < 2)
                    maxv = 100;
                dbus_uint32_t value =
                    (dbus_uint32_t)(percent * maxv / 100);
                dbus_message_append_args(call,
                        DBUS_TYPE_UINT32, &kind,
                        DBUS_TYPE_STRING, &name,
                        DBUS_TYPE_UINT32, &value,
                        DBUS_TYPE_INVALID);
                dbus_connection_send(bus, call, nullptr);
                dbus_message_unref(call);
                return;
            }
        }
    }
    /* fallback: write sysfs directly (unprivileged setups where udev
     * tags the file to the logged-in user) */
    FILE *f = fopen(maxpath, "r");
    long maxv = 0;
    if (f) {
        if (fscanf(f, "%ld", &maxv) != 1)
            maxv = 0;
        fclose(f);
    }
    if (maxv < 2)
        return;
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "%ld", (long)(percent * maxv / 100));
        fclose(f);
    }
}
void logind_suspend(LogindDone done, void *user)
{
    if (logind_available()) {
        /* interactive = TRUE: with FALSE polkit never consults its
         * authentication agent, so a suspend that is not implicitly
         * allowed (a second user logged in, an inhibitor, anything)
         * fails with "Interactive authentication required" and the
         * shell's own polkit agent (Common/polkit.c) is never reached.
         * TRUE lets that agent pop up exactly as the desktops do. */
        dbus_bool_t interactive = TRUE;
        manager_call("Suspend", DBUS_TYPE_BOOLEAN, &interactive,
                     done, user);
        return;
    }
    if (!fallback_run("systemctl suspend", done, user) && done)
        done(user, false, "Could not start the suspend request");
}

void logind_poweroff(LogindDone done, void *user)
{
    if (logind_available()) {
        dbus_bool_t interactive = TRUE;
        manager_call("PowerOff", DBUS_TYPE_BOOLEAN, &interactive,
                     done, user);
        return;
    }
    if (!fallback_run("systemctl poweroff", done, user) && done)
        done(user, false, "Could not start the power-off request");
}

void logind_reboot(LogindDone done, void *user)
{
    if (logind_available()) {
        dbus_bool_t interactive = TRUE;
        manager_call("Reboot", DBUS_TYPE_BOOLEAN, &interactive,
                     done, user);
        return;
    }
    if (!fallback_run("systemctl reboot", done, user) && done)
        done(user, false, "Could not start the reboot request");
}
/*
 * logind_hibernate() — Hibernate for the machines that support it; the
 * fallback shells out to systemctl like the other actions (the command
 * fails cleanly on systems without swap-to-disk).
 */
void logind_hibernate(LogindDone done, void *user)
{
    if (logind_available()) {
        dbus_bool_t interactive = TRUE;
        manager_call("Hibernate", DBUS_TYPE_BOOLEAN, &interactive,
                     done, user);
        return;
    }
    if (!fallback_run("systemctl hibernate", done, user) && done)
        done(user, false, "Could not start the hibernate request");
}

/*
 * logind_logout() — end THIS session, which is the shell's own
 * lifetime: Tools/galaxy-session execs galaxy, so leaving the main
 * loop (wm_quit_graceful(), the same orderly exit Super+Shift+Escape
 * uses) ends the session by itself — no logind call and no
 * XDG_SESSION_ID needed.  A Manager.TerminateSession is fired as belt
 * and braces for setups where the session outlives the process
 * (another leader, a desktop launched under a display manager): the
 * session id is sent AS A STRING (logind's Manager.TerminateSession
 * takes an 's'; the old code sent an object path and a real logind
 * rejected it with InvalidArgs), and only when one is actually
 * known — the empty-string loginctl fallback could never work.
 */
void logind_logout(LogindDone done, void *user)
{
    const char *session_id = getenv("XDG_SESSION_ID");
    if (logind_available() && session_id && *session_id) {
        char *id = (char *)(uintptr_t)session_id;   /* append_args wants */
        manager_call("TerminateSession",          /* a char ** argument */
                     DBUS_TYPE_STRING, &id, nullptr, nullptr);
    }
    wm_quit_graceful();          /* the shell is the session leader    */
    if (done)
        done(user, true, nullptr);
}
