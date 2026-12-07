# GalaxyShell — a Material, galaxy-themed X11 desktop shell in C23

GalaxyShell is a complete desktop-environment shell written **from scratch** in
C23 against raw Xlib — no GTK, no Qt, no existing WM/compositor code.  One
process, one X connection, one event loop. The visual identity pairs a
**Gruvbox palette and Material-inspired glass surfaces** with a procedurally
generated nebula wallpaper, drifting aurora curtains and a twinkling starfield.

![GalaxyShell desktop screenshot](docs/sample.png)

```
   Compositor/   XComposite-based compositor (runtime-loaded) + animated galaxy wallpaper
   Window/       reparenting window manager: frames, tiling, EWMH/ICCCM, alt-tab
   Panel/        the top bar: window creation, glass background, applet layout
   Applets/      panel applets, one file each: logo, pills, title, tray, clock (+ registry)
   Taskbar/      floating Material dock: app icons, hover scaling, indicators
   Launcher/     overlay run-dialog + .desktop app scanner + themed icons
   Components/   reusable Material controls, one source file per component
   OSD/          notification bubbles, workspace/alt-tab pills
   Common/       theme engine, config loader, icon themes, utilities, state
   include/galaxy/  shared internal header (the module contract)
   tools/        xshot (screenshots), galaxy-test (test clients + remote control)
   tests/        smoke.sh — full Xvfb run with screenshot verification
```

Every file carries a header comment explaining its role, and every
function, helper, static variable and non-obvious loop is documented
where it is defined.

## Build

Requires X11 dev headers plus Xrender, Xft, Xext and Xrandr (and pkg-config). Xcomposite /
Xfixes / Xdamage / zlib are **not** required at build time: the compositor
dlopens `libXcomposite.so.1` and `libXfixes.so.3`, and the icon loader dlopens
`libz.so.1` at runtime.

```sh
make            # builds galaxy + tools/xshot + tools/galaxy-test
./galaxy        # run (set DISPLAY first)
```

## Run

```sh
./galaxy                     # normal start (composited if COMPOSITE is available)
GALAXY_NO_COMPOSITE=1 ./galaxy # force the software path (server-side rendering)
```

## Configuration

GalaxyShell reads INI-style config from the XDG locations —
`/etc/xdg/galaxyshell/galaxy.conf` first, then
`~/.config/galaxyshell/galaxy.conf` (the user file wins).  See
`galaxy.conf.example` for every key with documentation; the highlights:

| Key | Default | Meaning |
| --- | --- | --- |
| `[fonts] family` | `DejaVu Sans` | UI font family (any fontconfig name) |
| `[fonts] mono_family` | `DejaVu Sans Mono` | clock font family |
| `[fonts] size` | `10` | base font size (the type ramp derives from it) |
| `[theme] dark` | `true` | Gruvbox dark scheme (`false` = Gruvbox light) |
| `[material] blur` | `true` | frosted-glass blur behind the floating dock and launcher dialog |
| `[material] blur_strength` | `12` | blur radius in px (0–16) |
| `[material] corner_radius` | `16` | window border radius in px (0–24) |
| `[icons] theme` | `hicolor` | icon theme per the Icon Theme Specification |
| `[icons] size` | `24` | launcher icon size in px (16–48) |
| `[taskbar] icon_size` | `44` | base dock icon size in px (25–100; hover size capped at 100); dock height is automatic, based on icon size and padding |

## Features

- **Gruvbox theme and Material surfaces**: selectable dark and light Gruvbox
  palettes, configurable fonts, rounded corners, and coordinated surface and
  text colors. Panel and window-decoration backgrounds are solid and opaque;
  the dock and launcher can blur their backdrops in composited mode.
- **macOS-style window decorations**: shell-owned rounded frames with a
  matching solid background and edge, centered title, and a persistent app
  icon at the top-right. Close, minimize, and maximize buttons show their
  glyphs individually on hover. App content is clipped to the rounded frame.
- **Window management and stacking**: clicking or focusing a window raises it
  above other app windows. Move windows by dragging the title bar; resize from
  edges or with Super+drag; double-click the title to maximize. Supports
  master/stack tiling, six named workspaces, focus cycling, Alt-Tab,
  fullscreen, ICCCM (WM_DELETE, WM_TAKE_FOCUS, WM_STATE, size hints), and
  EWMH client lists and desktop state. Non-dock app windows are decorated
  regardless of client decoration hints.
