/*
 * main.c — GalaxyShell entry point and the unified event loop.
 *
 * All shell modules share one loop: the wlroots backend's neutral
 * GalaxyEvent queue is dispatched to the UI layer first (panel +
 * popovers, launcher, Settings, taskbar, OSD — see
 * Include/galaxy/backend.h); whatever it does not consume falls
 * through to the WM's key handler.  A select() timeout drives the
 * effects clock (the scene animations), the panel's second hand and
 * OSD expiry, and the XWayland connection (the XEmbed tray host)
 * joins the same select set.
 *
 * main.c is the backend seam: it owns the order the loop polls the
 * wl event loop, the XWayland socket and every async system poll.
 */
#include "galaxy/galaxy.h"
#include "galaxy/wayland_internal.h"

#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <locale.h>
#include <signal.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <dbus/dbus.h>            /* dbus_shutdown: free libdbus caches */

/* ================================================================== */
/* Session state log — the auto-logout forensics                      */
/* ================================================================== */
/*
 * A compositor session that dies "a few seconds after login" leaves
 * no evidence: GDM/SDDM throw the session's stderr away, and the
 * greeter the user lands back on has nothing to show.  Everything
 * the shell itself knows about its own death — boot, clean exit,
 * crash signal, failed backend — is therefore appended to
 *
 *   ${XDG_STATE_HOME:-$HOME/.local/state}/galaxyshell/session.log
 *
 * and Tools/galaxy-session appends the compositor's captured stderr
 * (wlroots/libseat messages included) to the same file, so the log
 * tells the whole story.  `galaxy-doctor` prints it. */
static int g_state_log_fd = -1;

static void state_log_open(void)
{
    char dir[512], path[512];
    const char *xsh = getenv("XDG_STATE_HOME");
    if (xsh && xsh[0] == '/') {
        snprintf(dir, sizeof dir, "%s/galaxyshell", xsh);
    } else {
        const char *home = getenv("HOME");
        if (!home || home[0] != '/')
            return;                    /* nowhere to put it: run without */
        char local[512], base[512];
        snprintf(local, sizeof local, "%s/.local", home);
        mkdir(local, 0700);            /* a fresh account may lack it  */
        snprintf(base, sizeof base, "%s/.local/state", home);
        mkdir(base, 0700);            /* EEXIST is fine */
        snprintf(dir, sizeof dir, "%s/galaxyshell", base);
    }
    mkdir(dir, 0700);
    snprintf(path, sizeof path, "%s/session.log", dir);
    g_state_log_fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
}

static void state_log_line(const char *what)
{
    if (g_state_log_fd < 0)
        return;
    char stamp[24] = "";
    time_t t = time(nullptr);
    struct tm tm;
    if (localtime_r(&t, &tm))
        strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S", &tm);
    char line[640];
    int n = snprintf(line, sizeof line, "%s galaxy: %s\n", stamp, what);
    if (n > 0)
        (void)write(g_state_log_fd, line, (size_t)n);
}

/* signal-safe decimal append (no printf family inside a handler) */
static size_t state_log_append_int(char *dst, size_t n, int v)
{
    if (v < 0) { dst[n++] = '-'; v = -v; }
    if (v == 0) { dst[n++] = '0'; return n; }
    char tmp[12];
    int t = 0;
    while (v && t < 11) { tmp[t++] = (char)('0' + v % 10); v /= 10; }
    while (t) dst[n++] = tmp[--t];
    return n;
}

/* on_crash_signal() — record the crash, then die honestly.  The
 * handler writes one line with write(2) only (async-signal-safe),
 * restores the default disposition and re-raises so a core dump and
 * the DM's crash bookkeeping still happen as they would have. */
