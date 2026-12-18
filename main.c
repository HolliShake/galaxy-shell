/*
 * main.c — GalaxyShell entry point and the unified event loop.
 *
 * All shell modules share one connection and one loop: events are
 * dispatched first to the compositor tracker (which must see every
 * window lifecycle event before the WM mangles the tree), then the
 * backend translates the native event into the neutral GalaxyEvent
 * and the UI layer (panel + popovers, launcher, Settings, taskbar,
 * OSD — see Include/galaxy/backend.h) gets it first; whatever it does
 * not consume falls through to the WM dispatch.  A select() timeout
 * drives the compositor's animation clock, the panel's second hand
 * and OSD expiry.
 *
 * main.c is the backend seam: it is the one module besides
 * Backend/backend_x11.c, Window/ and Compositor/ that touches native
 * X11, because it owns the XEvent ⇄ GalaxyEvent translation point.
 */
#include "galaxy/galaxy.h"
#include <sys/select.h>
#include <locale.h>
#include <errno.h>
#include <dbus/dbus.h>            /* dbus_shutdown: free libdbus caches */

/*
 * on_signal() — SIGINT/SIGTERM handler: only lowers g_running.
 * Signal handlers may only touch async-signal-safe state; the real
 * shutdown (restoring clients, unredirecting) happens in the main loop
 * once it notices the flag.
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
 * (wm_dispatch) then ignores it.  This is the neutral seam from
 * section 2 of Settings/TODO.md: Panel/, Applets/, Launcher/,
 * Settings/, OSD/ and Components/ receive GalaxyEvents through these
 * calls, never XEvents.  (The dock still takes the raw X button/
 * motion structs — Taskbar/ is an X11 module per Docs/BACKEND.md —
 * but the ROUTING decision is made here on the neutral event.)
 */
static bool shell_dispatch(GalaxyEvent *g, XEvent *x)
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
            sni_menu_button(&g->u.pointer, x->xbutton.time);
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
            taskbar_click(&x->xbutton);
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
                                              * in wm_dispatch */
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
            taskbar_motion(&x->xmotion);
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
        if (x->xexpose.count > 0)
            return true;                   /* wait for the last in the series */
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
 * dispatch() — feed one X event to every interested module, in order.
 *
 * 1. The compositor tracker gets all Create/Map/Unmap/Destroy notifies
 *    of non-client windows first, so its bookkeeping matches the tree
 *    before the WM responds (the WM reparents on MapRequest, which
 *    changes what the tracker would see).
 * 2. The tray host takes its XEmbed protocol events — dock requests and
 *    everything that concerns an embedded plug — and consumes them, so
 *    the window manager never frames a plug.
 * 3. The backend translates the event into the neutral GalaxyEvent;
 *    the UI layer consumes what it owns (shell_dispatch) and the WM
 *    dispatch receives everything else.
 */
static void dispatch(XEvent *e)
{
    compositor_handle_event(e);
    switch (e->type) {
    case CreateNotify:
        if (e->xcreatewindow.parent == root &&
                !wm_find_client(e->xcreatewindow.window)) {
            compositor_track_create(e->xcreatewindow.window,
                                     e->xcreatewindow.override_redirect);
            compositor_track_configure(e->xcreatewindow.window,
                    e->xcreatewindow.x, e->xcreatewindow.y,
                    e->xcreatewindow.width, e->xcreatewindow.height);
        }
        break;
    case ConfigureNotify:
        /* During a pointer drag the drag path (frames.c) installs the
         * dragged frame's geometry itself, ahead of this event loop;
         * ConfigureNotifies from earlier motion samples can still be
         * queued behind it and must not rewind the compositor to an
         * older position — but only for THAT frame.  A drag can also
         * re-tile every other window at its very start (dragging a
         * tiled client pops it out of the layout), and dropping those
         * frames' notifies left the survivors drawn at their old
         * tiles, unrepaired until some later retile happened to move
         * them. */
        if (!frame_dragging() ||
                wm_find_frame(e->xconfigure.window) != frame_drag_client())
            compositor_track_configure(e->xconfigure.window,
                    e->xconfigure.x, e->xconfigure.y,
                    e->xconfigure.width, e->xconfigure.height);
        break;
    case MapNotify:
        if (!wm_find_client(e->xmap.window))
            compositor_track_map(e->xmap.window);
        break;
    case UnmapNotify:
        if (!wm_find_client(e->xunmap.window))
            compositor_track_unmap(e->xunmap.window);
        break;
    case DestroyNotify:
        if (!wm_find_client(e->xdestroywindow.window))
            compositor_track_destroy(e->xdestroywindow.window);
        break;
    case ReparentNotify:
        if (e->xreparent.event == root) {
            if (e->xreparent.parent == root)
                compositor_track_create(e->xreparent.window, false);
            else
                compositor_track_destroy(e->xreparent.window);
        }
        break;
    default:
        break;
    }
    if (tray_dispatch(e))
        return;                            /* the tray's own business */

    /* The neutral seam: the UI modules see the GalaxyEvent first; the
     * WM core runs only when they did not consume it. */
    GalaxyEvent gev;
    if (backend->translate(e, &gev) && shell_dispatch(&gev, e))
        return;
    wm_dispatch(e);
}

