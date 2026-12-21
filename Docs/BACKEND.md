# BACKEND.md — the backend contract

How GalaxyShell keeps its UI code backend-neutral while the process itself
is the Wayland compositor. This documents the interfaces from
`Include/galaxy/backend.h` (surfaces, events, the backend vtable), the
wlroots-private seam in `Include/galaxy/wayland_internal.h`, the canvas
from `Include/galaxy/draw.h`, which module may touch what, and how the
event loop connects the two worlds.

## The port in one paragraph

GalaxyShell used to be an X11 client (a WM plus an XComposite
compositor). It is now a **wlroots 0.18 compositor**: it owns the
Wayland display, the seat and the outputs. The UI layer — panel, applets,
launcher, Settings, OSD, dock, taskbar, wallpapers, the whole Cairo/Pango
canvas — is the *same code* that ran under X11; only the backend
(`Backend/backend_x11.c` → `Backend/backend_wayland.c` + `wlr_clients.c`
+ `xwayland.c`), the WM's client handling (`Window/wm.c`,
`Window/frames.c`) and the effects pass (`Compositor/compositor.c`) were
rewritten. The XEmbed tray is kept deliberately: it runs on the shell's
XWayland connection (`Applets/tray.c`, `Backend/xwayland.c`).

## The seam map

| Module | Role | May call wlroots/X11? |
| --- | --- | --- |
| `Backend/backend_wayland.c` | the compositor server: display, outputs, seat, scene graph, grabs, idle, readback | **yes** — it *is* the wlroots code |
| `Backend/wlr_clients.c` | xdg-shell + XWayland toplevels, the tray host surface, client icon readback | **yes** |
| `Backend/xwayland.c` | the XWayland connection, XSETTINGS, theme symlinks for GTK apps | **yes** (the X island) |
| `main.c` | the event-loop seam: pops neutral events from the backend queue, routes them to the UI first and the WM second | yes — it owns the dispatch point |
| `Window/`, `Compositor/`, `Taskbar/` | the WM core, the scene-graph effects and the dock — they manage the very objects the backend abstracts (client trees, scene buffers) | yes (native consumers) |
| `Applets/tray.c` | the legacy XEmbed systray protocol — reparenting foreign X windows *is* the protocol | yes (protocol work on the XWayland display) |
| `Panel/`, `Applets/*` (except tray), `Launcher/`, `Settings/`, `Components/`, `OSD/`, `Common/` | the UI layer | **no** — only `GalaxyEvent`, `GWindow`, the canvas (`gdraw_*`) and the surface / backend APIs (the taskbar additionally uses the client-identity helpers of `wayland_internal.h`) |

`make check-cairo` enforces the drawing half of this policy. The window
half is enforced by review: the UI modules' only window calls are
`backend_surface_*`.

## The three interfaces

### 1. Canvas — `Include/galaxy/draw.h` (Cairo + PangoCairo)

Every pixel the UI layer paints goes through `gdraw_*` (Common/draw.c):
primitives (`gdraw_fill`, `gdraw_round_rect`, `gdraw_gradient`, …),
PangoCairo text (`gdraw_text`, `font_*`), image blits and the
double-buffered per-window canvas with dirty-rectangle clipping.  The
canvas is keyed by `GWindow` and draws into an off-screen ARGB32 image
surface.  Under wlroots that memory is wrapped by a custom
`wlr_buffer` implementation (DRM_FORMAT_ARGB8888, zero-copy), so the
scene graph presents the Cairo pixels directly.

#### The two canvases — and the one rule that keeps them apart

A module paints through **exactly one** of two canvases, and never
mixes them on one window:

* the **gdraw double buffer** (`gdraw_*` + `gdraw_flush(w)`) — panel,
  popovers, taskbar, notifications, calendar, OSD, lock screen,
  session menu.  The off-screen buffer is only shown by the flush,
  which blits it onto the surface with SOURCE semantics.
