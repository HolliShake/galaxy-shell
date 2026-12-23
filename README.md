# GalaxyShell — a Material, galaxy-themed Wayland desktop shell in C23

Give your Linux desktop a focused, keyboard-driven workflow and a distinctive
Gruvbox look. **GalaxyShell** is a self-contained Wayland desktop shell written in
C23: it is a native wlroots compositor — window manager, panel, dock, launcher
and settings in one process, without a GTK or Qt shell runtime. It combines
familiar tiling and workspaces with polished animations, useful built-in tools
and a live-editable desktop you can make your own.

![GalaxyShell desktop with its top panel, Gruvbox-styled windows, floating dock, and screenshot dialog](Docs/sample.png)

The screenshot shows a coding workspace with the top panel and status
applets, floating dock, Gruvbox window frames and the built-in screenshot
dialog.

## Why GalaxyShell?

- **Stay in flow:** launch apps, switch workspaces, tile or snap windows, and
  manage focus from the keyboard. Rebind shortcuts to fit your habits.
- **Find and launch quickly:** fuzzy app search, shell commands, calculator,
  unit conversions, web searches, desktop actions and frequently used apps.
- **Make it yours:** Gruvbox colors, wallpaper choices, fonts, dock and panel
  settings, GTK theme and cursors. Change supported settings live in the GUI.
- **A useful desktop out of the box:** a customizable panel ([panel]
  order rearranges the applets live), app dock, battery/audio/brightness/
  network/bluetooth/media status, modern and legacy system trays,
  notifications, and a screenshot app.  Audio changes go through native
  libpulse (PipeWire-compatible) — no pactl quoting; the launcher's file
  rows open recent files straight from recently-used.xbel.
- **Built for responsive Wayland sessions:** a wlroots 0.18 scene-graph
  compositor with damage tracking, frame-rate-independent motion, optional
  frosted-glass blur and a software renderer for testing or GPU-less systems.

**Platform note:** GalaxyShell is a Wayland compositor (wlroots 0.18,
  xdg-shell clients). Legacy X11 applications run through the built-in
  XWayland support, and the classic XEmbed system tray is kept through it.