- **macOS-inspired floating dock**: centered app icons, a persistent 3×3-grid
  launcher button, rounded icon wrappers, running-app indicators, and smooth
  hover magnification. Height adjusts automatically from icon size and
  padding. The dock casts a shadow, blurs its own backdrop, intellihides when
  covered by an application, and reappears at the screen edge. Clicking an
  app focuses it, minimizes the focused app, or restores a minimized app.
- **Compiz-style minimize/restore animation**: the genie funnels a window
  into its dock button through 96 smoothly scaled horizontal bands in about
  0.28 seconds; restoring runs the animation in reverse. The window is hidden
  and the workspace re-tiled when the minimize animation lands. This
  animation requires the compositor.
- **Compositor and animated wallpaper**: manually redirected X11 compositing,
  antialiased rounded window edges, soft window shadows, alpha fade-ins, and
  a generated nebula with animated aurora curtains and twinkling stars.
  Refresh pacing follows the detected display rate. The software fallback
  sets the wallpaper as the root background and uses square windows.
- **Top panel and applets**: workspace switcher, launcher button, active
  window title, XEmbed system tray, and clock/date popup.
- **Application launcher and icons**: Super+Space opens a fuzzy-search
  launcher for `.desktop` apps in the system and user application folders,
  with arrow-key navigation and a row for arbitrary shell commands. Launched
  apps stay on GalaxyShell's X display; managed apps are asked to close when
  GalaxyShell exits. Icon lookup supports freedesktop themes and hicolor
  fallback; PNG, XPM, and SVG are supported (SVG uses optional GdkPixbuf).
  App icons come from `_NET_WM_ICON`; missing icons fall back to letter tiles.
  `Terminal=true` entries use `x-terminal-emulator -e`.
- **OSD and reusable controls**: workspace and Alt-Tab indicators,
  notifications, and full-date clock popup. `Components/` provides themed
  filled, tonal, outlined, and text buttons, single-choice selects, and
  editable comboboxes.

## Key bindings (Super = Mod4)

| Binding | Action |
| --- | --- |
| Super+Space / Super+Return | launcher (Esc closes) |
| Super+Tab / Super+Shift+Tab | alt-tab (release Super to commit) |
| Super+1 … 6 | switch workspace (Shift sends window there) |
| Super+T | toggle tiling on this workspace |
| Super+J / Super+K | cycle focus |
| Super+H / Super+L | master ratio − / + |
| Super+Q / Super+C | close window |
| Super+I | minimize to the taskbar (genie warp; click the button or re-map to restore) |
| Super+F / Super+M | fullscreen / maximize |
| arrows (floating windows) | nudge window |
| Super+Shift+Escape | quit (requests app closure; force-closes after 1.5 s) |
| drag title bar / Super+drag | move; borders or Super+right-drag resize; double-click title = maximize |

## Testing

```sh
make test       # or: tests/smoke.sh
```

Runs the shell inside Xvfb, drives it with `tools/galaxy-test` (sample
clients with `_NET_WM_ICON`s, synthetic key presses, EWMH messages) and
captures nine screenshots into `tests/artifacts/`: tiling, workspace
switch, launcher, filtered launcher, a **real external app** (a Tk window
launched through the launcher's "Run:" row, verified to be managed *and*
decorated), OSD bubbles, the taskbar with icon buttons, the minimize genie
caught mid-warp, and the software fallback.  Two steps are asserted:
`_NET_CLIENT_LIST` must grow from 3 to 4 clients after launch and shrink
back after Super+Q (external apps open, get managed and close cleanly),
and the genie step must leave exactly one window iconic while all three
stay managed.
`tools/xshot` dumps the root window to a PPM for quick manual checks.

## Known limitations

- Single monitor, fixed screen size at startup (refresh-rate changes are
  detected through RandR, but screen-size changes are not applied yet).
- The compositor repaints the full scene at the detected display refresh rate;
  client updates appear on
  the next frame.  Blur, rounded corners and the minimize genie apply in
  composited mode only (the software fallback renders square, unblurred
  surfaces and minimizes without animation).
- SVG rasterization uses the optional GdkPixbuf runtime and installed SVG
  loader.  NumLock/ScrollLock
  modifiers are not masked in key grabs.
- `Terminal=true` .desktop entries need an `x-terminal-emulator` on PATH.
