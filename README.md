# GalaxyShell — a Material, galaxy-themed X11 desktop shell in C23

GalaxyShell is a complete desktop-environment shell written **from scratch** in
C23 against raw Xlib — no GTK, no Qt, no existing WM/compositor code.  One
process, one X connection, one event loop. The visual identity pairs a
**Gruvbox palette and Material-inspired glass surfaces** with a procedurally
generated nebula wallpaper, drifting aurora curtains and a twinkling starfield.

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

- **Gruvbox theming**: fixed dark and light palettes provide orange, purple,
  yellow, aqua, red, and coordinated surface/text tones. Windows are rounded
  "cards" (configurable corner radius) with solid, surface-matched decoration,
  app content clipped to the rounded frame, and full-round close buttons;
  selected rows use primaryContainer; panel and window-decoration
  surfaces are opaque, while the launcher dialog uses backdrop **blur**
  (composited mode).  Fonts are configurable
  family + size with a Material-style type ramp.
- **Icon Theme Specification compliance**: launcher icons are looked up by
  name through the user's icon theme — the spec's search paths
  (`~/.icons`, `$XDG_DATA_HOME/icons`, `$XDG_DATA_DIRS/icons`), per-theme
  `index.theme` parsing (Directories, Inherits chains, Size/Type/Threshold
  rules), the hicolor fallback, and unthemed fallback paths.  PNG (via
  runtime-loaded zlib), XPM, and SVG icons decode in-process; SVG rendering
  uses the optional GdkPixbuf runtime. Icons are scaled into the configured
  launcher size; missing or unsupported icons fall back to letter tiles.
- **Taskbar**: a centered, floating Material glass dock with a persistent
  launcher icon and app icons for current-workspace windows.
  The menu uses a hand-drawn 3×3 grid; app icons sit in rounded-square
  wrappers inside a moderately rounded dock. Icon size is configurable.
  Icons magnify smoothly under the pointer; a small centered dot below each
  running app mirrors the macOS Dock indicator. Clicking the launcher opens
  the app menu; clicking an app focuses, minimizes or restores it with the genie animation. The dock
  casts a shadow, blurs only its own backdrop, and intellihides when an
  application overlaps it; moving to the screen edge reveals it. It overlays
  the work area rather than leaving a blank strip below maximized windows.
- **Compiz-style minimize genie**: minimizing a window funnels it into
  its taskbar button as up to 96 smoothly scaled horizontal bands whose widths and
  positions converge on the button (~0.42 s, bottom strips leading,
  smoothstepped — the classic "magic lamp"); restoring pulls it back
  out in reverse.  The hide itself (unmap, ICCCM IconicState, refocus,
  re-tile) happens the moment the warp lands.  Composited mode only —
  the software fallback minimizes without the animation.
- **Compositor**: manual-redirect compositing, procedurally generated nebula
  (gradient + gaussian clouds + milky-way band + glow stars), two animated
  aurora curtains and ~170 twinkling stars at the detected display refresh
  rate, minimal close-set shadows
  under windows (Material elevation), alpha fade-ins; software fallback
  installs the wallpaper as the root background.
- **Window manager**: reparenting frames with shell-owned Material chrome
  and Mac-style close/minimize/maximize controls, drag-move/resize from the
  title strip, borders and Super+drag anywhere, double-click maximize,
  master/stack tiling per workspace, 6 named workspaces, ICCCM
  (WM_DELETE/WM_TAKE_FOCUS, WM_STATE, size hints) and EWMH (_NET_SUPPORTED,
  client lists, active window, desktop switching, fullscreen/maximize state).
  Every non-dock application window is **decorated by the shell**, regardless
  of client decoration hints.
- **Panel**: a thin bar that owns the window and the glass background,
  while every piece of content lives in its own **applet** under
  `Applets/` — logo/launcher button, workspace pills (click to switch),
  the focused window's title, an XEmbed system tray, and the date + clock
  (click → full-date OSD).  The applets register themselves in
  `Applets/applets.c`; `Panel/panel.c` lays them out left-to-right and
  routes clicks back to whichever applet was hit.
- **Launcher**: Super+Space; fuzzy filtering over all .desktop files from
  `/usr/share/applications` and `~/.local/share/applications`, arrow-key
  navigation, themed app icons, plus a "Run: ..." row that executes
  arbitrary shell commands (spawned via `/bin/sh -c`, detached with setsid
  rather than tied to the shell process). Launched applications are pinned
  to GalaxyShell's X display and common toolkits are forced to X11, so they
  stay inside Xephyr instead of opening on an inherited host Wayland display.
  Managed app windows are asked to close when GalaxyShell exits.
  `Terminal=true` entries use `x-terminal-emulator -e`.
- **OSD**: fade-in/out notification bubbles (bottom right), workspace pill
  with dot indicator, alt-tab pill, full-date clock popup.
- **Reusable components**: `Components/` provides themed filled, tonal,
  outlined and text buttons, single-choice selects, and editable comboboxes.
  Controls draw into a caller-owned X window; callers route local pointer
  coordinates and combobox key events through the component handlers.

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
