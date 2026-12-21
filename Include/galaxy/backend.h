/*
 * backend.h — the backend-neutral shell contract (Include/galaxy/).
 *
 * Section 2 of Settings/TODO.md: everything the shell draws or reacts
 * to goes through three interfaces so the X11 code sits behind one
 * seam and a Wayland backend can slot in later without touching the
 * UI modules:
 *
 *   GalaxyEvent    the neutral event type (pointer, key, window life
 *                  cycle, output changes) — produced by translating
 *                  the backend's native events in dispatch() in main.c
 *   Canvas         the drawing interface — Common/draw.c (gdraw_*),
 *                  implemented on Cairo + PangoCairo (Include/galaxy/draw.h,
 *                  section 0).  Panel/, Applets/, Launcher/, Settings/,
 *                  Components/ and OSD/ draw through it exclusively.
 *   GalaxySurface  window lifecycle for shell-owned surfaces (create,
 *                  resize, map, raise, input region) — the Backend
 *                  implementations
 *   GalaxyBackend  the per-backend vtable: connection, event
 *                  translation, outputs, input grabs, window list,
 *                  workspaces, idle and lock
 *
 * Which side is which:
 *   backend-neutral (no X11 types):  Panel/, Applets/, Launcher/,
 *                       Settings/, Components/, OSD/, Common/
 *   backend code (Xlib allowed):     Backend/backend_x11.c,
 *                       Window/ (WM), Compositor/, Taskbar/, main.c
 *                       (the conversion seam: it owns the XEvent ⇄
 *                       GalaxyEvent translation via the backend)
 *
 * See Docs/BACKEND.md for the full contract, the migration policy and
 * the Wayland plan.
 */
#ifndef GALAXY_BACKEND_H
#define GALAXY_BACKEND_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
/* Time: the X server's unsigned-long event timestamp (from X11);
 * declared here so the timestamp helpers below need no Xlib pull-in. */
typedef unsigned long GalaxyTime;

/* ------------------------------------------------------------------ */
/* Handles                                                             */
/* ------------------------------------------------------------------ */

/*
 * GWindow — an opaque shell-surface or client window handle.  On the
 * X11 backend it is the XID (unsigned long); a Wayland backend would
 * store its own surface id.  UI code treats it as opaque and passes it
 * to the canvas / surface / region interfaces.
 */
typedef unsigned long GWindow;

/* A rectangle in screen or surface coordinates. */
typedef struct {
    int x, y, width, height;
} GalaxyRect;

/* ------------------------------------------------------------------ */
/* Events                                                              */
/* ------------------------------------------------------------------ */

/* Modifier bit flags.  The values match X11's masks (documented, not
 * accidental: XKB modifiers are the de-facto standard, and a Wayland
 * backend maps its modifier groups onto the same bits). */
#define GMOD_SHIFT    (1u << 0)
#define GMOD_LOCK     (1u << 1)   /* caps/num/scroll lock */
#define GMOD_CONTROL  (1u << 2)
#define GMOD_ALT      (1u << 3)
#define GMOD_SUPER    (1u << 6)

/* Pointer buttons.  4/5 are the vertical wheel ticks. */
#define GBUTTON_LEFT     1u
#define GBUTTON_MIDDLE   2u
#define GBUTTON_RIGHT    3u
#define GBUTTON_WHEEL_UP 4u
#define GBUTTON_WHEEL_DN 5u

/*
 * Keysyms are XKB keysym values (the industry standard — xkbcommon,
 * Xlib and every toolkit use the same table; printable ASCII maps to
 * its own codepoint, so 'q' is the keysym for Q).  Only the non-ASCII
 * keys the shell consumes get names here; modules may use any keysym
 * value from <X11/keysymdef.h> semantics without including Xlib.
 */
#define GALAXY_KEY_BackSpace 0xff08
#define GALAXY_KEY_Tab       0xff09
#define GALAXY_KEY_Return    0xff0d
#define GALAXY_KEY_Escape    0xff1b
#define GALAXY_KEY_Home      0xff50
#define GALAXY_KEY_Left      0xff51
#define GALAXY_KEY_Up        0xff52
#define GALAXY_KEY_Right     0xff53
#define GALAXY_KEY_Down      0xff54
#define GALAXY_KEY_End       0xff57

/* A pointer event (press, release, motion, enter, leave). */
typedef struct {
    GWindow  window;          /* the surface the event targeted       */
    int      x, y;            /* surface-local coordinates           */
    int      root_x, root_y;  /* screen coordinates                  */
    unsigned button;          /* GBUTTON_* (0 for motion)            */
    unsigned modifiers;       /* GMOD_*                              */
} GalaxyPointerEvent;