Multiple displays are supported through wlroots' output management: a panel
applet shows the connected outputs, and when a new monitor appears the shell
asks what to do with it (Mirror / Extend / Primary only, GNOME-style) and
applies the layout on the wlr output layout and PUBLISHES it through
wlr-output-management (so `wlr-randr` / `wdisplays` see the real set), and
geometry is per output: fullscreen, maximize, snap and the tiling work area
all stay on the monitor under the pointer.  Pick the primary head with
`[displays] primary`, scale per head with `[displays] scale_<name>` — see
[displays] in galaxy.conf.example. The compositor runs on the GPU (GLES2) renderer when
available and falls back to the pixman software renderer for headless
operation; see [Known limitations](#known-limitations) before installing.

### The Wayland port

GalaxyShell was originally an X11 shell (WM + XComposite compositor in
one process). The current tree is the **pure Wayland / wlroots port of
the same design** — every visual, every interaction and the whole
Cairo/Pango UI layer are unchanged; what changed is the foundation:

* The process **is the compositor**: a wlroots 0.18 server owning the
  display, the seat and the outputs, presenting one scene graph
  (`wlr_scene`) with the wallpaper, client and shell layers.
* Shell UI canvases are Cairo ARGB32 memory wrapped as custom
  `wlr_buffer`s — zero-copy presentation, same double-buffered,
  dirty-rectangle canvas API (`gdraw_*`).
* Clients speak **xdg-shell**; X11 apps (and the classic **XEmbed
  tray**, `nm-applet`/`pasystray`) run through the built-in
  **XWayland** support. XSETTINGS for GTK apps is published on the
  XWayland display like before.
* The effects survived the move: ghost fade-out, minimize genie, layout
  transitions and frosted blur now run as scene-graph/readback passes
  (the blur is CPU-side; see *Performance*).
* Screenshots go through the shell's own composited readback — exposed
  as the `Screenshot` IPC method (`galaxyctl screenshot FILE`) and the
  `GalaxyShell Screenshot` app.
* The neutral seam (`GalaxyEvent`, `backend_surface_*`, the backend
  vtable) kept its shape, so the UI modules are the same files. The
  wlroots-private extension lives in `Include/galaxy/wayland_internal.h`;
  the architecture is documented in [`Docs/BACKEND.md`](Docs/BACKEND.md).

```
   Backend/     the wlroots server: display, outputs, seat, input grabs,
                 scene graph; xdg-shell + XWayland toplevels (wlr_clients.c),
                 the XWayland connection + XSETTINGS (xwayland.c)
   Compositor/   the effects pass on the scene graph (ghost fade-out, genie,
                 layout transitions, frosted blur) + static galaxy wallpaper
   Window/       the WM: shell-drawn frames, tiling, ICCCM, alt-tab
   Panel/        the top bar: surface creation, glass background, applet layout
   Applets/      panel applets, one file each: logo, pills, title, sysmon,
                 audio, battery, tray, clock, calendar, notify, kbd,
                 session (+ registry)
   Taskbar/      floating Material dock: app icons, hover scaling, indicators
   Icons/internal/ Cairo icon renderers + fetched Gruvbox cursor and app icons
   Themes/       Gruvbox Theme Lite fetched by `make`, installed by `make install`
   Launcher/     overlay run-dialog + .desktop app scanner + themed icons
   Settings/     the live Settings GUI (Super+S / galaxyshell-settings)
   Components/   reusable Material controls, one source file per component
   OSD/          notification bubbles, workspace/alt-tab pills
   Common/       theme engine, config loader, easing curves, async system
                 poller, icon themes, utilities, state
   Include/galaxy/  shared internal headers (the module contract; backend.h
                 is the backend-neutral vtable, wayland_internal.h the
                 wlroots-private seam)
   Tools/        galaxyctl (remote control), galaxy-screenshot (PNG capture
                 dialog), galaxy-settings (standalone opener)
   Data/         freedesktop.org .desktop entries (Settings, Screenshot)
   Tests/        smoke.sh — headless wlroots run with IPC + screenshot
                 verification (needs no display at all)
```

The code is organized by desktop component, with shared interfaces under
`Include/galaxy/` and backend design notes in [`Docs/BACKEND.md`](Docs/BACKEND.md).

## Build

Requires Linux, a C23-capable compiler, pkg-config, and development packages
for **wlroots 0.18** (libwlroots-0.18-dev), Wayland (wayland-scanner /
wayland-protocols), xkbcommon, D-Bus, Cairo, PangoCairo and Fontconfig, plus
the X11 development headers for the XWayland tray island (libX11, libxcb
*-dev for icccm/res/ewmh).

### Distribution packages

Ubuntu 25.10 and 26.04, Debian 13 (trixie) and later ship wlroots 0.18, so
the whole build need is one apt line:

```sh
sudo apt install build-essential pkg-config git \
     libwlroots-0.18-dev wayland-protocols libwayland-dev \
     libxkbcommon-dev libdbus-1-dev libcairo2-dev \
     libpangocairo-1.0-0 libpango1.0-dev libfontconfig-dev \
     libpixman-1-dev libx11-dev libxext-dev \
     libxcb-icccm4-dev libxcb-res0-dev
```

Ubuntu 24.04 LTS (Noble) and Debian 12 (bookworm) only carry wlroots 0.17;
build wlroots 0.18 from source into `/usr/local` (meson + libliftoff-dev +
libdisplay-info-dev) and point `PKG_CONFIG_PATH` at it. The
`wayland-scanner` protocol-header gap noted below applies on Debian and
Ubuntu alike — both skip the generated `-protocol.h` files from the
wlroots package, so `make GALAXY_PROTO=$PWD/proto` is the norm there.
`make check-deps` verifies everything resolves before compiling.

Install the matching development packages using your distribution's package
manager. `make check-deps` verifies the pkg-config modules, headers and
linkable libraries before compilation. Cairo/Pango draw the reusable controls,
procedural internal icons and every shell surface; wlroots presents the
composited scene on GLES2 (GPU) or pixman (software).

wlroots' headers `#include` generated protocol headers (`xdg-shell-protocol.h`
& friends). Most distributions ship them; where they don't (Debian and
Ubuntu both skip the generated `-protocol.h` files from the wlroots
package), `make` now generates them itself: the `fetch-protos` step runs
`wayland-scanner` over the installed `wayland-protocols` XMLs into
`.build/wayland-protocols` and the build picks that directory up
automatically — no `GALAXY_PROTO` override needed:

```sh
make                    # protocol headers generated into .build/wayland-protocols
sudo make install       # same, then installs
```

An existing `.build/wayland-protocols` or a manual `proto/` directory is
auto-detected and used as-is; pass `GALAXY_PROTO=<dir>` only for exotic
setups (as `release.sh`, `debian/rules` and `PKGBUILD` still do). The
manual recipe, kept for offline systems that want the headers in their own
directory:

```sh
mkdir -p proto && cd proto
for xml in stable/xdg-shell/xdg-shell \
           staging/tearing-control/tearing-control-v1 \
           staging/content-type/content-type-v1 \
           staging/cursor-shape/cursor-shape-v1 \
           unstable/tablet/tablet-unstable-v2 \
           unstable/pointer-constraints/pointer-constraints-unstable-v1 \
           unstable/fullscreen-shell/fullscreen-shell-unstable-v1; do
  name=$(basename $xml)-protocol.h
  wayland-scanner server-header /usr/share/wayland-protocols/$xml.xml $name
done
cd .. && make GALAXY_PROTO=$PWD/proto galaxy
```

(`make` still uses its auto-generated `.build/wayland-protocols` even when a
manual `proto/` exists — pass the override to force the manual one.)

zlib is **not** required at build time: the icon loader dlopens `libz.so.1`,
and the audio applet dlopens nothing (it shells out to `pactl` or `amixer`
only when one exists).

```sh
git clone https://github.com/HolliShake/galaxy-shell.git
cd galaxy-shell
make check-deps
make
./galaxy
```

Run `./galaxy` from a TTY or from a launcher that does not itself own the
seat — GalaxyShell takes over as the Wayland compositor (DRM backend, or
nested on another compositor through the Wayland backend). To install the
session and desktop entries under the default `/usr/local` prefix, use
`sudo make install`, then choose **GalaxyShell** from your display
manager's session list. Use `PREFIX` and `DESTDIR` to customize the install
layout. `make` also builds utilities including `galaxyctl` and
`galaxy-screenshot`.

