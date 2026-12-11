# BACKEND.md — the backend contract

How GalaxyShell keeps its UI code backend-neutral so an X11 shell can
grow a Wayland backend without rewriting the panel, applets, launcher,
Settings, OSD or the drawing layer.  This documents the interfaces from
`Include/galaxy/backend.h` (surfaces, events, the backend vtable) and
the canvas from `Include/galaxy/draw.h`, which module may touch what,
and how the event loop connects the two worlds.

## The seam map

| Module | Role | May call X11? |
| --- | --- | --- |
| `Backend/backend_x11.c` | the X11 backend: connection, event translation, surfaces, grabs, outputs, idle | **yes** — it *is* the X11 code |
| `main.c` | the event-loop seam: pops native events, translates them through the backend, routes the neutral `GalaxyEvent` to the UI first and the WM second | yes — it owns the translation point |
| `Window/`, `Compositor/`, `Taskbar/` | the WM core, the compositor and the dock — they manage the very objects the backend abstracts (client windows, buffers, XEmbed-aware dock icons) | yes (native consumers; they receive the raw `XEvent`) |
| `Applets/tray.c` | the legacy XEmbed systray protocol — reparenting foreign X windows *is* the protocol | yes (protocol work; its own host-window lifecycle is exempt for the same reason) |
| `Panel/`, `Applets/*` (except tray), `Launcher/`, `Settings/`, `Components/`, `OSD/`, `Common/` | the UI layer | **no** — only `GalaxyEvent`, `GWindow`, the canvas (`gdraw_*`) and the surface / backend APIs |

`make check-cairo` already enforces the drawing half of this policy
(no Xft/Xrender in panel-surface code).  The window half is enforced by
review: the UI modules' only window calls are
`backend_surface_*`.

## The three interfaces

### 1. Canvas — `Include/galaxy/draw.h` (Cairo + PangoCairo)

Every pixel the UI layer paints goes through `gdraw_*` (Common/draw.c):
primitives (`gdraw_fill`, `gdraw_round_rect`, `gdraw_gradient`, …),
PangoCairo text (`gdraw_text`, `gfont_*`), image blits and the
double-buffered per-window canvas with dirty-rectangle clipping.  The
canvas is keyed by `GWindow` and draws into an off-screen ARGB32 image
surface, so on X11 it is blitted onto the window through a Cairo Xlib
surface — and on a future Wayland backend it can target a `wl_shm`
buffer with no UI-code change (section 10).

### 2. Surfaces — `backend_surface_*`

Shell-owned windows are born through one call:

```c
GalaxySurfaceDesc desc = surface_desc(x, y, w, h, GEM_EXPOSE | GEM_PRESS,
                                      /*glass=*/true, /*unmanaged=*/true);
GWindow win = backend_surface_create(&desc);
```

* `glass` — the ARGB visual when a compositor runs, the screen visual
  otherwise (translucency flattened), the same policy the modules'
  inline code had.
* `unmanaged` — override-redirect on X11; a layer surface on Wayland.
* `GEM_*` — the event mask, translated by the backend.

Lifecycle: `backend_surface_configure/move` (geometry),
`backend_surface_map/unmap`, `backend_surface_raise`,
`backend_surface_destroy`, and `backend_surface_input_region` for the
scrim / wallpaper pattern (an empty region is click-through).

### 3. Events — `GalaxyEvent`

`main.c`'s `dispatch()` translates every native event through
`backend->translate()`:

```c
GalaxyEvent gev;
if (backend->translate(&xevent, &gev) && shell_dispatch(&gev, &xevent))
    return;                          /* the UI layer consumed it */
wm_dispatch(&xevent);                /* WM core (native consumer) */
```

Event types: pointer press/release/motion/enter/leave
(`GalaxyPointerEvent`: surface-local + root coordinates, button,
GMOD_* modifiers), key press/release (`GalaxyKeyEvent`: shift-aware
keysym **and** the produced unicode, so text fields own no keymap
code), expose (dirty rect), window map/unmap/destroy/configure, focus,
and output changes.

Keysyms are XKB keysym values — the industry standard shared by Xlib
and xkbcommon; printable ASCII maps to its own code point.  The
`GMOD_*` modifier bits deliberately match X11's masks.

`shell_dispatch()` (in `main.c`) routes the neutral events to the UI:
panel clicks/motion/hover, the popovers, the session menu, the
launcher overlay (keys *and* clicks), the Settings dialog, the dock
and the OSD bubbles.  It returns whether the event was consumed; the
WM only sees what the UI did not want (frames, clients, root
gestures, Super chords).

## The backend vtable

```c
extern GalaxyBackend *backend;    /* set by backend_x11_init() */
```

| Group | Members | X11 implementation |
| --- | --- | --- |
| lifecycle | `connect`, `disconnect`, `fd` | `XOpenDisplay`, the shared `dpy`/`root`/`sw`/`sh` globals, the ARGB visual, `ConnectionNumber` |
| events | `pending`, `next`, `translate` | the X event queue → `GalaxyEvent` |
| outputs | `outputs` | `XRRGetMonitors` (RandR ≥ 1.5) |
| grabs | `grab_key`, `ungrab_key`, `grab_keyboard`, `ungrab_keyboard`, `grab_pointer`, `ungrab_pointer`, `grab_button` | lock-tolerant grabs: every key binding is grabbed for all 8 Caps/Num/ScrollLock combinations; `grab_pointer` routes events to a popup window (the dismissal pattern); `grab_button` is the Super+drag gesture |
| window list / workspaces | `window_count`, `focused_window`, `workspace_count`, `workspace_current`, `switch_workspace` | delegate to `Window/` (the WM owns the truth) |
| idle / lock | `idle_seconds`, `lock_screen` | XScreenSaver extension, dlopened at runtime like the compositor's Xcomposite; `lock_screen` is still `nullptr` (section 4) |

Adding a backend means writing one `backend_wayland.c` with this
vtable, a `GalaxyEvent` producer and a canvas target — not touching
any UI module.  The WM and the compositor stay per-backend by design
(on Wayland they merge with the compositor, see section 10 of
`Settings/TODO.md`).

## What the neutral modules may not do

* no `XCreateWindow` / map / raise / destroy — use `backend_surface_*`
* no `XGrab*` — use the vtable grabs (the launcher's keyboard grab,
  the popovers' pointer grab)
* no `XButtonEvent` / `XKeyEvent` / `XMotionEvent` parameters — the
  handlers take `GalaxyPointerEvent` / `GalaxyKeyEvent`
* no keymap calls (`XLookupString`, `XKeysymToKeycode`) — the backend
  resolves keysym + unicode during translation
* no Xft / Xrender drawing — the Cairo canvas (enforced by
  `make check-cairo`)

The one documented exception is `Applets/tray.c`: the XEmbed systray
protocol is made of `XReparentWindow` and foreign-window management,
so it stays native until Wayland drops XEmbed entirely (SNI —
`Applets/sni.c` — is the neutral replacement and carries over
unchanged).