* the **surface's own scene canvas** — the buffer `win_*` (theme.c),
  `galaxy_cairo_begin/end` (cairo_draw.c), the Components and the
  legacy `draw_text` paint to directly.  Everything drawn there goes
  out with `galaxy_surface_flush(w, …)` — either inside
  `galaxy_cairo_end`, or explicitly at the end of a paint function
  (launcher, frames, settings do this).

Mixing the two on one window loses pixels: the flush of the off-screen
buffer *replaces* the surface canvas, so anything painted direct is
overwritten — and direct draws after the last flush never reach the
scene.  (The launcher's missing app-name text was exactly this: shapes
on the surface canvas, text stranded in the never-flushed gdraw
buffer. `draw_text` therefore targets the surface canvas directly —
`gdraw_text_surface` — and the gdraw-family modules call `gdraw_text`
themselves.)

### 2. Surfaces — `backend_surface_*`

Shell-owned windows are born through one call:

```c
GalaxySurfaceDesc desc = surface_desc(x, y, w, h, GEM_EXPOSE | GEM_PRESS,
                                      /*glass=*/true, /*unmanaged=*/true);
GWindow win = backend_surface_create(&desc);
```

* `glass` — the surface is an ARGB scene tree with real alpha (the
  Wayland answer is always "yes"; the X11 visual-fallback branch is
  gone).
* `unmanaged` — a shell tree above the client layer (on X11 this was
  override-redirect).
* `GEM_*` — the event mask, translated by the backend into scene node
  tags.

Lifecycle: `backend_surface_configure/move` (geometry),
`backend_surface_map/unmap`, `backend_surface_raise`,
`backend_surface_destroy`, and `backend_surface_input_region` for the
scrim / wallpaper pattern (an empty region is click-through; it maps to
`wlr_scene_node_set_location` + a `pixman` input region on the node).

Scene layering, back to front: wallpaper tree, client tree, shell tree.
Input hit-testing walks the scene node to its tagged owner
(`GALAXY_NODE_SHELL`, `GALAXY_NODE_CLIENT_CONTENT`,
`GALAXY_NODE_CLIENT_DECO`), so panel/dock/popovers, client surfaces and
their frames resolve in one pass.

### 3. Events — `GalaxyEvent`

wlroots is callback-driven; main.c is queue-driven. Every wlroots
signal handler pushes a neutral `GalaxyEvent` onto a growable ring
(`eq_push`) and main.c's established order is preserved — UI first,
WM second:

```c
GalaxyEvent gev;
while (backend->next(&gev) && shell_dispatch(&gev))
    ;                                 /* the UI layer consumed it */
wm_dispatch();                        /* WM core (native consumer) */
```

Event types: pointer press/release/motion/enter/leave
(`GalaxyPointerEvent`: surface-local + root coordinates, button,
GMOD_* modifiers), key press/release (`GalaxyKeyEvent`: shift-aware
keysym **and** the produced unicode, so text fields own no keymap
code), expose (dirty rect), window map/unmap/destroy/configure, focus,
and output changes.

Keysyms are XKB keysym values — the same standard xkbcommon produces;
printable ASCII maps to its own code point.  The `GMOD_*` modifier bits
deliberately match X11's masks, so the config format's key names are
unchanged.

`shell_dispatch()` (in `main.c`) routes the neutral events to the UI:
panel clicks/motion/hover, the popovers, the session menu, the
launcher overlay (keys *and* clicks), the Settings dialog, the dock
and the OSD bubbles.  It returns whether the event was consumed; the
WM only sees what the UI did not want (frames, clients, root
gestures, Super chords).

## The backend vtable

```c
extern GalaxyBackend *backend;    /* set by backend_wayland_init() */
```