The classic environment for a scripted or CI run is headless:
`WLR_BACKENDS=headless WLR_RENDERER=pixman ./galaxy` (what
`Tests/smoke.sh` does).

`make install` also installs the bundled Gruvbox cursor themes, the
**MacTahoe-gruvbox** icon theme and the **Gruvbox-Orange-Dark** GTK theme.
The `galaxy-session` entry selects that GTK theme and the
**MacTahoe-gruvbox** icon theme. At login it copies the **Gruvbox-Charcoal**
cursor theme into the current user's data directory if needed, then selects it
using the active
`xfconf-query` or `gsettings` service when available and GTK settings files
as a fallback. It also sets the X11 and Galaxy desktop-session environment
and fills missing account, PATH, and XDG directory defaults before importing
the environment into D-Bus/systemd activation. Session-launched applications
therefore inherit a usable user environment and the same display and desktop
identifiers. The session sets `GTK_THEME` and `GTK_THEME_PATH`, and imports
them into D-Bus/systemd activation so GTK can find the bundled theme. Before
launching child applications, GalaxyShell prepends its compiled theme
and icon directories to `GTK_THEME_PATH` and `XCURSOR_PATH`, and sets the GTK
and cursor theme variables.
It also exports the cursor icon search path and imports it into D-Bus/systemd
activation, so applications launched by browser helpers and other services can
find the bundled cursor theme. If no other XSETTINGS manager is running,
GalaxyShell publishes the GTK theme, icon theme, and cursor theme through
XSETTINGS so GTK applications can read the selections from the X server.
Installed theme directories use mode `0755`
and regular theme files use mode `0644`; source checkout permissions are not
preserved.
At startup it links the bundled GTK3 `gtk.css` and `gtk-dark.css` into the
current user's `$XDG_CONFIG_HOME/gtk-3.0` (or `~/.config/gtk-3.0`). It also
links the GTK4 dark stylesheet and optional assets into `$XDG_CONFIG_HOME/gtk-4.0`.
On login, the session launcher copies the theme's libadwaita override to
`$XDG_CONFIG_HOME/gtk-4.0/gtk.css`, replacing any existing link without
following it and without creating a backup. A direct GalaxyShell start uses
a link as a fallback when no GTK4 stylesheet is already present.
The default `make` target downloads the bundled cursor, icon and GTK theme
repositories as needed; `sudo make install` does the same before installing.

## Run

```sh
./galaxy                            # normal start (DRM/GLES2 on a real seat)
WLR_BACKENDS=wayland ./galaxy      # nested inside another Wayland compositor
WLR_BACKENDS=headless WLR_RENDERER=pixman ./galaxy   # headless / CI
```

## Troubleshooting: "logged out a few seconds after login"

The DM (GDM/SDDM) reads *any* session-process exit as "session over" and
returns you to the greeter — so a compositor that crashes or fails to boot
shows up as an auto-logout seconds after login.  Two mechanisms catch it:

- **Every session leaves its story in
  `~/.local/state/galaxyshell/session.log`**: `Tools/galaxy-session`
  captures the compositor's stderr (the wlroots/libseat/EGL boot messages
  verbatim) plus start/end lines with the real exit status, and the
  compositor itself logs "session started"/"clean exit"/"crashed with
  signal N"/"FATAL: cannot start the Wayland display" there.
- **`galaxy-doctor`** (installed next to `galaxy`) collects that log plus
  the machine's side of the story into one report: missing runtime
  libraries (`ldd` — the classic "built fine, loader cannot start it"),
  logind session and seat state, `/dev/dri` nodes and GPU driver, the
  wlroots/wayland version stack, `XDG_RUNTIME_DIR`, and the journal
  commands that show the DM's side.  Run it from a TTY (Ctrl+Alt+F3)
  after a bounce:

```sh
galaxy-doctor                 # checks /usr/bin/galaxy
galaxy-doctor ~/galaxyshell/galaxy   # a dev-tree binary
```

Degraded starts are logged and kept alive for direct/development runs: if
the seat does not appear within the retry window the shell uses a real
*headless* backend (wlroots 0.18 has no API to attach headless outputs to
the running multi-backend — the shell re-execs itself once with
`GALAXY_FORCE_HEADLESS=1`); the same applies to a missing renderer,
allocator or output. The `galaxy-session` launcher sets
`GALAXY_SESSION=1`, which disables that fallback so a real login fails
back to the display manager instead of leaving the user with a blank
headless session. `GALAXY_NO_REEXEC=1` also disables re-exec for debugging,
and a crash always re-raises the signal after logging it, so core dumps
still work:

```sh
ulimit -c unlimited     # then reproduce the logout and gdb the core
GALAXY_NO_REEXEC=1 galaxy   # watch the real failure happen live
```

### "Galaxy-Session (x11)": a nested X11 backend is not the session