/* A key event: keysym (shift-aware, like XLookupKeysym(e,1) when
 * Shift is held) plus the produced unicode character (like
 * XLookupString) so text consumers never touch a native keymap. */
typedef struct {
    GWindow  window;
    uint32_t keysym;
    uint32_t unicode;         /* the typed character, 0 if none      */
    unsigned modifiers;       /* GMOD_*                              */
} GalaxyKeyEvent;

/* One output (monitor) of the backend. */
typedef struct {
    int  x, y, width, height; /* geometry in the global screen space */
    char name[32];            /* vendor name ("HDMI-1", "eDP-1", …)  */
    bool primary;             /* the primary output                  */
} GalaxyOutput;

typedef enum {
    GEV_NONE = 0,
    /* pointer */
    GEV_POINTER_PRESS,
    GEV_POINTER_RELEASE,
    GEV_POINTER_MOTION,
    GEV_POINTER_ENTER,
    GEV_POINTER_LEAVE,
    /* keyboard */
    GEV_KEY_PRESS,
    GEV_KEY_RELEASE,
    /* painting */
    GEV_EXPOSE,               /* u.expose: the damaged rect          */
    /* window lifecycle (u.window) */
    GEV_WINDOW_MAP,
    GEV_WINDOW_UNMAP,
    GEV_WINDOW_DESTROY,
    GEV_WINDOW_CONFIGURE,     /* u.configure: new geometry           */
    /* focus (u.focus) */
    GEV_FOCUS_IN,
    GEV_FOCUS_OUT,
    /* outputs changed: re-enumerate via backend->outputs() */
    GEV_OUTPUT_CHANGE,
} GalaxyEventType;

typedef struct {
    GalaxyEventType type;
    GWindow window;            /* the primary target surface          */
    union {
        GalaxyPointerEvent pointer;
        GalaxyKeyEvent     key;
        GalaxyRect         expose;    /* dirty rectangle              */
        GalaxyRect         configure; /* new window geometry          */
        GWindow            window;    /* map/unmap/destroy target      */
        GWindow            focus;    /* focus target                  */
    } u;
} GalaxyEvent;

/* ------------------------------------------------------------------ */
/* Surfaces                                                            */
/* ------------------------------------------------------------------ */

/* Which events a surface wants (GEM_*). */
#define GEM_EXPOSE      (1u << 0)
#define GEM_PRESS       (1u << 1)
#define GEM_RELEASE     (1u << 2)
#define GEM_MOTION      (1u << 3)
#define GEM_LEAVE       (1u << 4)
#define GEM_ENTER       (1u << 5)
#define GEM_KEY_PRESS   (1u << 6)
#define GEM_KEY_RELEASE (1u << 7)

/*
 * GalaxySurfaceDesc — how a shell-owned surface is born.  Every bar,
 * popover, overlay, bubble and dialog asks for the same thing: an
 * override-redirect ("unmanaged", no WM decoration), optionally
 * translucent ("glass" — the ARGB visual when the compositor allows
 * it) window at a screen rectangle that receives the listed events.
 */
typedef struct {
    int      x, y, width, height;
    unsigned events;           /* GEM_*                               */
    bool     glass;            /* want the ARGB visual for alpha      */
    bool     unmanaged;        /* override_redirect                   */
} GalaxySurfaceDesc;

/*
 * The surface interface.  backend_surface_create() is the single path
 * the UI modules use to make windows; the resize/map/raise/destroy
 * ops exist so a Wayland backend can translate each into its own
 * protocol (wl_surface commit / layer-surface) underneath them.
 */
GWindow backend_surface_create(const GalaxySurfaceDesc *desc);
void    backend_surface_configure(GWindow w, int x, int y, int wd, int ht);
void    backend_surface_move(GWindow w, int x, int y);
void    backend_surface_map(GWindow w);
void    backend_surface_unmap(GWindow w);
void    backend_surface_raise(GWindow w);
void    backend_surface_destroy(GWindow w);
/* Restrict where a surface receives input: pass nullptr/0 to make it
 * click-through (the wallpaper / scrim pattern). */
void    backend_surface_input_region(GWindow w, const GalaxyRect *rects,
                                     int count);
/* The surface's current geometry (the canvas layer's X11 query
 * replacement).  False when the handle is unknown. */
bool    galaxy_surface_size(GWindow w, int *width, int *height);

/* ------------------------------------------------------------------ */
/* The backend vtable                                                  */
/* ------------------------------------------------------------------ */

