/*
 * mock-polkit.c — a mock org.freedesktop.PolicyKit1 authority for the
 * polkit agent test (Tests/, section 4).
 *
 * Connects to the private dbus-daemon the test starts as the "system"
 * bus (DBUS_SYSTEM_BUS_ADDRESS), owns org.freedesktop.PolicyKit1 and
 * answers the call GalaxyShell's agent makes, logging it to stderr:
 *
 *   PolicyKit1.Authority.RegisterAuthenticationAgent((sa{sv}) subject,
 *   s locale, o object_path) -> method return.  The subject struct is
 *   parsed for its "name" property (the agent's unique bus name) and
 *   the object path is remembered — both are where the authority calls
 *   the agent back on, so the mock drives the wire exactly the way
 *   polkitd would.
 *
 * Stdin commands drive the agent side (one line per command):
 *   start [uid]     call AuthenticationAgent.BeginAuthentication on
 *                   the registered agent (action, message, empty
 *                   details, cookie "mock-cookie-N", identities
 *                   a(sa{sv}) carrying the one unix-user uid)
 *   cancel          call AuthenticationAgent.CancelAuthentication with
 *                   the last cookie
 *
 * Every message the mock receives is logged to stderr — Register calls
 * and the agent's deferred BeginAuthentication replies (the empty
 * method return the mock matches by reply serial, the Cancelled error
 * a dismissal answers with) — so the shell script can assert the full
 * round trip.
 *
 * Usage: mock-polkit 2>mockpolkit.log   (stdin: the command pipe)
 * Needs a session-style dbus-daemon at DBUS_SYSTEM_BUS_ADDRESS.
 */
#include <galaxy/galaxy.h>
#include <dbus/dbus.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>
#include <sys/select.h>

static DBusConnection *bus;

/* What the registration taught us about the agent. */
static char s_agent_name[128];            /* its unique bus name     */
static char s_agent_path[128];            /* its object path         */

/* The authentication the "start" command started. */
static unsigned s_uid = 1000;
static int s_cookie_n = 0;
static char s_cookie[64];
static dbus_uint32_t s_begin_serial = 0;  /* to match the reply      */

static void send_and_flush(DBusMessage *m)
{
    dbus_connection_send(bus, m, nullptr);
    dbus_connection_flush(bus);
    dbus_message_unref(m);
}

/*
 * reply_empty() — a bare method return for a well-formed agent call.
 */
static void reply_empty(DBusMessage *m)
{
    send_and_flush(dbus_message_new_method_return(m));
}

/*
 * on_message() — the authority's share of the bus: the registration
 * (parsed: the subject name and object path are what the authority
 * would remember) and, on the reply side, the deferred answers of the
 * BeginAuthentication call the mock itself started — matched by the
 * reply serial so the log can tell completed from dismissed.
 */
