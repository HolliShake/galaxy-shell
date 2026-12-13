# GalaxyShell — Implementation Roadmap

What still needs to be built. GalaxyShell is an X11 shell in C23 using
Xlib/Xrender/Xft plus Cairo/PangoCairo, libdbus, D-Bus notifications and a
runtime-loaded Xcomposite compositor.
Items are ordered by priority. Check items off here and move them into `MEMORY.md` once `make test` and `make asan` pass.

Legend: **P0** = do first, **P1** = next, **P2** = later, **P3** = nice to have.

> **Rendering policy (mandatory):** all drawing in panel surfaces goes through **Cairo** (with PangoCairo for text). No new code may call Xrender or Xft directly from `Panel/`, `Applets/`, or the panel popovers. See section 0.

---

## 0. Cairo as the mandatory drawing layer for panels (P0)

Panel, applet, popover and shell-control painting now uses the shared
Cairo/Pango canvas. Keep this boundary intact for future backends.

**Boundary: what stays X11 and what becomes Cairo**

- Stays Xlib, unchanged: panel window creation (`XCreateWindow`, `override_redirect`, ARGB visual), map/raise/move/resize, event handling in the `select()` loop (`ButtonPress`, `MotionNotify`, `Expose`, `ConfigureNotify`), pointer grabs for the popover, EWMH, and XComposite blur/shadows.
- Becomes Cairo: only the pixel painting inside the panel window (backgrounds, chips, pills, icons, glass gradients) and text via PangoCairo.
- Connection: `cairo_xlib_surface_create(dpy, g_panel_win, visual, w, h)` draws onto the existing X11 window; call `cairo_xlib_surface_set_size()` on resize.
- The panel remains a pure X11 window. Cairo targeting `wl_shm` buffers is only a future option for the Wayland backend (section 10).

**Scope (mandatory)**

- `Panel/panel.c` (bar background, glass surface, applet layout painting)
- `Panel/popover.c` (overflow popover)
- `Panel/session_menu.c` (session dropdown and confirmation)
- Every applet in `Applets/` (logo, pills, title, sysmon, audio, battery, tray, clock, session)
- `Icons/internal/*.icon.c` (vector icon renderers become Cairo path code)

**Scope (follow-up, same Cairo canvas)**

- `Taskbar/` (dock), `OSD/`, `Launcher/`, `Settings/`, `Components/`

**Tasks**

