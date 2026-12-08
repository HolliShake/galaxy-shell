/*
 * main.c — GalaxyShell entry point and the unified event loop.
 *
 * All shell modules share one Xlib connection and one loop: X events are
 * dispatched first to the compositor tracker (which must see every
 * window lifecycle event before the WM mangles the tree) and then to
 * the WM dispatch (which itself routes panel / launcher / OSD events).
 * A select() timeout drives the compositor's animation clock, the
 * panel's second hand and OSD expiry.
 */
#include "galaxy/galaxy.h"
#include <sys/select.h>
#include <locale.h>
#include <errno.h>

/*
 * on_signal() — SIGINT/SIGTERM handler: only lowers g_running.
 * Signal handlers may only touch async-signal-safe state; the real
 * shutdown (restoring clients, unredirecting) happens in the main loop
 * once it notices the flag.
 */
static void on_signal(int sig)
{
    (void)sig;
    g_running = false;
}

/*
 * dispatch() — feed one X event to every interested module, in order.
 *
 * 1. The compositor tracker gets all Create/Map/Unmap/Destroy notifies
 *    of non-client windows first, so its bookkeeping matches the tree
 *    before the WM responds (the WM reparents on MapRequest, which
 *    changes what the tracker would see).
 * 2. The WM dispatch then processes the event for every module
 *    (frames, panel, launcher, OSD included).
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
    tray_dispatch(e);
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
    session_menu_shutdown();
    popover_shutdown();                      /* release grab + strip */
    tray_shutdown();
    osd_shutdown();                          /* destroy bubbles/pill */
    compositor_shutdown();
    wallpaper_shutdown();                    /* free the backdrop */
    icons_shutdown();                        /* free the icon cache */
    theme_shutdown();                        /* close fonts, drop caches */
    XSetInputFocus(dpy, PointerRoot, RevertToPointerRoot, CurrentTime);
    XSync(dpy, False);
    XCloseDisplay(dpy);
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
 * scene at its frame rate (and instantly during drags), refreshes the
 * panel clock once per second, and sleeps in select() until the next
 * X event or tick, whichever comes first.
 */
int main(void)
{
    setlocale(LC_ALL, "");                    /* for Xmb text conversion */

    signal(SIGINT,  on_signal);               /* graceful exit on Ctrl+C   */
    signal(SIGTERM, on_signal);               /* ... and on kill          */
    signal(SIGHUP,  SIG_IGN);                 /* losing a tty must not kill us */

    dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        fprintf(stderr, GALAXY_NAME ": cannot open display %s\n",
                getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");
        return 1;
    }
    nscreen = DefaultScreen(dpy);             /* first screen of the display */
    root = RootWindow(dpy, nscreen);
    sw = DisplayWidth(dpy, nscreen);          /* cached size: hot paths use  */
    sh = DisplayHeight(dpy, nscreen);         /* it every frame              */

    /* 32-bit ARGB visual for glass surfaces when a compositor is up */
    XVisualInfo vinfo;
    if (XMatchVisualInfo(dpy, nscreen, 32, TrueColor, &vinfo)) {
        g_have_argb = true;
        g_argb_visual = vinfo.visual;
        g_argb_cmap = XCreateColormap(dpy, root, vinfo.visual, AllocNone);
    }

    config_load();                 /* galaxy.conf from the XDG paths   */
    state_apply_workspaces();       /* [workspaces] names / tiling      */
    util_install_error_handler();   /* X errors + SIGCHLD policy */
    theme_init();                   /* Gruvbox palette + fonts (config) */
    icons_init();                   /* icon theme search paths (config)  */
    ewmh_init();                    /* atoms + root properties */
    compositor_init(false);         /* redirect (or fallback)  */
    wm_init();                      /* claim the WM role       */
    panel_init();                   /* top bar + its applets   */
    tray_init();                    /* XEmbed system tray host */
    taskbar_init();                 /* bottom dock + buttons   */
    launcher_init();                /* .desktop scan + overlay */
    osd_init();                      /* bubbles, created later  */
    notifications_init();            /* session-bus notification endpoint */

    osd_message("Welcome to " GALAXY_NAME,
                "Super+Space launcher · Super+T tiling · Super+Q close");
    XSync(dpy, False);

    unsigned long long last_paint_us = 0;      /* monotonic frame timestamp */
    unsigned long next_second = now_ms() + 1000;   /* next panel clock tick */
    int xfd = ConnectionNumber(dpy);           /* X socket for select()      */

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
        if (xfd > maxfd)
            maxfd = xfd;

        unsigned long now = now_ms();
        osd_tick();                            /* expire/fade notifications */
        notifications_tick();
        taskbar_tick();                        /* intellihide + slide animation */
        panel_tick();                          /* applet glide + popover slide */

        /* Cap scene paints at the detected display refresh rate. */
        unsigned long long frame_now_us = now_us();
        unsigned long long frame_interval = compositor_frame_interval_us();
        if (g_composite &&
                (!last_paint_us || frame_now_us - last_paint_us >= frame_interval)) {
            compositor_paint((double)frame_now_us / 1000000.0);
            last_paint_us = frame_now_us;
        }

        /* Once per second: refresh the clock/date on the panel. */
        if (now >= next_second) {
            panel_update();
            next_second = now + 1000;
        }

        /* Sleep until the next frame, X event or panel second tick.
         * The select() below also wakes on syspoll pipes (maxfd+1). */
        unsigned long long wait_us = g_composite
            ? frame_interval : 200000ULL;
        if (g_composite) {
            unsigned long long elapsed = now_us() - last_paint_us;
            wait_us = elapsed < frame_interval ? frame_interval - elapsed : 1000ULL;
        }
        if (next_second > now) {
            unsigned long long clock_wait =
                (unsigned long long)(next_second - now) * 1000ULL;
            if (clock_wait < wait_us)
                wait_us = clock_wait;
        }
        if (!g_composite && wait_us > 40000ULL)
            wait_us = 40000ULL;               /* responsive dock edge reveal */
        struct timeval tv;
        tv.tv_sec = (time_t)(wait_us / 1000000ULL);
        tv.tv_usec = (suseconds_t)(wait_us % 1000000ULL);

        if (select(maxfd + 1, &fds, nullptr, nullptr, &tv) < 0 &&
                errno != EINTR)
            perror(GALAXY_NAME ": select");
        if (g_running) {
            syspoll_dispatch(&fds);            /* poll outputs arrived */
            notifications_dispatch(&fds);
        }
    }

    shutdown_shell();
    fprintf(stderr, GALAXY_NAME ": goodbye\n");
    return 0;
}