static DBusHandlerResult on_message(DBusConnection *c, DBusMessage *m,
                                    void *user)
{
    (void)c; (void)user;

    /* the deferred answers of the BeginAuthentication call the mock
     * itself started come back as method returns / errors with no
     * member name — matched by reply serial before anything else */
    if (dbus_message_get_type(m) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
            s_begin_serial != 0 &&
            dbus_message_get_reply_serial(m) == s_begin_serial) {
        fprintf(stderr, "polkit: agent answered BeginAuthentication "
                "(granted)\n");
        s_begin_serial = 0;
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_get_type(m) == DBUS_MESSAGE_TYPE_ERROR &&
            s_begin_serial != 0 &&
            dbus_message_get_reply_serial(m) == s_begin_serial) {
        fprintf(stderr, "polkit: agent dismissed BeginAuthentication: %s\n",
                dbus_message_get_error_name(m));
        s_begin_serial = 0;
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    const char *member = dbus_message_get_member(m);
    const char *iface = dbus_message_get_interface(m);
    if (!member || !iface)
        return DBUS_HANDLER_RESULT_HANDLED;

    if (strcmp(iface, "org.freedesktop.PolicyKit1.Authority") == 0 &&
            strcmp(member, "RegisterAuthenticationAgent") == 0) {
        DBusMessageIter args, subject, dict;
        const char *kind = nullptr, *name = nullptr, *locale = nullptr,
                   *path = nullptr;
        if (dbus_message_iter_init(m, &args) &&
                dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRUCT) {
            dbus_message_iter_recurse(&args, &subject);
            if (dbus_message_iter_get_arg_type(&subject) ==
                    DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&subject, &kind);
                if (dbus_message_iter_next(&subject) &&
                        dbus_message_iter_get_arg_type(&subject) ==
                            DBUS_TYPE_ARRAY) {
                    dbus_message_iter_recurse(&subject, &dict);
                    while (dbus_message_iter_get_arg_type(&dict) ==
                           DBUS_TYPE_DICT_ENTRY) {
                        DBusMessageIter entry;
                        dbus_message_iter_recurse(&dict, &entry);
                        const char *key = nullptr;
                        if (dbus_message_iter_get_arg_type(&entry) ==
                                DBUS_TYPE_STRING)
                            dbus_message_iter_get_basic(&entry, &key);
                        if (key && strcmp(key, "name") == 0 &&
                                dbus_message_iter_next(&entry) &&
                                dbus_message_iter_get_arg_type(&entry) ==
                                    DBUS_TYPE_VARIANT) {
                            DBusMessageIter variant;
                            dbus_message_iter_recurse(&entry, &variant);
                            if (dbus_message_iter_get_arg_type(&variant) ==
                                    DBUS_TYPE_STRING)
                                dbus_message_iter_get_basic(&variant, &name);
                        }
                        dbus_message_iter_next(&dict);
                    }
                }
            }
        }
        if (dbus_message_iter_next(&args) &&
                dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&args, &locale);
        if (dbus_message_iter_next(&args) &&
                dbus_message_iter_get_arg_type(&args) ==
                    DBUS_TYPE_OBJECT_PATH)
            dbus_message_iter_get_basic(&args, &path);

        snprintf(s_agent_name, sizeof s_agent_name, "%s",
                 name ? name : "");
        snprintf(s_agent_path, sizeof s_agent_path, "%s",
                 path ? path : "");
        fprintf(stderr, "polkit: RegisterAuthenticationAgent "
                "subject=%s name=%s path=%s locale=%s\n",
                kind ? kind : "?", s_agent_name, s_agent_path,
                locale ? locale : "?");
        reply_empty(m);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    dbus_connection_flush(bus);
    return DBUS_HANDLER_RESULT_HANDLED;
}

/*
 * call_begin_authentication() — the authority's side of the protocol:
 * BeginAuthentication(action_id, message, icon, details, cookie,
 * identities) on the agent's unique name and object path, with the
 * identities a(sa{sv}) array holding one ("unix-user", {"uid": u})
 * struct — the exact shape polkitidentity.c puts on the wire.
 */
static void call_begin_authentication(void)
{
    if (!s_agent_name[0] || !s_agent_path[0]) {
        fprintf(stderr, "mock: start: no registered agent yet\n");
        return;
    }
    DBusMessage *call = dbus_message_new_method_call(
        s_agent_name, s_agent_path,
        "org.freedesktop.PolicyKit1.AuthenticationAgent",
        "BeginAuthentication");
    if (!call)
        return;

    s_cookie_n++;
    snprintf(s_cookie, sizeof s_cookie, "mock-cookie-%d", s_cookie_n);

    DBusMessageIter args, details, ids, id_struct, dict, entry, variant;
    const char *action_id = "org.galaxyshell.mock.action";
    const char *message = "Mock authorization is required";
    const char *icon = "";
    dbus_message_iter_init_append(call, &args);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &action_id);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &message);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &icon);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{ss}",
                                     &details);
    dbus_message_iter_close_container(&args, &details);
    const char *cookie = s_cookie;   /* append_basic wants a char ** */
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &cookie);
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "(sa{sv})",
                                     &ids);
    dbus_message_iter_open_container(&ids, DBUS_TYPE_STRUCT, nullptr,
                                     &id_struct);
    const char *kind = "unix-user";
    dbus_message_iter_append_basic(&id_struct, DBUS_TYPE_STRING, &kind);
    dbus_message_iter_open_container(&id_struct, DBUS_TYPE_ARRAY, "{sv}",
                                     &dict);
    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                     &entry);
    const char *key = "uid";
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "u",
                                     &variant);
    dbus_uint32_t uid = s_uid;
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT32, &uid);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(&dict, &entry);
    dbus_message_iter_close_container(&id_struct, &dict);
    dbus_message_iter_close_container(&ids, &id_struct);
    dbus_message_iter_close_container(&args, &ids);

    dbus_connection_send(bus, call, &s_begin_serial);
    dbus_connection_flush(bus);
    dbus_message_unref(call);
    fprintf(stderr, "mock: BeginAuthentication(cookie=%s uid=%u) sent\n",
            s_cookie, s_uid);
}

