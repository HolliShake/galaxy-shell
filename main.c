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
    switch (e->type) {
    case CreateNotify:
        if (e->xcreatewindow.parent == root &&
                !wm_find_client(e->xcreatewindow.window))
            compositor_track_create(e->xcreatewindow.window,
                                     e->xcreatewindow.override_redirect);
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
    default:
        break;
    }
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
    compositor_shutdown();
    icons_shutdown();                        /* free the icon cache */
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
    util_install_error_handler();   /* X errors + SIGCHLD policy */
    theme_init();                   /* Gruvbox palette + fonts (config) */
    icons_init();                   /* icon theme search paths (config)  */
    ewmh_init();                    /* atoms + root properties */
    compositor_init(false);         /* redirect (or fallback)  */
    wm_init();                      /* claim the WM role       */
    panel_init();                   /* top bar + its applets   */
    taskbar_init();                 /* bottom dock + buttons   */
    launcher_init();                /* .desktop scan + overlay */
    osd_init();                      /* bubbles, created later  */

    osd_message("Welcome to " GALAXY_NAME,
                "Super+Space launcher · Super+T tiling · Super+Q close");
    XSync(dpy, False);

    unsigned long last_paint = 0;              /* when the scene was painted */
    unsigned long next_second = now_ms() + 1000;   /* next panel clock tick */
    int xfd = ConnectionNumber(dpy);           /* X socket for select()      */

    while (g_running) {
        /* Drain every already-queued event before doing timed work. */
        while (XPending(dpy) && g_running) {
            XEvent e;
            XNextEvent(dpy, &e);
            dispatch(&e);
        }
        if (!g_running)
            break;                             /* a handler asked us to quit */

        unsigned long now = now_ms();
        osd_tick();                            /* expire/fade notifications */
        taskbar_tick();                        /* intellihide + slide animation */

        /* Repaint the composited scene at the animation rate; drags
         * (frame_dragging) force immediate paints for smooth tracking. */
        if (g_composite &&
                (now - last_paint >= (unsigned long)compositor_frame_ms() ||
                 frame_dragging())) {
            compositor_paint((double)now / 1000.0);
            last_paint = now;
        }

        /* Once per second: refresh the clock/date on the panel. */
        if (now >= next_second) {
            panel_update();
            next_second = now + 1000;
        }

        /* Sleep until the next X event or the next tick.  The wait is
         * one compositor frame (200 ms without a compositor), clamped
         * to the next second tick so the clock never runs late. */
        unsigned long wait = g_composite
            ? (unsigned long)compositor_frame_ms() : 200;
        if (next_second > now && next_second - now < wait)
            wait = next_second - now;
        if (!g_composite && wait > 40)
            wait = 40;                         /* responsive dock edge reveal */
        struct timeval tv;
        tv.tv_sec = (time_t)(wait / 1000);
        tv.tv_usec = (suseconds_t)((wait % 1000) * 1000);

        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(xfd, &fds);
        if (select(xfd + 1, &fds, nullptr, nullptr, &tv) < 0 && errno != EINTR)
            perror(GALAXY_NAME ": select");
    }

    shutdown_shell();
    fprintf(stderr, GALAXY_NAME ": goodbye\n");
    return 0;
}