| Group | Members | wlroots implementation |
| --- | --- | --- |
| lifecycle | `connect`, `disconnect`, `fd` | `wlr_backend_autocreate` + the Wayland event loop's fd |
| events | `pending`, `next`, `translate` | the `GalaxyEvent` ring filled by the wlroots signal handlers |
| outputs | `outputs` | `wlr_output_layout` + the scene's outputs (wlr-output-management v1 published) |
| grabs | `grab_key`, `ungrab_key`, `grab_keyboard`, `ungrab_keyboard`, `grab_pointer`, `ungrab_pointer`, `grab_button` | passive grabs: every key binding is grabbed for all 8 Caps/Num/ScrollLock combinations (wlroots delivers all keys through the keyboard group; the ring routes them); `grab_pointer` routes events to a popup surface (the dismissal pattern); `grab_button` is the Super+drag gesture |
| window list / workspaces | `window_count`, `focused_window`, `workspace_count`, `workspace_current`, `switch_workspace` | delegate to `Window/` (the WM owns the truth) |
| idle / lock | `idle_seconds`, `lock_screen` | input timestamps from the seat; the lock surface is the shell's own |

## The wlroots-private seam — `Include/galaxy/wayland_internal.h`

Everything the WM/frames/compositor/taskbar need that has no neutral
shape lives here instead of `backend.h`:

* **Node tagging** (`galaxy_node_tag`) and the hit-test kinds.
* **Shell surfaces** (`GalaxySurface`), the canvas flush
  (`galaxy_surface_blit`) and the custom `wlr_buffer` wrapper.
* **Client records** (`GalaxyClientGal`): xdg toplevel / XWayland
  surface, the decoration tree and the content tree
  (`galaxy_client_attach_content`, `galaxy_client_configure`).
* **Client protocol** helpers: title/app_id/class, size hints,
  transient-for, urgency, dock type, per-client icon readback
  (`galaxy_client_icon`, the `_NET_WM_ICON` walker on XWayland),
  minimize/maximize/fullscreen/kill.
* **Seat focus**: `galaxy_seat_focus_client` / `galaxy_seat_focus_clear`.
* **Readback**: `galaxy_scene_readback[_ex]` (CPU composite snapshot —
  previews, genie source pixels, frosted blur) and
  `galaxy_screenshot_to_png`.
* **The XWayland tray host**: `galaxy_xwayland_place_tray` and the
  host surface glue in `wlr_clients.c`.

## Frames and clients

A framed client is one scene tree per window (`GalaxyClientGal.tree`):
the frame decoration is a GalaxySurface canvas created *inside* the
client tree (`galaxy_surface_create_in`) — so it participates in the
window's stacking for free — and the client's own surface tree is
attached at the content offset (`galaxy_client_attach_content`).
Rounded input regions use `backend_surface_input_region`; the frame
canvas and the client content both paint through the scene graph's
alpha path, so GTK-CSD transparency and the forced Material frame
coexist exactly as on X11.

## Effects (Compositor/compositor.c)

The XComposite pixel pipelines were re-expressed on the scene graph:

* **Ghost fade-out** (closing windows): a readback of the window's
  last rect stays in its stacking slot and fades/scales out
  (`galaxy_scene_readback` → a scene buffer).
* **Genie minimize/restore**: the client's buffer nodes are scaled
  band-by-band toward the dock button
  (`wlr_scene_buffer_set_dest_size`).
* **Layout transitions**: the tree's nodes animate between the old
  and the new tiling geometry.
* **Frosted blur**: a CPU box-blur chain over the readback of the
  region *under* the surface (excluding the surface itself), blitted
  under the glass. GPU shader blur is future work.

## What the neutral modules may not do

* no `wl_display` / `wl_compositor` / DRM calls — use `backend_surface_*`
* no raw `wlr_seat_*` grabs — use the vtable grabs (the launcher's
  keyboard grab, the popovers' pointer grab)
* no `wlr_pointer` / `wlr_keyboard` event structs in parameters — the
  handlers take `GalaxyPointerEvent` / `GalaxyKeyEvent`
* no keymap calls — the backend resolves keysym + unicode during
  translation
* no Xft / Xrender drawing — the Cairo canvas (enforced by
  `make check-cairo`)

The one documented exception is `Applets/tray.c`: the XEmbed systray
protocol is made of `XReparentWindow` and foreign-window management,
so it stays native on the shell's XWayland connection (SNI —
`Applets/sni.c` — is the neutral path and carries over unchanged).