/*
 * call_cancel_authentication() — the authority withdrawing the pending
 * authentication: CancelAuthentication(cookie) on the same agent.
 */
static void call_cancel_authentication(void)
{
    if (!s_agent_name[0] || !s_agent_path[0]) {
        fprintf(stderr, "mock: cancel: no registered agent yet\n");
        return;
    }
    if (!s_cookie[0]) {
        fprintf(stderr, "mock: cancel: no open cookie\n");
        return;
    }
    DBusMessage *call = dbus_message_new_method_call(
        s_agent_name, s_agent_path,
        "org.freedesktop.PolicyKit1.AuthenticationAgent",
        "CancelAuthentication");
    if (!call)
        return;
    const char *cookie = s_cookie;
    dbus_message_append_args(call, DBUS_TYPE_STRING, &cookie,
                             DBUS_TYPE_INVALID);
    send_and_flush(call);
    fprintf(stderr, "mock: CancelAuthentication(cookie=%s) sent\n",
            s_cookie);
}

int main(void)
{
    DBusError error;
    dbus_error_init(&error);
    bus = dbus_bus_get(DBUS_BUS_SYSTEM, &error);
    if (!bus) {
        fprintf(stderr, "mock: cannot connect: %s\n",
                error.message ? error.message : "unknown");
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    if (dbus_bus_request_name(bus, "org.freedesktop.PolicyKit1",
                              DBUS_NAME_FLAG_DO_NOT_QUEUE,
                              &error) != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
        fprintf(stderr, "mock: cannot own org.freedesktop.PolicyKit1\n");
        return 1;
    }
    if (!dbus_connection_add_filter(bus, on_message, nullptr, nullptr)) {
        fprintf(stderr, "mock: cannot install the filter\n");
        return 1;
    }
    fprintf(stderr, "mock: ready\n");

    /* The canonical libdbus loop: read_write_dispatch services the bus
     * (filters included) with a small timeout; stdin is drained
     * non-blocking in between, so commands and calls never block each
     * other. */
    fcntl(STDIN_FILENO, F_SETFL,
          fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
    char line[128];
    int line_len = 0;
    bool stdin_open = true;
    while (true) {
        while (stdin_open) {
            char chunk[64];
            ssize_t got = read(STDIN_FILENO, chunk, sizeof chunk);
            if (got < 0)
                break;                      /* EAGAIN: nothing to read */
            if (got == 0) {
                stdin_open = false;          /* writer closed: serve on */
                break;
            }
            for (ssize_t i = 0; i < got; i++) {
                if (chunk[i] == '\n' || line_len >= (int)sizeof line - 1) {
                    line[line_len] = '\0';
                    line_len = 0;
                    if (strncmp(line, "start", 5) == 0) {
                        unsigned uid = 1000;
                        if (line[5] == ' ')
                            uid = (unsigned)atoi(line + 6);
                        s_uid = uid;
                        call_begin_authentication();
                    } else if (strcmp(line, "cancel") == 0) {
                        call_cancel_authentication();
                    }
                } else {
                    line[line_len++] = chunk[i];
                }
            }
        }
        if (!dbus_connection_read_write_dispatch(bus, 50))
            break;                          /* bus disconnected */
    }
    return 0;
}