/*
 * GalaxyBackend — one struct of function pointers per backend.
 * backend_x11.c fills it and main.c drives the loop through it, so
 * swapping in backend_wayland.c is a link-time change.  Every member
 * has the same contract on every backend; nullptr means "not
 * supported here" and callers must handle that gracefully.
 */
typedef struct GalaxyBackend {
    const char *name;                     /* "x11", "wayland", …      */

    /* lifecycle ------------------------------------------------------ */
    bool   (*connect)(void);              /* open the display server  */
    void   (*disconnect)(void);
    int    (*fd)(void);                   /* for the select() loop    */

    /* event translation --------------------------------------------- */
    /* pending()/next() wrap the native queue; translate() converts
     * one native event into the neutral GalaxyEvent (the raw native
     * event stays available for the WM core).  Returns false when the
     * event has no neutral meaning. */
    bool   (*pending)(void);
    bool   (*next)(void *native_event);   /* pop one native event     */
    bool   (*translate)(const void *native_event, GalaxyEvent *out);

    /* outputs --------------------------------------------------------- */
    int    (*outputs)(GalaxyOutput *out, int cap);  /* count if !out   */

    /* input grabs ------------------------------------------------------ */
    /* Grab a key on all surfaces, tolerant of lock modifiers (the
     * X11 backend grabs each of the 8 lock combinations).  mods are
     * GMOD_*; keysym is a GALAXY_KEY_* value. */
    bool   (*grab_key)(unsigned mods, uint32_t keysym);
    void   (*ungrab_key)(unsigned mods, uint32_t keysym);
    bool   (*grab_keyboard)(void);
    void   (*ungrab_keyboard)(void);
    /* Modal pointer grab routed to <window> (0 = the root): all
     * press/release/motion events name that window until released —
     * the popover / dropdown dismissal pattern.  events are GEM_*. */
    bool   (*grab_pointer)(GWindow window, unsigned events);
    void   (*ungrab_pointer)(void);
    /* Super+drag: a button grab on all surfaces (the WM's
     * move-any-window gesture). */
    bool   (*grab_button)(unsigned button, unsigned mods);

    /* window list & workspaces (delegate to Window/ on X11) ---------- */
    int    (*window_count)(void);
    GWindow (*focused_window)(void);
    int    (*workspace_count)(void);
    int    (*workspace_current)(void);
    bool   (*switch_workspace)(int index);

    /* idle & lock (section 4) ----------------------------------------- */
    unsigned (*idle_seconds)(void);       /* user idle time           */
    bool   (*lock_screen)(void);          /* false: no lock yet       */
} GalaxyBackend;

/* The active backend, set by backend_wayland_init()
 * (Backend/backend_wayland.c) — the only global the UI modules see.
 * Never null after main(). */
extern GalaxyBackend *backend;

/* ------------------------------------------------------------------ */
/* Wayland backend lifecycle (Backend/backend_wayland.c)              */
/* ------------------------------------------------------------------ */

/* Boot the wlroots server (backend, renderer, scene, seat, xdg-shell,
 * XWayland), claim the WAYLAND_DISPLAY socket and install the vtable.
 * Returns false when no display can be started. */
bool backend_wayland_init(void);

/* Theme plumbing that needs the CONFIG: the session environment
 * (GTK_THEME, XDG_DATA_DIRS, the ~/.config gtk symlinks) and the
 * XSETTINGS manager claim on the XWayland display (Net/ThemeName &
 * friends from [gtk]/[icons]).  main() calls this once, right AFTER
 * config_load().  A no-op while XWayland is down. */
void backend_wayland_theme_init(void);

/* Live theme switch: re-publish XSETTINGS (fresh serial) when the
 * config generation moved; no-op when nothing changed, when XWayland
 * is down, or when another manager owns the selection.  Called once
 * per second from the loop. */
void backend_wayland_xsettings_refresh(void);

/* Dispatch the wlroots event sources once (the main loop calls this
 * on loop readability and once per iteration). */
void backend_wayland_dispatch(int timeout_ms);

/* Convenience initializer of a GalaxySurfaceDesc (all-flags form). */
static inline GalaxySurfaceDesc surface_desc(int x, int y, int wd, int ht,
                                             unsigned events, bool glass,
                                             bool unmanaged)
{
    return (GalaxySurfaceDesc){
        .x = x, .y = y, .width = wd, .height = ht,
        .events = events, .glass = glass, .unmanaged = unmanaged,
    };
}

#endif /* GALAXY_BACKEND_H */