/*
 * shutdown_shell() — request every managed app to close, then force-close
 * any windows still alive after a short grace period before tearing down
 * the compositor and X connection.
 */
static void shutdown_shell(void)
{
    struct ClosingClient {
        Window win;
        bool destroyed;
    };
    size_t n = 0;
    for (Client *c = g_clients; c; c = c->next)
        n++;
    struct ClosingClient *closing = xmalloc(n * sizeof *closing);
    size_t i = 0;
    for (Client *c = g_clients; c; c = c->next) {
        closing[i++] = (struct ClosingClient){ .win = c->win };
        wm_close(c);
    }
    XSync(dpy, False);

    unsigned long deadline = now_ms() + 1500;
    int xfd = ConnectionNumber(dpy);
    while (now_ms() < deadline) {
        bool all_destroyed = true;
        for (size_t j = 0; j < n; j++)
            if (!closing[j].destroyed) {
                all_destroyed = false;
                break;
            }
        if (all_destroyed)
            break;

        while (XPending(dpy)) {
            XEvent e;
            XNextEvent(dpy, &e);
            if (e.type == DestroyNotify)
                for (size_t j = 0; j < n; j++)
                    if (closing[j].win == e.xdestroywindow.window)
                        closing[j].destroyed = true;
            dispatch(&e);
        }

        struct timeval wait = { .tv_sec = 0, .tv_usec = 20000 };
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(xfd, &fds);
        if (select(xfd + 1, &fds, nullptr, nullptr, &wait) < 0 &&
                errno != EINTR)
            perror(GALAXY_NAME ": shutdown wait");
    }

    for (size_t j = 0; j < n; j++) {
        if (closing[j].destroyed)
            continue;
        xtrap_push();
        XKillClient(dpy, closing[j].win);
        xtrap_pop();
        Client *c = wm_find_client(closing[j].win);
        if (c)
            wm_unmanage(c, true);
    }
    free(closing);
    XSync(dpy, False);
    syspoll_shutdown();                      /* abort pending queries */
    notifications_shutdown();
    ipc_shutdown();
    sni_shutdown();
    upower_shutdown();                        /* feeds off the system bus */
    polkit_shutdown();                       /* dismiss + drop the dialog */
    logind_shutdown();                       /* release the sleep lock */
    /* libdbus keeps process-global caches until this; every private
     * connection (notifications, ipc, SNI — all closed and unref'd by
     * now) must be gone first.  It is what silences the last block of
     * LeakSanitizer reports at exit. */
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
    XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
    XSync(dpy, False);
    backend->disconnect();
}

/*
 * main() — connect, init every module in dependency order, run the loop.
 *
 * Init order matters: the config is read first (everything below is
 * themed from it — palette, fonts, radii, blur, icon theme), then the
 * theme and icon search paths (no X tree dependency), the compositor
 * redirect next (before the shell windows that want ARGB glass are
 * created), the WM claim (dies loudly if another WM is running)
 * before the panel maps, launcher and OSD last.  The loop then drains
 * all pending X events, ticks OSD timers, repaints the composited
 * scene at the display rate (the damage-tracked compositor skips
 * frames in which nothing changed), refreshes the
 * panel clock once per second, and sleeps in select() until the next
 * X event or tick, whichever comes first.
 */