A DM that starts the session with the *greeter's* `DISPLAY` exported (LightDM
does) makes the compositor pick the nested X11 backend whenever the DRM seat
is not instantly free — typically right after a crashed session.  A nested
run looks broken: a 1024x768 galaxy window on the physical screen (the
backend's default), stale repaints, no frost.  The session entry
(`Tools/galaxy-session`) therefore unsets `DISPLAY` next to
`WAYLAND_DISPLAY`: a GalaxyShell session is native Wayland, XWayland gives
legacy apps their own display, and the shell re-exports `DISPLAY` for
children once XWayland is up.  Running `galaxy` by hand inside an existing
X desktop remains supported for development — the shell then resizes the
nested X window to the whole host screen and requests EWMH fullscreen
(best-effort).

## Configuration

GalaxyShell reads INI-style config from the XDG locations —
`/etc/xdg/galaxyshell/galaxy.conf` first, then
`~/.config/galaxyshell/galaxy.conf` (the user file wins).  See
`galaxy.conf.example` for every key with documentation.

**Every setting below is editable live in the Settings GUI** — Super+S or
the "GalaxyShell Settings" application (`Tools/galaxy-settings`, launched by
its .desktop entry).  Changes apply immediately; *Save* persists them to the
user's galaxy.conf, preserving everything else in the file; *Reset* restores
factory values.

| Key | Default | Meaning |
| --- | --- | --- |
| `[fonts] family` / `mono_family` / `size` | `DejaVu Sans` / `DejaVu Sans Mono` / `10` | UI fonts (any fontconfig names) |
| `[material] blur` / `blur_strength` / `corner_radius` | `true` / `12` / `16` | frosted glass (scene readback + box blur), ONE blur strength and ONE veil level (the sheet's panel colour at ~0xb4) behind every glass surface, the frost clipped to each surface's own corner radius; blur radius 0..16 px, window corners 0..24 px |
| `[windows] titlebar_position` | `top` | window controls/title decoration: `top` or `left` |
| `[panel] height` / `fullscreen_show` / `alpha` | `36` / `true` / `70` | top panel height 28..56 px; keep the panel above fullscreen windows (i3-style) or let fullscreen cover it (`false` = lower GPU, panel hidden); glass-bar background translucency 0..100 % over the sheet's `PAL_PANEL` colour (0 = opaque bar; frosted by the compositor when `[material] blur` is on; 70 ≈ the unified veil level) |
| `[icons] theme` / `size` | `hicolor` / `24` | icon theme (Icon Theme Specification) and launcher icon size |
| `[taskbar] icon_size` | `44` | dock icon size, 35..100 px (hover capped at 100) |
| `[tiling] inner_gap` / `outer_gap` | `8` / `8` | space between tiled windows and around the tiled work area, 0..40 px |
| `[wallpaper] mode` / `color` | `tech` / `#28323f` | static `tech`, `nebula`, `gradient`, `solid` or `image` backdrop + its flat color |
| `[wallpaper] aurora` / `stars` | `true` / `170` | static aurora curtains and star count 0..400 |
| `[animation] enabled` / `genie_ms` / `genie_bands` / `fade_ms` | `true` / `280` / `48` / `200` | master switch, genie duration 120..600 ms, bands 16..256, window open and close duration 60..600 ms |
| `[compositor] fps_cap` / `shadows` | `0` / `true` | repaint cap (0 = display rate), soft shadows (the panel casts a minimal, square Material shadow) |
| `[windows] edge_snapping` | `true` | snap dragged windows to half-screen edges or quarter-screen corners |
| `[keys]` | *(built-ins)* | rebind or disable supported shortcuts in `galaxy.conf` |
| `[notifications] dnd` | `false` | suppress notification popups while continuing to record history |
| `[clock] date_format` / `time_format` | `%a %d` / `%H:%M` | strftime formats (use `%l:%M %p` for 12-hour) |
| `[panel] status_style` | `module` | right-segment status modules: `module` chips or `powerline` chevron segments (the workspace indicator is always pills) |
| `[clock] calendar` | `true` | clock click opens the month calendar (false: the full-date popup) |
| `[wallpaper] image` / `fit` | — / `cover` | `mode = image` user picture + `cover`/`contain`/`fill`/`tile` |
| `[notifications] show_applet` / `dnd` | `true` / `false` | notification-center chip visibility / do-not-disturb |
| `[keyboard] show_applet` | `true` | keyboard-layout indicator (hidden on single-layout keymaps) |
| `[rules] <class>` | — | per-window rule at manage time: `workspace N`, `floating`, `sticky`, `size WxH` |
| `[session] lock_minutes` / `blank_minutes` | `10` / `15` | idle lock / blank timeouts in minutes (0 = off); the lock itself needs PAM (`unix_chkpwd`) |
| `[applets] sysmon` / `audio` / `battery` | `true` | panel applet visibility |
| `[audio] step` | `5` | volume step for the applet's wheel, 1..20 % |
| `[workspaces] names` / `tiling` | *(built-ins)* | comma lists: six names, per-workspace tiling defaults |

The single top panel stays above managed application windows. The usable
window area starts below the panel, so windows cannot overlap it. The
bar is a full-bleed, square-cornered strip (never rounded) that casts only
a minimal Material shadow — a tight few-pixel falloff below it, like a
Material app bar lifting off the content scrolling underneath.

### Animation

Every effect below is frame-rate independent — it is driven by the time
that actually passed, not by a frame count — and `[animation] enabled =
false` turns all of them off (windows then appear and disappear at once).

- **Open**: a window that maps fades in over `fade_ms` while it grows from
  94% to 100% of its size on a back-out curve.  The curve crosses its final
  size 37% of the way in, peaks 0.6% above it at 58% and settles back, so a
  new window *lands* with a small pop instead of merely finishing.
- **Close**: before a frame is destroyed the window manager asks the
  compositor for a copy of the rectangle it occupied in the last painted
  frame (`compositor_fade_out()`).  That copy stays in the window's stacking
  slot, eases to transparent on an in-out cubic curve and shrinks to 96% on
  an out-cubic curve, then is dropped.  A window that is minimized, hidden,
  mid-genie or handed to another parent gets no copy.  Before this
  existed a closing window vanished between two frames.
- **Dock and OSD motion**: the magnification of dock icons, the dock's
  slide when a window stops covering it and the travel of OSD bubbles run on
  a critically damped spring (`anim_spring()` in `Common/anim.c`).  A
  spring keeps its velocity when the pointer retargets an icon mid-motion,
  so the icons swell and relax instead of stepping; being critically damped
  it never swings past its target, which it reaches to within a pixel in
  about 1.5 × its response time: 0.30 s for a dock icon, 0.45 s for the
  dock slide, 0.38 s for an OSD bubble (computed with the shell's own step
  and settle rule; the same at 24, 60 and 144 frames per second).
- **Genie**: the minimize / restore warp runs on an out-cubic curve, so it
  is visibly under way in the first frames (the earlier symmetric ease
  covered 0.4% of its distance in the first tenth of the time).
- **Panel**: the hover glow and the popover slide keep the exponential
  glide, which suits a short, start-fast move.

`make check-anim` runs `Tests/anim-test.c`: 36 numerical checks of the
curves and of the spring — settling, no overshoot when critically damped,
the same path at 24, 60, 120 and 144 frames per second, retargeting
mid-flight, and a 5-second frame.

### Performance

The compositor is a wlroots scene graph (`wlr_scene`): every shell surface
and every client buffer is a node in one tree, damage-tracked and presented
by wlroots on the output's frame clock — GLES2 when a GPU is present,
pixman otherwise. Shell UI canvases are Cairo ARGB32 images wrapped as
custom `wlr_buffer`s (zero-copy), so a repaint uploads straight pixels
and no window contents are copied into client memory during the live
render path.

The GTK-CSD transparency contract carries over on Wayland: any pixel a
client leaves transparent — the CSD shadow margins of Electron/GTK
windows, plain unpainted padding — is composited over the frame's own
backing, so transparent client padding reads as shell surface instead of
letting the desktop bleed through the decoration; the backing follows
every animation (pop-in, move snapshots, fades, genie warps) with the
same rect, alpha and radius as the window itself.

Frosted surfaces blur with a CPU box-blur chain: the compositor reads
back the scene region under the surface (excluding the surface itself),
downsamples it progressively, and blits the blurred result under the
glass. On a desktop (panel/dock/launcher over a static wallpaper) this
matches the original dual-Kawase look at a fraction of the code; GPU
shader blur is a future item.

## Features

- **Session services over D-Bus**: power and session actions
  (suspend, hibernate, power-off, reboot, log out) go through logind's
  `org.freedesktop.login1.Manager` with the async systemctl commands as
  the transparent fallback; the battery applet prefers UPower's
  DisplayDevice feed (PropertiesChanged pushes) with the sysfs scan as
  fallback. A fullscreen screen lock (PAM via `unix_chkpwd`) holds the
  keyboard and pointer grabs until authentication succeeds — shown by
  the `[keys] lock` binding, the idle timer (`[session] lock_minutes` /
  `blank_minutes`), `galaxyctl lock`, and logind's `PrepareForSleep`
  (lock-on-suspend, with a delay sleep inhibitor). A native polkit
  authentication agent (`Common/polkit.c`) registers
  `org.freedesktop.PolicyKit1.AuthenticationAgent` and answers
  `BeginAuthentication` with a themed password card fed to
  `polkit-agent-helper-1`.
- **Scriptable remote control with events**: `org.galaxyshell.Control`
  on the session bus (galaxyctl) opens the launcher and Settings,
  switches workspaces, locks, suspends, powers off, toggles DND, reads
  the state (workspace, windows, DND, locked, battery) and reloads the
  config; external bars and scripts subscribe to its
  `WorkspaceChanged`, `LockChanged` and `ShellChanged` signals instead
  of polling.
- **Gruvbox theme and Material surfaces**: fixed Gruvbox dark shell
  palettes, configurable fonts, rounded corners, and coordinated surface and
  text colors. Panel and window decorations are solid and opaque by
  default; the dock and launcher blur their backdrops in composited
  mode, and `[panel] alpha` turns the top bar itself into a translucent
  glass gradient that the compositor can frost. The panel repaints
  only its changed regions (bounded dirty-rectangle clipping), not the
  whole bar, on every second's data tick.
- **macOS-style window decorations**: shell-owned rounded frames with a
  matching solid background and edge, centered title, and a persistent app
  icon. The titlebar can be placed at the top or along the left edge; left
  mode stacks close, minimize, maximize, and the rotated title vertically.
  Controls show their glyphs on hover, and app content is clipped to the
  rounded frame.
- **Stable client geometry**: application content is anchored to the managed
  frame interior. Client move requests cannot displace content independently,
  and move/resize drags use live compositor geometry plus stable move snapshots
  to avoid flicker and stale frames.
- **Window management and stacking**: raise-on-focus, title-bar drags, edge
  and Super+drag resize, edge and keyboard snapping to halves or quarters,
  double-click maximize, master/stack tiling, configurable named workspaces,
  focus cycling, Alt-Tab, fullscreen (per-output), per-window opacity and
  rebindable shortcuts. Sticky windows (Super+P) live on every workspace;
  show-desktop (Super+D) minimizes everything and restores exactly what it
  hid. Per-window rules in `[rules]` assign workspace / floating / sticky /
  size by app_id or XWayland WM_CLASS. xdg-shell clients speak xdg-shell
  (with foreign-toplevel-management for bars and pagers); XWayland clients
  keep their ICCCM contract (WM_DELETE, WM_TAKE_FOCUS, size hints).
  Non-dock app windows are decorated regardless of client decoration hints.
  A fullscreen window — whether it asks by protocol, gets Super+F, or maps
  fullscreen already set, as video players and games do — covers the whole
  screen with neither a border nor a corner radius.  When the top panel
  stays above the fullscreen window (i3-style, `[panel] fullscreen_show`),
  set it to `false` to let a fullscreen window cover the panel completely.
- **Robust by design**: a client that dies mid-conversation (its
  Wayland connection drops, its XWayland window vanishes) is unmanaged
  automatically from the destroy signal; children are reaped, never
  zombie.
- **Compiz-style minimize/restore genie**: the window funnels into its dock
  button through smoothly scaled bands (configurable count and duration)
  on an out-cubic curve that is under way from the first frame, and
  restores in reverse. Requires the compositor.
- **Enhanced compositor animation**: alpha fade-ins, a timed pop-in scale
  on window map that overshoots and settles, a close fade-out with a slight
  zoom from a snapshot of the window's last painted pixels (see
  *Animation*), soft shadows, frosted blur, rounded antialiased corners, and
  an optional repaint-rate cap.
- **Client-side decoration transparency, with forced internal window
  decoration** — the shell composites client buffers with real alpha
  (the wlroots scene blends ARGB buffers under the frame's backing), so
  gtk.css `border-radius` on GTK app windows and menus (nm-applet,
  pasystray, ...) renders with real alpha corners instead of black
  squares. Decoration policy is unified-desktop: the shell forces
  its OWN Material frame (title strip, traffic lights, borders, rounded
  corners, shadow) on every non-dock toplevel — non-overridable, NO CSD:
  a client's decoration hint never lifts the shell chrome, headerbar apps
  render their content inside the shell frame. Menu item hover highlights
  carry a matching corner radius (GTK never clips children to the
  parent's `border-radius`), so the first/last item's hover background
  stays inside the rounded corner instead of poking out of it.
- **CSD content geometry — the app fills the frame** — a client that
  draws its own shadow (VS Code/Electron, GTK-CSD windows) sizes its
  window to *content + shadow margins*; the shell frames the **content**:
  the configured content area exactly fills the frame interior, its
  shadow margins hanging outside the interior (they never paint over —
  or steal clicks from — the shell's title bar and borders), size hints
  are honored from every configure request, and the frame geometry
  contract is the same inset model the WM always used. The decoration
  policy is unchanged — the insets are a geometry contract, not a
  decoration request.
- **Static galaxy wallpaper**: the default Gruvbox technical line-art
  wallpaper, or a procedural nebula / plain gradient / solid color.
  The galaxy mode adds two static aurora curtains and a static starfield of up
  to 400 stars. All wallpaper settings are live-configurable, and the
  Settings "Backdrop" row switches between the built-in backdrops with
  one click (its four chips stack onto a second line, so they always
  render even in the half-width Settings column).
- **macOS-inspired floating dock**: centered icons, launcher button, running
  indicators, spring-driven subpixel hover magnification, intellihide, click to
  focus / minimize / restore, automatic height, and grouped app buttons.
  Repeated clicks cycle through grouped windows; hovering shows clickable
  window thumbnails. Dock icons are clipped and painted into one buffered
  frame for clean edges. Right-click a running desktop application to pin it
  persistently; right-click a pinned item to remove it. Pins are stored in the
  user's XDG config; pinned items use their desktop-entry icon, while
  unpinned running windows use the client's own icon (XWayland
  `_NET_WM_ICON` readback) with the matched desktop-entry icon as
  fallback. Window matching uses `StartupWMClass` and app_id/WM_CLASS,
  not the mutable title.
- **Top panel — two segments, no collisions**: the bar is laid out as
  left (launcher button, workspace pills — always rounded chips, evenly
  spaced at the same 8 px gap the layout uses between applets) and
  right (status group) segments, each packed into its own box with a
  guaranteed gap between boxes.  The layout engine measures every applet
  first and then assigns positions, so segments can never overlap no
  matter how wide the content grows.  When the two boxes do not fit the
  screen, the innermost
  applets of the wider side collapse into a **system-tray-style overflow
  popover** — a glass strip that slides out below the bar with eased
  (frame-rate independent) animation, fully interactive (clicks and the
  audio applet's wheel), dismissed by clicking anywhere outside.  The
  XEmbed tray itself is pinned to the bar and capped at 200 px, like a
  real tray.  Applet positions glide to their new places whenever the
  content changes (tray icon docks, pill widens, applet hidden in
  Settings) instead of snapping. Tray applets run under supervision: one
  that crashes or fails to start is restarted after a delay that doubles
  from 1 s to 30 s, one that exits cleanly after at least 10 s of life is
  taken for a deliberate quit and stays closed, and each one is started
  with a clean descriptor table so it cannot keep the shell's X connection
  and session bus open. The tray area is kept above the bar, so
  `nm-applet` and `pasystray` neither vanish nor get buried.
  Clicking a StatusNotifierItem that publishes a menu (pasystray does)
  opens that menu natively, drawn by the shell with its pages and
  sub-pages, instead of calling methods the item does not have, which used
  to crash the shell and end the session; a double click is two clicks on
  that item and never reaches the session menu. When the optional GTK3
  helper is available (`galaxy-sni-menu`, built whenever pkg-config finds
  gtk+-3.0 — the shell itself never links GTK; looked up next to the
  shell's own executable — installed or in the build tree — through the
  `GALAXY_SNI_GTK_HELPER` override, or on PATH), such a menu is delegated
  to it instead and shown as a real GtkMenu, so its fonts, checkmarks,
  radio groups and icon sizes come from the active GTK theme — exactly
  what nm-applet and pasystray would show themselves. The helper picks
  the menu's visual explicitly (RGBA only under a running compositing
  manager, the opaque system visual otherwise), so a popover can never
  show up with a black background. Without the helper
  the shell's own drawn menu opens as before. Status applets:
  **sysmon** (CPU/RAM from /proc, click for details),
  **audio** (volume across PulseAudio, PipeWire and plain ALSA — auto-detected
  between `pactl` and `amixer`; the speaker toggles mute, `pasystray` provides
  the graphical mixer from its tray icon, and the wheel steps volume; queried
  asynchronously so a slow helper can never stall a frame),
  **battery** (capacity capsule from sysfs, click for the estimate) —
  plus the XEmbed system tray (GalaxyShell starts NetworkManager's
  `nm-applet` and `pasystray` when installed, exposing their native network
  and audio menus; when another display already has an instance, GalaxyShell
  isolates the new instance's session bus so it can dock here) and
  the clock/date popup (12/24 h) or the month calendar, plus the
  notification-center applet (bell chip): the recent history and a
  do-not-disturb toggle in one popup, and a keyboard-layout badge
  that cycles XKB groups on click.
- **Session menu**: a pinned panel dropdown provides Sleep, Log out, and
  Shut down. Logout and shutdown ask for confirmation; requests run
  asynchronously and report command failures in the OSD.
- **Settings GUI**: a table-driven window over the whole live config —
  toggles, steppers and choice chips, applied the instant they change,
  persisted on demand. Open with Super+S or the galaxyshell-settings
  application. The standalone opener talks to the shell over the
  `org.galaxyshell.Control` D-Bus interface (the same guaranteed-delivery
  channel galaxyctl uses), so it works no matter what owns
  the keyboard focus — and exits with a clear message when the shell
  is not running. `galaxy-settings --launcher` opens the app launcher
  the same way, for scripts.
- **Application launcher and icons**: Super+Space opens a fuzzy-search
  launcher for `.desktop` apps in the system and user application folders,
  with arrow-key navigation and a row for arbitrary shell commands.
  Icon lookup follows freedesktop.org themes with hicolor fallback; PNG,
  XPM and SVG are supported (SVG uses optional GdkPixbuf). App icons come
  from the selected `.desktop` entry on a uniform rounded tile; XDG
  user/system priority and hidden duplicate entries are respected. Missing
  icons fall back to the client's own icon readback or letter tiles.
  Rofi-style matching,
  frecency ranking, desktop actions, a calculator, unit conversion and
  web-search shortcuts are available in the same launcher.
  `Terminal=true` entries use `x-terminal-emulator -e`.
- **OSD and reusable controls**: workspace and Alt-Tab pills,
  notifications, and full-date clock popup. `Components/` provides Gruvbox-
  themed Material buttons, toggles, steppers, choice groups, single-choice
  selects, and editable comboboxes; the Settings GUI uses these shared
  controls.
- **Desktop notifications**: GalaxyShell owns
  `org.freedesktop.Notifications` on the session D-Bus. Its OSD supports
  notification icons, action buttons, urgency styling, replacement and
  stacking, markup, and recent in-memory history. Do Not Disturb suppresses
  popups without dropping notifications from history. Do not run a second
  notification daemon in the same session; only one service can own this
  standard bus name.
- **freedesktop.org compliance**: the XEmbed system tray (through
  XWayland), StatusNotifierItem, the Icon Theme and Desktop Entry
  specifications, XDG config/data dirs, and an install target that lays
  out the Settings and Screenshot application entries.

## Key bindings (Super = Mod4)

| Binding | Action |
| --- | --- |
| Super+Space / Super+Return | launcher (Esc closes) |
| **Super+S** | **Settings GUI** (Esc closes) |
| Super+Tab / Super+Shift+Tab | alt-tab (release Super to commit) |
| Super+1 … 6 | switch workspace (Shift sends window there) |
| Super+T | toggle tiling on this workspace |
| Super+J / Super+K | cycle focus |
| Super+H / Super+L | master ratio − / + |
| Super+Q / Super+C | close window |
| Super+I | minimize to the taskbar (genie warp; click the button or re-map to restore) |
| Super+F / Super+M | fullscreen / maximize |
| Super+Left/Right/Up/Down | snap focused window to a screen half |
| Super+Ctrl+arrow / Super+Shift+arrow | snap focused window to a screen corner |
| Super+Alt+arrow | nudge a floating window |
| Super+Shift+Escape | quit (requests app closure; force-closes after 1.5 s) |
| drag titlebar / Super+drag on titlebar | move; borders or Super+right-drag resize; double-click title = maximize |

All supported shortcuts can be rebound or disabled in the `[keys]` section of
`galaxy.conf.example`. Workspace count, names and per-workspace tiling defaults
are configurable too.

## Testing

```sh
make test        # or: Tests/smoke.sh
bash Tests/production-smoke.sh   # the baremetal/session-level gate
make asan        # the same run under AddressSanitizer + UBSan + LeakSanitizer
make check-cairo # panel surfaces draw through Cairo only (no display needed)
make check-anim  # numerical checks of Common/anim.c (no display needed)
make check-comp  # the Components/ widget library: geometry, hit zones,
                 #   chip measurement, select/combobox flows (no display)
```

`make test` runs the shell on the **headless** wlroots backend
(`WLR_BACKENDS=headless WLR_RENDERER=pixman` — no DRM master, no Xvfb,
no display at all) inside a private `dbus-run-session`, drives it through
`galaxyctl` (the `org.galaxyshell.Control` IPC) and asserts every step:
the compositor boots and stays up, GetState answers, workspaces round-trip,
DND round-trips, the launcher opens and closes, and the **Screenshot**
IPC method returns a real PNG of the composited scene — decoded and
asserted non-blank with the panel band actually painted (the top rows must
use the panel's palette, not the wallpaper's). A final SIGTERM must shut
the compositor down gracefully. XWayland is intentionally absent in this
environment: the shell must boot without it (the XEmbed tray stays empty
until a display server exists). The old Xvfb/GUI-driving suite kept as
reference: `Tools/galaxy-test.c` was an X11 sample-client driver and is
not part of the Wayland smoke run.

`Tests/production-smoke.sh` is the layer *above* that: it proves what a
real login depends on. It boots the session exactly the way a display
manager does (through `Tools/galaxy-session`, with a minimal DM-like
environment and no inherited displays) and asserts: the session stays up
(no auto-logout), the Control IPC answers, the panel is painted in a
live screenshot, a DM `SIGTERM` logs out cleanly with `exit=0` recorded
in `session.log`, an `XDG_SESSION_TYPE=x11` login is refused with exit
77, a login whose seat never appears fails *visibly* (no invisible
headless re-exec — the `GALAXY_SESSION` policy), the nested-X11
development run still works under Xvfb, and a DESTDIR install ships
`wayland-sessions/galaxyshell.desktop` while removing the stale
`xsessions` entry. See `Docs/LOGIN-MANAGERS.md` for what each phase maps
to on Greetd/SDDM/GDM/LightDM. Its artifacts
(`Tests/artifacts-production/`) are the live captures
`Docs/Previews/` is regenerated from.

`make asan` rebuilds everything from scratch with `-fsanitize=address,
undefined -fno-omit-frame-pointer` and reruns the same suite underneath.
`make check-cairo` (panel surfaces draw through Cairo only, no display
needed) and `make check-anim` (numerical checks of `Common/anim.c`, no
display needed) still apply verbatim — the UI layer is exactly the code
that ran under X11.

`GalaxyShell Screenshot` is available in the app launcher after installation.
It captures the whole screen or active window (through the shell's own
composited readback — `galaxyctl screenshot FILE` is the scriptable form)
and saves PNGs under `$XDG_PICTURES_DIR` (or the configured XDG Pictures
directory, falling back to `~/Pictures`); it creates the directory when
needed and adds a numeric suffix rather than overwriting a screenshot from
the same day.

## Known limitations

- External layer-shell clients (bars and docks from other projects) are
  not adopted; v1 intentionally manages xdg-shell toplevels plus XWayland
  windows only.
- Frosted-glass blur is a CPU box-blur over the scene readback; on a
  mostly-static desktop it matches the original look, but a GPU shader
  path is future work.
- The screenshot path is the shell's internal IPC readback; an external
  `wlr-screencopy` client tool is not provided.
- DPMS blanking through wlr-output-power-management is not wired; the
  idle timers lock and blank through the shell's own surfaces.
- SVG rasterization uses the optional GdkPixbuf runtime and installed SVG
  loader.
- `Terminal=true` .desktop entries need an `x-terminal-emulator` on PATH;
  the audio applet needs `pactl` or `amixer` on PATH (it stays hidden
  otherwise).
- Session power actions use `systemctl`/`loginctl` asynchronously rather than
  native logind D-Bus integration for now.
- The dock stores pins as desktop-entry ids in
  `~/.config/galaxyshell/pinned-apps`; arbitrary shell commands cannot be
  pinned.

## Scripting and remote control

`galaxyctl` drives the running shell over `org.galaxyshell.Control` on the
session bus:

```sh
galaxyctl launcher
galaxyctl settings
galaxyctl ws 2
galaxyctl dnd on
galaxyctl state
galaxyctl history
galaxyctl reload
galaxyctl screenshot /tmp/desktop.png
```

`kill -HUP <pid>` also reloads `galaxy.conf` live. See
[`galaxy.conf.example`](galaxy.conf.example) for settings and shortcut options,
and [`Docs/BACKEND.md`](Docs/BACKEND.md) for the backend-neutral
event/surface interfaces.