- [x] Add Cairo to the build and document the dependency
- [x] Create `Common/draw.c` and `Include/galaxy/draw.h` as the shared canvas
- [x] Double-buffer shell surfaces and blit completed frames once
- [x] Use a 32-bit ARGB visual for glass shell surfaces
- [x] Resize canvas buffers when panel/surface dimensions change
- [x] Use PangoCairo for panel text measurement/drawing, including ellipsis
- [x] Measure applet widths through the Pango-based canvas
- [x] Bridge the fixed Gruvbox-dark palette into `GalaxyColor`/Cairo
- [x] Share rounded rectangle and chip drawing through the canvas helpers
- [x] Glass surface: draw the background with Cairo gradients and alpha; keep compositor blur as the optional backdrop effect (the panel background is now a vertical alpha gradient, near-opaque without blur so the bar stays readable; flattened opaque on the no-compositor path — asserted by the smoke suite's `panel glass` / `fallback glass` checks)
- [x] Port `Icons/internal/*.icon.c` to reusable Cairo path renderers
- [x] Icons from the theme (PNG/XPM/SVG): convert to `cairo_surface_t` (`cairo_image_surface_create_for_data`) and paint with `cairo_set_source_surface`
- [x] Repaint panel glides/popover slides through the cached Cairo canvas
- [x] Register and route per-applet hit regions for press, wheel and motion
- [x] Store normal/hover/pressed state and paint live feedback
- [x] Track hover and clear it on `LeaveNotify`
- [x] Reuse hit routing in overflow popover surfaces
- [x] Redraw only dirty regions (`cairo_rectangle` + `cairo_clip`) instead of repainting the full bar (Common/dirty.c diffs applet spans/center box/chevrons plus content marks (`panel_applet_touch`); multiple regions repaint in one pass through `gdraw_clip_dirty`; clipped passes clear before repainting so alpha never accumulates; full repaint only for first paint/resize/theme flips — `make check-dirty` (18 checks) plus the smoke suite's `panel dirty rects` and `panel clip proof` assertions)
- [x] Apply a Cairo canvas scale hook for HiDPI
- [x] Add `make check-cairo` and smoke checks for panel Xft/Xrender regressions
- [x] Verify Cairo/Pango shell rendering in the smoke suite
- [x] Keep panel/applet surfaces free of direct Xft/Xrender calls

**Status:** the mandatory panel port is complete. The remaining boxes above
are optimizations (glass gradients, dirty-region redraw, direct themed icon
surfaces) rather than blockers.

## 1. System tray: StatusNotifierItem (P0)

Modern apps (Electron, Qt6, many GNOME apps) no longer use XEmbed, so they never appear in the current tray.

- [x] Own `org.kde.StatusNotifierWatcher` on the session bus (or detect an existing one)
- [x] Implement `org.kde.StatusNotifierHost` registration
- [x] Track `RegisterStatusNotifierItem` and item removal (name owner changes)
- [x] Read item properties: `Id`, `Title`, `Status`, `IconName`, `IconPixmap`, `OverlayIconName`, `AttentionIconName`, `ToolTip`
- [x] Subscribe to `NewIcon`, `NewStatus`, `NewToolTip` signals and repaint
- [x] Left click -> `Activate`, middle click -> `SecondaryActivate`, scroll -> `Scroll`
- [x] Right click -> `ContextMenu`, and render the `com.canonical.dbusmenu` menu natively (`Applets/sni_menu.c`: pages, sub-pages, separators, toggle rows).  Items built on libdbusmenu (pasystray, nm-applet) have no `Activate` / `ContextMenu` method; they get the native menu on left and right click instead of a call to a method they do not have
- [x] Merge SNI icons with the existing XEmbed tray in `Applets/tray.c` (one layout, one overflow rule)
- [x] Draw SNI icons and tooltips with Cairo (`IconPixmap` ARGB32 data -> `cairo_image_surface_create_for_data`)
- [x] Smoke test: spawn a test SNI client and assert the icon paints; with a menu-bearing item assert that one click paints the native menu and that a double click sends no session command
- [x] Keep the tray applets alive and in the panel: `nm-applet` and `pasystray` are started under a supervisor, restarted after a growing delay (1 s, doubling to 30 s) when they die or fail to start, left alone when they exit cleanly after a stable run, and started with a clean descriptor table so they do not keep the shell's X and D-Bus sockets open

## 2. Backend and canvas abstraction (P0)

All of `Window/`, `Compositor/`, `Panel/`, `Taskbar/` and `main.c` use Xlib types (`Window`, `Display *dpy`, `XEvent`) directly. Wayland support depends on separating these.

- [x] Define a backend-neutral event type (window mapped/unmapped, focus, key command, pointer, output change) and convert in `dispatch()` in `main.c`
- [x] Define a `Canvas` interface (fill rect, rounded rect, gradient, image blit, text measure/draw, clip) implemented on **Cairo + PangoCairo** (see section 0), so UI code never calls Xft/Xrender directly
- [x] Define a `Surface` interface (create, resize, map, raise, input region) for panel, dock, launcher, OSD, Settings
- [x] Define a `Backend` vtable: outputs, input grabs, window list, workspaces, idle, lock
- [x] Move X11 code behind `backend_x11.c`; keep behavior identical (all existing tests must stay green)
- [x] Keep these modules backend-neutral: `Panel/`, `Applets/`, `Launcher/`, `Settings/`, `Components/`, `OSD/`, `Common/`
- [x] Document the interface in `Docs/BACKEND.md`

## 3. Multiple screens / multi-monitor support (P1, PARTIAL)

RandR output enumeration, hotplug detection, and the mirror/extend/disable
prompt are implemented. The shell still uses one screen-wide geometry at
startup; per-output layouts and live relayout remain unfinished.

- [x] Enumerate outputs through RandR (`XRRGetMonitors`) and track hotplug events
- [x] Prompt when a new output appears to mirror, extend, or disable it
- [ ] Apply screen-size and layout changes live (resize wallpaper, panel, dock) (PARTIAL: output changes can be configured through the hotplug prompt, but shell geometry/layout is not updated live)
- [ ] Per-output panel and dock (or choose a primary output) via config (PARTIAL: the hotplug prompt offers primary-only, but there is no persistent per-output configuration)
- [ ] Per-output workspaces or a shared workspace set (decide and document) (PARTIAL: one global workspace set exists; its multi-output behavior is not yet documented)
- [ ] Correct tiling, maximize, fullscreen and workarea per output (PARTIAL: these work on the single screen-wide geometry, not per output)
- [ ] Use the compositor's per-output repaint where possible (PARTIAL: damage-based repaint exists globally, but is not scoped per output)
- [ ] Settings GUI: output selection and placement options (PARTIAL: the hotplug prompt offers mirror/extend/primary-only choices; these are not configurable in Settings)
- [ ] Test with multiple Xvfb screens or `xrandr --setmonitor`

## 4. Session services: logind, UPower, lock screen (P1)

- [x] logind via D-Bus: suspend, hibernate, reboot, poweroff, `PrepareForSleep` signal (Common/logind.c over the shared system-bus connection; without logind the legacy async commands still run — asserted by the smoke suite's `logind+upower` / `logind suspend` checks against a mock system bus)
- [x] Replace shelling out for session menu actions with D-Bus calls (keep the OSD error reporting) (session_menu's run_action goes through logind_*; the fallback adapter keeps the marker/OSD error contract, so logind-less systems behave exactly as before)
- [x] UPower: battery state through D-Bus signals instead of sysfs polling (keep sysfs as a fallback) (Common/upower.c reads the DisplayDevice properties and follows its `PropertiesChanged`; the battery applet prefers the feed and falls back to sysfs — asserted by `upower state` / `upower push`)
- [x] Screen lock: fullscreen lock surface with PAM authentication, grabs held until success (OSD/lock.c: keyboard+pointer grabs held until unix_chkpwd — pam_unix's setgid helper — accepts the password; GALAXY_LOCK_HELPER overrides the checker for tests; wrong passwords flash an error and stay locked — asserted by `lock + reject` / `lock + accept`)
- [x] Idle detection (XScreenSaver/XSync) with configurable lock and blank timeouts ([session] lock_minutes / blank_minutes, both off by default; session_idle_tick runs once a second off the backend's idle_seconds)
- [x] Lock on suspend (`PrepareForSleep` inhibitor delay) (a logind delay inhibitor is held while the shell is up; PrepareForSleep(true) locks the screen and the inhibitor releases — asserted by `lock on suspend`)
- [ ] Polkit authentication agent (`org.freedesktop.PolicyKit1.AuthenticationAgent`) with a themed dialog in `Components/`
- [x] Settings GUI: idle, lock and power options (Auto-lock after / Blank screen after steppers wired to the [session] keys; Super+Escape locks, `galaxyctl lock|suspend|poweroff|reboot|logout` script it)

## 5. Notifications (P1)

`Common/notifications.c` currently shows only summary and body in the OSD.

- [x] Notification icons (`app_icon`, `image-data`, `image-path` hints)
- [x] Actions: render buttons and emit `ActionInvoked`
- [x] Urgency levels (low, normal, critical) with distinct styling and timeouts
- [x] Fix notification bubbles that remain visible after their timeout (reported with Blueman) (`osd_notification_close` used to reset the fade deadline on every call, so a repeated close postponed the destroy forever; the anchor is now set once when dying starts — regression-tested by the smoke suite's `timeout bubble` / `timeout expiry` checks)
- [x] `CloseNotification` and `NotificationClosed` reasons
- [x] Replace-id and stacking of multiple bubbles
- [x] Notification history and a "do not disturb" toggle
- [x] Capabilities: report `actions`, `body-markup`, `icon-static`, `persistence` accurately
- [x] Markup subset support (`<b>`, `<i>`, `<u>`, `<a>`)
- [x] Add the D-Bus fd to the main `select()` loop through the watch functions if not already done

## 6. Applets and controls (P2)

Currently audio/network rely on `pactl`/`amixer` and `nm-applet`/`pasystray`.

- [ ] Native audio applet via PipeWire/PulseAudio API (device list, per-app volume, mute events) (PARTIAL: basic volume/mute controls use `pactl`/`amixer`; no native API, device list, or per-app controls)
- [ ] Network applet via NetworkManager D-Bus (Wi-Fi list, connect, VPN, state) (PARTIAL: network UI is provided by external `nm-applet`; no native NetworkManager integration)
- [ ] Bluetooth applet via BlueZ D-Bus
- [ ] MPRIS media controls (title, artist, play/pause/next, album art in a popup)
- [ ] Brightness applet (backlight sysfs or logind `SetBrightness`)
- [ ] Calendar popup on the clock applet (PARTIAL: the clock opens a full-date OSD, not a calendar)
- [ ] Do-not-disturb and notification-center applet (PARTIAL: DND and notification history exist, but there is no notification-center applet)
- [ ] Keyboard layout indicator
- [ ] Applet ordering and per-applet options in Settings (PARTIAL: some applet visibility and options are configurable; ordering is fixed)
- [ ] Fix panel FPS applet text that is intermittently corrupted or missing

## 7. Window manager and compositor (P2)

- [x] Title bar app icon: use the window's own `_NET_WM_ICON`, else its matching desktop entry through the SAME lookup the launcher/dock use (draw_titlebar_icon paints it through the frame's direct cairo path — the earlier attempt routed it into the gdraw double buffer, which frames never flush; asserted by the smoke suite's `titlebar icon` check with a fixture .desktop entry and `icon theme flip` for the theme-change update)
- [x] Make window shadows respect the configured border radius (top_shadow_create already feeds frame_client_corner_radius()/taskbar_corner_radius() into the gaussian SDF; the smoke suite's `corner radius` check now proves the config reaches the frame/shadow corner — visual confirmation of the gaussian itself still needs real hardware, llvmpipe renders the band too faintly to assert)
- [ ] Enhance frosted-glass blur quality and consistency across translucent surfaces
- [ ] Support delayed activation of frosted blur effects on newly shown surfaces
- [x] Track per-window XDamage to trigger compositor frames and refresh changed GLX textures
- [x] Skip compositor frames when the scene is idle
- [ ] Limit GLX scene rendering to damaged regions (PARTIAL: damage-triggered frames and texture refresh are implemented, but GLX still clears and redraws the full scene)
- [x] Vsync via `GLX_EXT_swap_control` for tear-free output
- [x] Per-window opacity (`_NET_WM_WINDOW_OPACITY`)
- [x] Window snapping (half/quarter screen) and edge tiling
- [x] Per-window rules (workspace, floating, size) in config ([rules] in galaxy.conf, matched by WM_CLASS; `workspace N`, `floating`, `size WxH` — asserted by `window rules` / `rules workspace`)
- [x] Configurable keybindings in `galaxy.conf`
- [x] Configurable workspace count
- [x] Configurable titlebar position (`top` or `left`) with live geometry and saved Settings state
- [x] Stable client anchoring inside frame decorations
- [x] Flicker-resistant drag/move snapshots and immediate compositor repaint
- [x] Honor `_NET_WM_STATE_FULLSCREEN` on a window that maps with it set: it covers the screen at once, with no decoration and no corner radius (the EWMH state used to be read only from a ClientMessage and the Super+F key)
- [x] Timed animation curves: a back-out pop-in on map, a close fade-out (a snapshot of the window's last painted pixels shrinks to 96% and eases out over `fade_ms`; before, a closing window vanished between two frames), an out-cubic genie that starts at once, and a critically damped spring for dock magnification, the dock slide and OSD motion (`Common/anim.c`: `anim_spring`)
- [ ] Sticky windows, "show desktop", and window overview
- [x] Complete EWMH coverage review (`_NET_WM_STRUT_PARTIAL`, `_NET_WM_MOVERESIZE`, `_NET_WM_FULLSCREEN_MONITORS`) (struts are honored: the work area, tiling and maximize all follow client reservations, and _NET_WM_FULLSCREEN_MONITORS spans the named outputs' union — asserted by `strut reserve` / `fs monitors`)
- [ ] HiDPI scaling (`Xft.dpi`, scale factor config) (PARTIAL: configurable scale is applied to Cairo surfaces/text; `Xft.dpi` integration is absent)
- [ ] Flicker-free software fallback path (PARTIAL: an XRender compositor path exists, but flicker-free fallback behavior is not established)

## 8. Launcher and Settings (P2)

- [x] Frecency ranking of launcher results (remember launches)
- [x] Desktop actions (`Actions=` in `.desktop` files)
- [x] Calculator, unit conversion, and web search rows
- [x] Rofi-like fullscreen launcher layout with fuzzy filtering
- [x] XDG desktop-entry priority, duplicate replacement and hidden-entry masking
- [x] Correct `.desktop` icons with PNG/XPM/SVG and pixmap fallback lookup (fixed with it: the resolution order is now selected theme → its `Inherits` chain → hicolor → pixmaps → search-path root; a theme flip bumps `icon_theme_generation()`, drops the picture cache and re-resolves the launcher rows and dock buttons, so icons update with no stale entries — asserted by `make check-icon`)
- [x] Persistent dock pinning; pinned/running items prefer their desktop-entry icon
- [x] App identity matching through `StartupWMClass`, class hints and desktop id
- [ ] Launcher: resolve the correct application icon using the active/default icon theme
- [x] Theme/cursor integration: bundled Gruvbox cursor and GTK dark themes
- [x] Force GTK theme discovery with `GTK_THEME_PATH` in the session, D-Bus/systemd activation, and GalaxyShell-launched children
- [x] Activate GTK4/libadwaita theme files in the current user's `gtk-4.0`
- [ ] Render all built-in pure-C wallpapers at 2K resolution
- [ ] GalaxySettings: make horizontal rules/dividers solid-colored instead of transparent
- [ ] GalaxySettings: prevent buttons from covering labels
- [x] Custom wallpaper support: select a user image and choose how it fits the screen ([wallpaper] mode = image with path and fit = cover|contain|tile; decoded through the shared icon loader (runtime zlib), falling back to the gradient when the file is unreadable — asserted by `image wallpaper`; the Settings GUI still needs an image picker row)
- [ ] Provide a GalaxyShell-matched default KDE/Qt theme alongside the bundled GTK theme
- [ ] File search row and recent files (PARTIAL: launcher searches apps and tracks launch frecency; file search/recent documents are absent)
- [ ] Settings GUI: keybinding editor, wallpaper picker, applet reordering (PARTIAL: keybindings are configurable in the config file, and wallpaper options/applet toggles exist; there is no keybinding editor, image picker, or ordering UI)
- [ ] Settings GUI: scrolling for very small screens (PARTIAL: rows shrink and the dialog is clamped to available height; scrolling is absent)
- [ ] Input method support (XIM or IBus/Fcitx) in launcher and settings text fields
- [ ] Clipboard history manager (selection ownership handling)

## 9. IPC and scripting (P2)

- [x] D-Bus interface `org.galaxyshell.Control` (open launcher/settings, switch workspace, get state, reload config)
- [x] CLI tool `galaxyctl` built on that interface (replace ad-hoc `_GALAXY_COMMAND` where possible, keep it for compatibility)
- [x] Event subscription for external bars and scripts (org.galaxyshell.Control now emits WorkspaceChanged, FocusChanged(title, app), ClientListChanged and LockChanged signals — asserted by the smoke suite's `ipc events` / `ipc lock event` through a dbus-monitor subscription)
- [x] Config reload on SIGHUP and D-Bus reload

## 10. Wayland backend (P3, after sections 2 and 3)

Wayland merges the WM and compositor, so this is a second backend plus a shared UI core, not a port of a single module.

- [ ] Choose approach: wlroots-based compositor, or layer-shell clients on top of an existing compositor
- [ ] Surface backend with `wl_shm` buffers; panels keep drawing through the same Cairo canvas (`cairo_image_surface_create_for_data` on the shared buffer) (PARTIAL: the backend-neutral surface interface and Cairo canvas exist; no Wayland/`wl_shm` backend)
- [ ] Panel, dock, wallpaper and OSD via `wlr-layer-shell` (note: GNOME Mutter does not support layer-shell)
- [ ] Window list via `wlr-foreign-toplevel-management` or `ext-foreign-toplevel-list`
- [ ] Workspaces via `ext-workspace-v1`
- [ ] Lock via `ext-session-lock-v1`, idle via `ext-idle-notify-v1`
- [ ] Outputs via `xdg-output` and `wlr-output-management`
- [ ] Clipboard manager via `data-control`
- [ ] Input methods via `text-input-v3` and `input-method-v2`
- [ ] Global shortcuts (compositor config or portal GlobalShortcuts)
- [ ] Protocol detection with graceful degradation per compositor
- [ ] XWayland support if you write the compositor yourself

## 11. Quality, packaging and documentation (ongoing)

- [ ] Extend `Tests/smoke.sh` for each new feature above (screenshot plus assertion) (PARTIAL: the smoke suite covers several features, but not every roadmap feature)
- [x] Add a `make check-cairo` target that fails if panel code uses Xft or Xrender directly
- [x] Add `make check-anim` (`Tests/anim-test.c`): numerical checks of the easing curves and of the spring — settling, no overshoot when critically damped, the same path at 24 / 60 / 120 / 144 Hz, retargeting mid-flight
- [ ] Add unit tests for pure logic (config parser, layout engine, `.desktop` parser, fuzzy matcher) (PARTIAL: tests exist for animation, windowing, SNI, XSettings, the dirty-rectangle set (`make check-dirty`) and the icon-theme lookup order with a fixture theme (`make check-icon`); the config/layout/.desktop parsers and fuzzy matcher still lack focused unit tests)
- [ ] Fuzz the D-Bus message parsing paths and the icon loaders (PNG/XPM)
- [ ] CI: build with gcc and clang, run `make test` and `make asan`
- [ ] Accessibility: AT-SPI exposure for shell-owned windows (long-term)
- [ ] Packaging: distro packages, a PKGBUILD, and a release process (PARTIAL: a generic `make install` target exists; distro packages and release process do not)
- [ ] Update `README.md` and `MEMORY.md` with every landed feature (PARTIAL: README documents many features; a complete per-feature update process is not in place)
- [ ] `Docs/` pages: architecture, config reference, keybindings, backend interface (PARTIAL: backend documentation exists; the full set of requested guides does not)

---

## Suggested order

1. Cairo drawing layer for panels, taskbar (section 0)
2. StatusNotifierItem (section 1)
3. Backend and canvas abstraction (section 2), building on the Cairo canvas from step 1
4. Multi-monitor support (section 3)
5. logind, UPower, lock screen, polkit agent (section 4)
6. Notification actions and icons (section 5)
7. GLX dirty-region rendering (section 7)
8. Native applets and IPC (sections 6, 9)
9. Wayland backend (section 10)
10. Custom wallpaper selection and KDE/Qt theme integration (section 8)

Sections 0, 1, 4 and 5 are mostly backend-independent, so they carry over unchanged to a Wayland backend later.