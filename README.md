# GalaxyShell — a Material, galaxy-themed X11 desktop shell in C23

GalaxyShell is a complete desktop-environment shell written **from scratch** in
C23 against raw Xlib — no GTK, no Qt, no existing WM/compositor code.  One
process, one X connection, one event loop.  The visual identity is
**Material Design over a procedural galaxy**: a tonal palette generated from a
single configurable accent color, Material typography, shapes and frosted-glass
blur — over a procedurally generated nebula wallpaper, drifting aurora
curtains and a twinkling starfield.

```
   Compositor/   XComposite-based compositor (runtime-loaded) + animated galaxy wallpaper
   Window/       reparenting window manager: frames, tiling, EWMH/ICCCM, alt-tab
   Panel/        the top bar: window creation, glass background, applet layout
   Applets/      panel applets, one file each: logo, pills, title, tray, clock (+ registry)
   Taskbar/      the XFCE-style dock: window buttons, icons, minimize/restore
   Launcher/     overlay run-dialog + .desktop app scanner + themed icons
   Components/   reusable Material button, select and combobox controls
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

Requires X11 dev headers plus Xrender and Xft (and pkg-config).  Xcomposite /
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
| `[theme] accent` | `#7b4dff` | Material source color — the whole tonal palette is generated from it |
| `[theme] dark` | `true` | dark scheme (`false` = light surfaces and tones) |
| `[material] blur` | `true` | frosted-glass blur behind the panel and the launcher dialog |
| `[material] blur_strength` | `12` | blur radius in px (0–16) |
| `[material] corner_radius` | `16` | window border radius in px (0–24) |
| `[icons] theme` | `hicolor` | icon theme per the Icon Theme Specification |
| `[icons] size` | `24` | launcher icon size in px (16–48) |
| `[taskbar] height` | `56` | height of the bottom dock in px (40–96) |

## Features

- **Material theming**: the palette (primary, secondary, tertiary, surfaces,
  containers, text tones, error) is generated at runtime from the configured
  accent color, dark or light.  Windows are rounded "cards" (configurable
  corner radius) with outline rings, tonal title strips and full-round close
  buttons; selected rows use primaryContainer; the panel and launcher dialog
  sit on real backdrop **blur** (composited mode).  Fonts are configurable
  family + size with a Material-style type ramp.
- **Icon Theme Specification compliance**: launcher icons are looked up by
  name through the user's icon theme — the spec's search paths
  (`~/.icons`, `$XDG_DATA_HOME/icons`, `$XDG_DATA_DIRS/icons`), per-theme
  `index.theme` parsing (Directories, Inherits chains, Size/Type/Threshold
  rules), the hicolor fallback, and unthemed fallback paths.  PNG (via
  runtime-loaded zlib), XPM, and SVG icons decode in-process; SVG rendering
  uses the optional GdkPixbuf runtime. Icons are scaled into the configured
  launcher size; missing or unsupported icons fall back to letter tiles.
- **Taskbar (the XFCE-style dock)**: a full-width glass strip along the
  bottom with one button per window of the current workspace, laid out
  in MRU order and sized to fit.  Each button shows the app's
  `_NET_WM_ICON` (with a hue-rotated letter tile fallback), a clipped
  title and a Material state indicator — primaryContainer + full
  underline for the focused window, a short mark for running ones, dim
  for minimized.  Clicking minimizes (focused), restores (minimized) or
  focuses; Super+I minimizes from the keyboard.  The tiling area, the
  maximized geometry and the EWMH work area all keep clear of the bar,
  and its height is configurable (`[taskbar] height`).
- **Compiz-style minimize genie**: minimizing a window funnels it into
  its taskbar button as 26 horizontal strips whose widths and
  positions converge on the button (~0.42 s, bottom strips leading,
  smoothstepped — the classic "magic lamp"); restoring pulls it back
  out in reverse.  The hide itself (unmap, ICCCM IconicState, refocus,
  re-tile) happens the moment the warp lands.  Composited mode only —
  the software fallback minimizes without the animation.
- **Compositor**: manual-redirect compositing, procedurally generated nebula
  (gradient + gaussian clouds + milky-way band + glow stars), two animated
  aurora curtains and ~170 twinkling stars at 60 fps, soft radial shadows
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
  the focused window's title, a decorative tray, and the date + clock
  (click → full-date OSD).  The applets register themselves in
  `Applets/applets.c`; `Panel/panel.c` lays them out left-to-right and
  routes clicks back to whichever applet was hit.
- **Launcher**: Super+Space; fuzzy filtering over all .desktop files from
  `/usr/share/applications` and `~/.local/share/applications`, arrow-key
  navigation, themed app icons, plus a "Run: ..." row that executes
  arbitrary shell commands (spawned via `/bin/sh -c`, detached with setsid
  so apps survive the shell).  `Terminal=true` entries are run through
  `x-terminal-emulator -e`.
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
| Super+Shift+Escape | quit (restores all clients to the root) |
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

- Single monitor, fixed screen size at startup (no RandR handling yet).
- The compositor repaints the full scene at up to 60 fps; client updates appear on
  the next frame.  Blur, rounded corners and the minimize genie apply in
  composited mode only (the software fallback renders square, unblurred
  surfaces and minimizes without animation).
- SVG rasterization uses the optional GdkPixbuf runtime and installed SVG
  loader.  NumLock/ScrollLock
  modifiers are not masked in key grabs.
- `Terminal=true` .desktop entries need an `x-terminal-emulator` on PATH.