static void on_crash_signal(int sig)
{
    if (g_state_log_fd >= 0) {
        char line[128];
        size_t n = 0;
        const char *msg = "compositor crashed with signal ";
        while (*msg) line[n++] = *msg++;
        n = state_log_append_int(line, n, sig);
        line[n++] = '\n';
        (void)write(g_state_log_fd, line, n);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

/* ================================================================== */
/* Signals and the event loop                                          */
/* ================================================================== */

/*
 * on_signal() — SIGINT/SIGTERM handler: only lowers g_running.
 * Signal handlers may only touch async-signal-safe state; the real
 * shutdown (restoring clients, tearing the server down) happens in the
 * main loop once it notices the flag.
 */
/* SIGHUP handler: request a config reload (the loop does the work —
 * only async-signal-safe state may be touched in here). */
static bool g_reload_requested;

static void on_signal(int sig)
{
    if (sig == SIGHUP) {
        g_reload_requested = true;
        return;
    }
    g_running = false;
}

/*
 * shell_dispatch() — route one neutral GalaxyEvent to the UI layer:
 * the panel and its popovers, the launcher overlay, the Settings
 * dialog, the dock and the OSD bubbles.
 *
 * Returns true when the event was consumed — the WM core
 * (wm_key_event) then ignores it.  This is the neutral seam from
 * section 2 of Settings/TODO.md: Panel/, Applets/, Launcher/,
 * Settings/, OSD/ and Components/ receive GalaxyEvents through these
 * calls, never backend events.  (The dock still gets pointer data
 * through Taskbar/ — the ROUTING decision is made here on the neutral
 * event, the handlers take GalaxyPointerEvent.)
 */
static bool shell_dispatch(GalaxyEvent *g)
{
    switch (g->type) {
    case GEV_POINTER_PRESS:
        if (g->window == g_panel_win) {          /* a panel applet was hit */
            panel_click(&g->u.pointer);
            return true;
        }
        if (session_menu_is_window(g->window)) {
            session_menu_button(&g->u.pointer);
            return true;
        }
        if (calendar_is_window(g->window)) {    /* the clock's calendar */
            calendar_button(&g->u.pointer);
            return true;
        }
        if (notify_popup_is_window(g->window)) { /* the notification center */
            notify_popup_button(&g->u.pointer);
            return true;
        }
        if (polkit_is_window(g->window)) {       /* the polkit dialog */
            polkit_button(&g->u.pointer);
            return true;
        }
        if (sni_menu_is_window(g->window)) {       /* a tray item's menu */
            sni_menu_button(&g->u.pointer, (Time)now_ms());
            return true;
        }
        if (popover_is_window(g->window)) {      /* the overflow popover */
            popover_button(&g->u.pointer);
            return true;
        }
        if (displays_dialog_is_window(g->window)) {  /* display ask dialog */
            displays_dialog_button(&g->u.pointer);
            return true;
        }
        if (g->window == taskbar_window() ||
                g->window == taskbar_preview_window()) {
            taskbar_click(&g->u.pointer);
            return true;
        }
        if (osd_is_window(g->window)) {          /* a notification bubble */
            osd_button(&g->u.pointer);           /* action buttons / dismiss */
            return true;
        }
        if (settings_is_window(g->window)) {
            settings_button(&g->u.pointer);      /* a settings row/button */
            return true;
        }
        if (launcher_is_open()) {                /* launcher rows / scrim */
            launcher_button(&g->u.pointer);
            return true;
        }
        return false;

    case GEV_POINTER_RELEASE:
        if (g->window == g_panel_win)
            panel_release(&g->u.pointer);   /* press feedback ends; the
                                              * frame drag still finishes
                                              * in the backend's router */
        return false;

    case GEV_POINTER_MOTION:
        if (g->window == g_panel_win) {
            panel_motion(&g->u.pointer);         /* hover glow retarget */
            return true;
        }
        if (popover_is_window(g->window)) {      /* the overflow strip */
            popover_motion(&g->u.pointer);
            return true;
        }
        if (displays_dialog_is_window(g->window)) {
            displays_dialog_motion(&g->u.pointer);
            return true;
        }
        if (sni_menu_is_window(g->window)) {       /* tray menu hover */
            sni_menu_motion(&g->u.pointer);
            return true;
        }
        if (g->window == taskbar_window() ||
                g->window == taskbar_preview_window()) {
            taskbar_motion(&g->u.pointer);
            return true;
        }
        return false;

    case GEV_POINTER_LEAVE:
        if (g->window == g_panel_win) {
            panel_leave();                       /* fade the hover glow out */
            return true;
        }
        if (popover_is_window(g->window)) {
            popover_leave();
            return true;
        }
        if (g->window == taskbar_window() ||
                g->window == taskbar_preview_window()) {
            taskbar_leave();
            return true;
        }
        return false;

    case GEV_KEY_PRESS:
        /* the screen lock eats every key while it holds the grabs
         * (the lock surface is the only thing that can unlock it) */
        if (lock_screen_active()) {
            lock_screen_key(&g->u.key);
            return true;
        }
        if (polkit_key(&g->u.key))            /* the polkit dialog ate it */
            return true;
        /* the open launcher and Settings GUI eat keys before the WM's
         * Super chords see them (the original wm_key() prefix) */
        if (launcher_is_open() && launcher_key(&g->u.key))
            return true;                         /* the launcher consumed it */
        if (settings_is_open() && settings_key(&g->u.key))
            return true;                         /* the settings GUI ate it */
        if (displays_dialog_is_open()) {
            displays_dialog_key(&g->u.key);
            return true;
        }
        return false;

    case GEV_EXPOSE:
        if (lock_screen_is_window(g->window)) {
            lock_screen_expose(g->window);
            return true;
        }
        if (polkit_is_window(g->window)) {
            polkit_expose(g->window);
            return true;
        }
        if (g->window == g_panel_win) {
            panel_expose(g->u.expose.x, g->u.expose.y,
                        g->u.expose.width, g->u.expose.height);
            return true;
        }
        if (session_menu_is_window(g->window)) {
            session_menu_expose(g->window);
            return true;
        }
        if (calendar_is_window(g->window)) {
            calendar_expose(g->window);
            return true;
        }
        if (notify_popup_is_window(g->window)) {
            notify_popup_expose(g->window);
            return true;
        }
        if (sni_menu_is_window(g->window)) {
            sni_menu_expose(g->window);
            return true;
        }
        if (popover_is_window(g->window)) {
            popover_paint();                    /* redraw the strip */
            return true;
        }
        if (displays_dialog_is_window(g->window)) {
            displays_dialog_paint();
            return true;
        }
        if (g->window == taskbar_window()) {
            taskbar_update();                    /* repaint the taskbar */
            return true;
        }
        if (g->window == taskbar_preview_window()) {
            taskbar_update();
            return true;
        }
        if (settings_is_window(g->window)) {
            settings_paint();                    /* redraw the dialog */
            return true;
        }
        if (launcher_is_open() && launcher_is_window(g->window)) {
            launcher_paint();                    /* redraw the overlay */
            return true;
        }
        if (osd_is_window(g->window)) {
            osd_expose(g->window);               /* a bubble needs redrawing */
            return true;
        }
        return false;                             /* a frame was damaged */

    default:
        return false;                             /* WM core territory */
    }
}

/*
 * dispatch_neutral() — feed one GalaxyEvent to every interested
 * consumer, in order: the UI layer consumes what it owns
 * (shell_dispatch), and whatever it did not want reaches the WM's key
 * handler (bindings, Super chords).
 */
static void dispatch_neutral(GalaxyEvent *g)
{
    if (g->type == GEV_KEY_PRESS) {
        if (!shell_dispatch(g))
            wm_key_event(&g->u.key);
        return;
    }
    if (g->type == GEV_KEY_RELEASE) {
        if (!shell_dispatch(g))
            wm_key_release_event(&g->u.key);
        return;
    }
    shell_dispatch(g);
    if (g->type == GEV_OUTPUT_CHANGE)
        displays_enumerate();
}

/*
 * shutdown_shell() — request every managed app to close, then
 * force-close any windows still alive after a short grace period
 * before tearing down the effects and the server.
 */
static void shutdown_shell(void)
{
    /* ask every client to close; the compositor drops the surfaces as
     * they unmap (wm_unmanage_toplevel) */
    for (Client *c = g_clients; c; c = c->next)
        wm_close(c);

    unsigned long deadline = now_ms() + 1000;
    while (g_clients && now_ms() < deadline) {
        backend_wayland_dispatch(20);
        while (backend->pending()) {
            GalaxyEvent g;
            if (backend->next(&g)) {
                if (g.type == GEV_KEY_PRESS)
                    continue;
                dispatch_neutral(&g);
            }
        }
    }

    while (g_clients)
        wm_unmanage(g_clients, true);

    syspoll_shutdown();                      /* abort pending queries */
    workspace_proto_shutdown();              /* ext-workspace global */
    notifications_shutdown();
    ipc_shutdown();
    sni_shutdown();
    upower_shutdown();                        /* feeds off the system bus */
    polkit_shutdown();                       /* dismiss + drop the dialog */
    logind_shutdown();                       /* release the sleep lock */
    /* libdbus keeps process-global caches until this; every private
     * connection (notifications, ipc, SNI — all closed and unref'd by
     * now) must be gone first. */
    dbus_shutdown();
    displays_shutdown();
    session_menu_shutdown();
    calendar_shutdown();                     /* the clock's popup      */
    notify_applet_shutdown();                /* the notification center */
    popover_shutdown();                      /* release grab + strip */
    tray_shutdown();
    taskbar_shutdown();
    launcher_shutdown();
    osd_shutdown();                          /* destroy bubbles/pill */
    lock_screen_shutdown();                  /* tear the lock surface down */
    compositor_shutdown();
    wallpaper_shutdown();                    /* free the backdrop */
    icons_shutdown();                        /* free the icon cache */
    theme_shutdown();                        /* close fonts, drop caches */
    backend->disconnect();
}

/*
 * main() — boot the compositor, init every module in dependency
 * order, run the loop.
 *
 * Init order matters: the config is read first (everything below is
 * themed from it — palette, fonts, radii, blur, icon theme), then the
 * theme and icon search paths, the backdrop and the effects next,
 * the WM's bindings before the panel maps, launcher and OSD last.
 * The loop then dispatches the wlroots event sources, drains the
 * neutral GalaxyEvent queue, ticks OSD timers, advances the scene
 * animations at the display rate, refreshes the panel clock once per
 * second, and sleeps in select() until the next event or tick.
 */
int main(void)
{
    setlocale(LC_ALL, "");                    /* for UTF-8 text conversion */

    state_log_open();               /* forensics live past the death  */
    state_log_line("session started");

    signal(SIGINT,  on_signal);               /* graceful exit on Ctrl+C   */
    signal(SIGTERM, on_signal);               /* ... and on kill          */
    signal(SIGHUP,  on_signal);               /* reload config (Sec 9) */

    /* crash forensics: the state log gets the signal, then the default
     * action takes over (core dump / DM crash handling as before) */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_crash_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;     /* a second crash runs the default */
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGABRT, &sa, nullptr);
    sigaction(SIGBUS,  &sa, nullptr);
    sigaction(SIGFPE,  &sa, nullptr);

    if (!backend_wayland_init()) {    /* boots wlroots: backend, renderer,
                                       * scene, seat, xdg-shell, XWayland */
        fprintf(stderr, GALAXY_NAME ": cannot start the Wayland display\n");
        state_log_line("FATAL: cannot start the Wayland display — "
                       "see the stderr captured above (wlroots, libseat)");
        return 1;
    }

    config_load();                 /* galaxy.conf from the XDG paths   */
    backend_wayland_theme_init();    /* GTK_THEME env + XSETTINGS on the
                                      * XWayland display, after config   */
    state_apply_workspaces();       /* [workspaces] names / tiling      */
    util_install_error_handler();   /* X traps + SIGCHLD policy */
    theme_init();                   /* sheet palette + fonts (config) */
    icons_init();                   /* icon theme search paths (config)  */
    wallpaper_init();               /* the galaxy backdrop scene canvas  */
    compositor_init(false);         /* the effects layer                  */
    wm_init();                      /* key bindings + Super grabs         */
    panel_init();                   /* top bar + its applets   */
    tray_init();                    /* XEmbed system tray host (XWayland) */
    sni_init();                     /* StatusNotifierItem host */
    sni_gtk_warmup();               /* hot GTK caches before the first
                                      * tray-menu click (Applets/sni_gtk.c) */
    launcher_init();                /* .desktop scan + overlay */
    taskbar_init();                 /* bottom dock + app pins   */
    osd_init();                      /* bubbles, created later  */
    notifications_init();            /* session-bus notification endpoint */
    ipc_init();                      /* org.galaxyshell.Control + galaxyctl */
    logind_init();                   /* session power + PrepareForSleep  */
    upower_init();                   /* battery feed when UPower answers */
    polkit_init();                   /* PolicyKit authentication agent */
    displays_enumerate();             /* outputs + hotplug watch */
    workspace_proto_init();           /* ext-workspace-v1 for external
                                       * panels/pagers (Sec 10) */

    osd_message("Welcome to " GALAXY_NAME,
                "Super+Space launcher · Super+T tiling · Super+Q close");

    unsigned long long last_paint_us = 0;      /* monotonic frame timestamp */
    unsigned long next_second = now_ms() + 1000;   /* next panel clock tick */
    unsigned long next_fps = now_ms() + 250;
    int wlfd = backend->fd();           /* the wl event loop's socket     */
    int xfd = -1;                       /* the XWayland connection (tray)  */

    while (g_running) {
        /* Drain the wlroots event sources, then every already-queued
         * neutral event, before doing timed work. */
        backend_wayland_dispatch(0);
        while (backend->pending() && g_running) {
            GalaxyEvent g;
            if (!backend->next(&g))
                break;
            if (!backend->translate(&g, &g))
                continue;
            dispatch_neutral(&g);
        }
        notifications_dispatch(nullptr);
        ipc_dispatch(nullptr);
        logind_dispatch(nullptr);          /* system-bus replies + signals */
        polkit_dispatch(nullptr);
        if (g_reload_requested) {    /* SIGHUP: re-read galaxy.conf */
            g_reload_requested = false;
            config_load();
            panel_applets_order_refresh();
            theme_reapply();
            wallpaper_reapply();
            panel_resize();
            panel_update();
            taskbar_update();
            frame_reconfigure_all();
            osd_message(GALAXY_NAME, "configuration reloaded");
        }
        if (!g_running)
            break;                             /* a handler asked us to quit */

        /* Watch the wl loop, the XWayland connection and every async
         * system poll's pipe.  (fd >= FD_SETSIZE would corrupt the
         * on-stack fd_set: guard the set and complain once instead.) */
        fd_set fds;
        FD_ZERO(&fds);
        if (wlfd >= 0) {
            if (wlfd < FD_SETSIZE)
                FD_SET(wlfd, &fds);
            else
                fprintf(stderr, GALAXY_NAME ": wl fd %d >= FD_SETSIZE; "
                        "not polled this round\n", wlfd);
        }
        int maxfd = wlfd < FD_SETSIZE ? wlfd : -1;
        xfd = tray_fill_fds(&fds);              /* -1 while XWayland is down */
        if (xfd > maxfd)
            maxfd = xfd;
        int sysfd = syspoll_fill_fds(&fds);
        if (sysfd > maxfd)
            maxfd = sysfd;
        int notifyfd = notifications_fill_fds(&fds);
        if (notifyfd > maxfd)
            maxfd = notifyfd;
        int snifd = sni_fill_fds(&fds);
        if (snifd > maxfd)
            maxfd = snifd;
        int gtkfd = sni_gtk_watch_fds(&fds); /* spawned menu helper */
        if (gtkfd > maxfd)
            maxfd = gtkfd;
        int ipcfd = ipc_fill_fds(&fds);
        if (ipcfd > maxfd)
            maxfd = ipcfd;
        int sbusfd = logind_fill_fds(&fds);   /* shared system bus */
        if (sbusfd > maxfd)
            maxfd = sbusfd;

        unsigned long now = now_ms();
        osd_tick();                            /* expire/fade notifications */
        sni_tick();                            /* SNI calls that timed out */
        sni_menu_tick();                       /* reload a changed tray menu */
        upower_tick();                         /* battery push: re-read out of band */
        notifications_tick();
        taskbar_tick();                        /* intellihide + slide animation */
        panel_tick();                          /* applet glide + popover slide */

        /* Advance the scene animations at the display rate (the scene
         * repaints only when something actually changed). */
        unsigned long long frame_now_us = now_us();
        unsigned long long frame_interval = compositor_frame_interval_us();
        if (compositor_needs_paint()) {
            compositor_paint((double)frame_now_us / 1000000.0);
            last_paint_us = frame_now_us;
        }

        /* Once per second: refresh the clock/date on the panel. */
        if (now >= next_second) {
            tray_tick();                 /* also collects applet exits */
            network_tick();              /* NM poll owed this 5 s window */
            bluetooth_tick();            /* BlueZ poll owed likewise     */
            mpris_tick();               /* MPRIS poll owed likewise     */
            displays_enumerate();        /* output hotplug watch        */
            session_idle_tick(backend->idle_seconds());
            backend_wayland_xsettings_refresh();  /* live GTK theme switch  */
            theme_palette_refresh();           /* [gtk] follow_theme    */
            panel_update();
            next_second = now + 1000;
        }
        if (now >= next_fps) {
            panel_refresh_fps();
            next_fps = now + 250;
        }

        /* Sleep until the next frame, event or panel second tick.
         * The select() below also wakes on syspoll pipes (maxfd+1). */
        unsigned long long wait_us = 200000ULL;
        if (compositor_needs_paint()) {
            unsigned long long elapsed = now_us() - last_paint_us;
            wait_us = elapsed < frame_interval ? frame_interval - elapsed : 1000ULL;
        } else if (taskbar_animating() || popover_is_open()) {
            /* the dock slide / popover glide still advance at the
             * frame rate instead of stepping every 200 ms */
            wait_us = 16000ULL;
        }
        if (next_second > now) {
            unsigned long long clock_wait =
                (unsigned long long)(next_second - now) * 1000ULL;
            if (clock_wait < wait_us)
                wait_us = clock_wait;
        }
        if (next_fps > now) {
            unsigned long long fps_wait =
                (unsigned long long)(next_fps - now) * 1000ULL;
            if (fps_wait < wait_us)
                wait_us = fps_wait;
        }
        struct timeval tv;
        tv.tv_sec = (time_t)(wait_us / 1000000ULL);
        tv.tv_usec = (suseconds_t)(wait_us % 1000000ULL);

        if (select(maxfd + 1, &fds, nullptr, nullptr, &tv) < 0 &&
                errno != EINTR)
            perror(GALAXY_NAME ": select");
        if (!g_running)
            break;
        /* readable sources dispatch below, after the next pass drains
         * the wl loop first — but the X socket needs its own drain: */
        if (xfd >= 0 && FD_ISSET(xfd, &fds))
            tray_dispatch_pending();
        syspoll_dispatch(&fds);            /* poll outputs arrived */
        notifications_dispatch(&fds);
        sni_dispatch(&fds);                /* SNI watcher items      */
        sni_gtk_dispatch(&fds);            /* popover helper readiness */
        ipc_dispatch(&fds);                /* galaxyctl remote control */
        logind_dispatch(&fds);             /* system bus became readable */
        polkit_dispatch(&fds);             /* agent replies + cancels */
    }

    shutdown_shell();
    fprintf(stderr, GALAXY_NAME ": goodbye\n");
    state_log_line("clean exit");
    return 0;
}
