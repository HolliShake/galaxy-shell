# PORTING-NOTES.md — X11 → Wayland/wlroots conversion notes

What was rebuilt when GalaxyShell moved from an X11 client (WM +
XComposite compositor) to a pure Wayland/wlroots 0.18 compositor.
Design, visuals, key bindings, config format and the whole UI layer are
unchanged. For the architecture contract see
[`Docs/BACKEND.md`](BACKEND.md); build requirements are in the
[README](../README.md).

## New files

| File | Purpose |
| --- | --- |
| `Backend/backend_wayland.c` | The compositor server: display, outputs (wlr-output-management), seat + keyboard group, pointer cursor, passive grabs, idle, the neutral event ring, shell surfaces (Cairo canvas → custom `wlr_buffer`, zero-copy), scene readback (previews / screenshots), the backend vtable |
| `Backend/wlr_clients.c` | xdg-shell + XWayland toplevels → `GalaxyClientGal` records; per-client protocol helpers (title/app_id/class, hints, urgency, dock type, `_NET_WM_ICON` readback); the XWayland tray host surface |
| `Backend/xwayland.c` | The XWayland connection, XSETTINGS publication (GTK theme / icon theme / cursors), theme symlinks for the user's config — everything the X island needs |
| `Include/galaxy/wayland_internal.h` | The wlroots-private seam: node tagging + hit-test kinds, surface glue, client records, seat focus, readback, tray-host placement |
| `Tests/smoke-inner.sh` | The headless smoke harness body (runs inside `dbus-run-session`) |

## Rewritten files

| File | What changed |
| --- | --- |
| `main.c` | event loop on the wlroots event loop fd; IPC idle/quit integration; boot order (backend → WM → shell surfaces) |
| `Window/wm.c` | clients come from `wm_manage_toplevel(kind, surface)` instead of X map events; geometry via `galaxy_client_configure`; Alt-Tab/state unchanged |
| `Window/frames.c` | a frame is a GalaxySurface canvas created *inside* the client's scene tree; input regions round the corners; hover/press/drag logic unchanged |
| `Compositor/compositor.c` | effects on the scene graph: ghost fade-out (readback), genie (`wlr_scene_buffer_set_dest_size` bands), layout transitions, CPU frosted blur (`galaxy_scene_readback_ex` excluding the glass itself) |
| `Compositor/wallpaper.c`, `Common/cairo_draw.c` | draw into the Cairo ARGB32 canvas instead of pixmaps/Xrender |
| `Applets/kbd.c` | XKB group names through the keyboard group (`galaxy_kbd_group_name` / `galaxy_kbd_lock_group`) |
| `Tools/galaxy-settings.c` | root ClientMessage → `org.galaxyshell.Control` D-Bus method |
| `Tools/galaxyctl.c` | + `screenshot FILE` subcommand (the `Screenshot` IPC method) |
| `Tests/smoke.sh` | Xvfb harness → headless wlroots + IPC-driven assertions |
| `Tools/galaxy-session` | Wayland session (`XDG_SESSION_TYPE=wayland`, `GDK_BACKEND=wayland`); install now targets `wayland-sessions` |

## Deleted files

| File | Why |
| --- | --- |
| `Backend/backend_x11.c` | replaced by the wlroots backend |
| `Window/ewmh.c` | EWMH root-message state; xdg-shell carries the equivalent contract; XWayland clients keep ICCCM through wlroots |
| `Tools/xshot.c` | root-window PPM dump; the `Screenshot` IPC + `galaxyctl screenshot` replace it |

## Touched everywhere (mechanical)

`galaxy.h` (GFont is opaque; `Client.gal` is `GalaxyClientGal *`;
XRenderColor stays as the palette type), `backend.h`, `draw.c`
(`galaxy_surface_blit`), `theme.c`, `taskbar.c` (identity/icon through
the backend), `launcher.c`, `settings.c`, `osd.c`, `lock.c`,
`session_menu.c`, `calendar.c`, `notify.c`, `combobox.c`, `rules.c`
(app_id/WM_CLASS), `tiling.c` (`wm_workarea`), `Makefile` (wlroots-0.18
+ `GALAXY_PROTO` protocol headers, install paths).

## Known limitations (v1)

- No layer-shell adoption of external bars/docks (xdg-shell + XWayland
  clients only, by design for this first release).
- Frosted blur is CPU (box-blur over the scene readback); GPU shader
  blur is future work.
- Screenshots use the internal IPC readback; no standalone
  wlr-screencopy client tool.
- DPMS blanking (wlr-output-power-management) not wired.
- `galaxy-screenshot` is still an X11 dialog — it runs through XWayland
  (the capture itself happens in the compositor).
- The other `Tests/*` X11 driver programs (galaxy-test, fdconf, dri3,
  stabilize, stress) are kept for reference but not part of the
  headless smoke run.

## Verified

- Full clean build: zero warnings, zero errors (gcc 14, wlroots 0.18.2,
  Debian 13 packages).
- `make test` (headless smoke): compositor boots, IPC answers,
  workspace/DND/launcher round-trips, screenshot PNG asserted painted
  (panel band + dock + wallpaper palettes present), graceful SIGTERM
  shutdown.