int main(void)
{
    setlocale(LC_ALL, "");                    /* for Xmb text conversion */

    signal(SIGINT,  on_signal);               /* graceful exit on Ctrl+C   */
    signal(SIGTERM, on_signal);               /* ... and on kill          */
    signal(SIGHUP,  on_signal);               /* reload config (Sec 9) */

    if (!backend_x11_init()) {    /* opens the display, claims dpy/root/sw/sh,
                                    * the ARGB visual and the backend vtable */
        fprintf(stderr, GALAXY_NAME ": cannot open display %s\n",
                getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");
        return 1;
    }

    config_load();                 /* galaxy.conf from the XDG paths   */
    backend_x11_theme_init();       /* GTK_THEME env + XSETTINGS, from   */
                                    /* the config, after it is loaded    */
    state_apply_workspaces();       /* [workspaces] names / tiling      */
    util_install_error_handler();   /* X errors + SIGCHLD policy */
    theme_init();                   /* Gruvbox palette + fonts (config) */
    icons_init();                   /* icon theme search paths (config)  */
    ewmh_init();                    /* atoms + root properties */
    compositor_init(false);         /* redirect (or fallback)  */
    wm_init();                      /* claim the WM role       */
    panel_init();                   /* top bar + its applets   */
    tray_init();                    /* XEmbed system tray host */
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
    displays_enumerate();             /* RandR outputs + hotplug watch */

    osd_message("Welcome to " GALAXY_NAME,
                "Super+Space launcher · Super+T tiling · Super+Q close");
    XSync(dpy, False);

    unsigned long long last_paint_us = 0;      /* monotonic frame timestamp */
    unsigned long next_second = now_ms() + 1000;   /* next panel clock tick */
    unsigned long next_fps = now_ms() + 250;
    int xfd = backend->fd();                  /* the bus socket for select() */

    while (g_running) {
        /* Drain every already-queued event before doing timed work. */
        while (XPending(dpy) && g_running) {
            XEvent e;
            XNextEvent(dpy, &e);
            if (e.type == MotionNotify) {
                XEvent next;
                while (XPending(dpy)) {
                    XPeekEvent(dpy, &next);
                    if (next.type != MotionNotify ||
                            next.xmotion.window != e.xmotion.window)
                        break;
                    XNextEvent(dpy, &e);
                }
            }
            dispatch(&e);
        }
        notifications_dispatch(nullptr);
        ipc_dispatch(nullptr);
        logind_dispatch(nullptr);          /* system-bus replies + signals */
        polkit_dispatch(nullptr);
        if (g_reload_requested) {    /* SIGHUP: re-read galaxy.conf */
            g_reload_requested = false;
            config_load();
            theme_reapply();
            wallpaper_reapply();
            panel_resize();
            panel_update();
            taskbar_update();
            frame_reconfigure_all();
            osd_message(GALAXY_NAME, "configuration reloaded");
        }
        wm_flush_dead_windows();     /* heal clients that died silently */
        if (!g_running)
            break;                             /* a handler asked us to quit */

        /* Watch the X socket and every async system poll's pipe. */
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(xfd, &fds);
        int maxfd = syspoll_fill_fds(&fds);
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
        if (xfd > maxfd)
            maxfd = xfd;

        unsigned long now = now_ms();
        osd_tick();                            /* expire/fade notifications */
        sni_tick();                            /* SNI calls that timed out */
        sni_menu_tick();                       /* reload a changed tray menu */
        upower_tick();                         /* battery push: re-read out of band */
        notifications_tick();
        taskbar_tick();                        /* intellihide + slide animation */
        panel_tick();                          /* applet glide + popover slide */

        /* Paint only when damage or an animation needs a frame. Damage is
         * submitted immediately after the event queue is drained, while
         * compositor_needs_paint() keeps running animations on the display
         * refresh interval via the select timeout below. */
        unsigned long long frame_now_us = now_us();
        unsigned long long frame_interval = compositor_frame_interval_us();
        if (g_composite && compositor_needs_paint()) {
            compositor_paint((double)frame_now_us / 1000000.0);
            last_paint_us = frame_now_us;
        }

        /* Once per second: refresh the clock/date on the panel. */
        if (now >= next_second) {
            tray_tick();                 /* also collects applet exits */
            displays_enumerate();        /* RandR hotplug watch        */
            session_idle_tick(backend->idle_seconds());
            backend_x11_xsettings_refresh();  /* live GTK theme switch  */
            theme_palette_refresh();           /* [gtk] follow_theme    */
            panel_update();
            next_second = now + 1000;
        }
        if (now >= next_fps) {
            panel_refresh_fps();
            next_fps = now + 250;
        }

        /* Sleep until the next frame, X event or panel second tick.
         * The select() below also wakes on syspoll pipes (maxfd+1). */
        unsigned long long wait_us = 200000ULL;
        if (g_composite && compositor_needs_paint()) {
            unsigned long long elapsed = now_us() - last_paint_us;
            wait_us = elapsed < frame_interval ? frame_interval - elapsed : 1000ULL;
        } else if (taskbar_animating() || popover_is_open()) {
            /* no composite (or nothing else dirty): still wake at the
             * frame rate so the dock slide / popover glide advance
             * smoothly instead of stepping every 200 ms. */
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
        if (!g_composite && wait_us > 16000ULL)
            wait_us = 16000ULL;               /* smooth dock motion without a compositor */
        struct timeval tv;
        tv.tv_sec = (time_t)(wait_us / 1000000ULL);
        tv.tv_usec = (suseconds_t)(wait_us % 1000000ULL);

        if (select(maxfd + 1, &fds, nullptr, nullptr, &tv) < 0 &&
                errno != EINTR)
            perror(GALAXY_NAME ": select");
        if (g_running) {
            syspoll_dispatch(&fds);            /* poll outputs arrived */
            notifications_dispatch(&fds);
            sni_dispatch(&fds);                /* SNI watcher items      */
            sni_gtk_dispatch(&fds);            /* popover helper readiness */
            ipc_dispatch(&fds);                /* galaxyctl remote control */
            logind_dispatch(&fds);             /* system bus became readable */
            polkit_dispatch(&fds);             /* agent replies + cancels */
        }
    }

    shutdown_shell();
    fprintf(stderr, GALAXY_NAME ": goodbye\n");
    return 0;
}
