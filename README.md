# GalaxyShell — a Material, galaxy-themed X11 desktop shell in C23

Give your Linux desktop a focused, keyboard-driven workflow and a distinctive
Gruvbox look. **GalaxyShell** is a self-contained X11 desktop shell written in
C23: window manager, compositor, panel, dock, launcher and settings in one
process, without a GTK or Qt shell runtime. It combines familiar tiling and
workspaces with polished animations, useful built-in tools and a live-editable
desktop you can make your own.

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
- **A useful desktop out of the box:** a customizable panel, app dock,
  battery/audio/system status, modern and legacy system trays, notifications,
  and a screenshot app.
- **Built for responsive X11 sessions:** damage-driven GLX composition,
  frame-rate-independent motion, optional GPU blur and a software fallback
  for testing or systems where composition is disabled.

**Platform note:** GalaxyShell currently targets X11, not Wayland.
Multiple displays are supported through RandR: a panel applet shows
the connected outputs, and when a new monitor appears the shell asks
what to do with it (Mirror / Extend / Primary only, GNOME-style) and
applies the layout through xrandr — see [displays] in
galaxy.conf.example. Its normal composited mode requires a direct hardware
GLX driver with texture-from-pixmap, swap-control and XDamage support; see
[Known limitations](#known-limitations) before installing.

```
   Compositor/   XComposite-based compositor (runtime-loaded) + static galaxy wallpaper
   Window/       reparenting window manager: frames, tiling, EWMH/ICCCM, alt-tab
   Panel/        the top bar: window creation, glass background, applet layout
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
   Include/galaxy/  shared internal header (the module contract)
   Tools/        xshot (test screenshots), galaxy-screenshot (PNG capture),
                 galaxy-test (test clients + remote control), galaxy-settings
   Data/         freedesktop.org .desktop entries (X session, Settings, Screenshot)
   Tests/        smoke.sh — full Xvfb run with screenshot verification
```

The code is organized by desktop component, with shared interfaces under
`Include/galaxy/` and backend design notes in [`Docs/BACKEND.md`](Docs/BACKEND.md).

## Build

Requires Linux with an X11 session, a C23-capable compiler, pkg-config, and
development packages for
X11, Xrender, Xft, Xext, Xrandr, OpenGL, D-Bus, Cairo Xlib, PangoCairo and Fontconfig.
Install the matching development packages using your distribution's package
manager. `make check-deps` verifies the pkg-config modules, headers and
linkable libraries before compilation. Cairo draws the reusable controls and
procedural internal icons; the live compositor presentation path is GLX;
XRender remains for one-time server-side snapshots and static backing-pixmap
preparation.
Xcomposite / Xfixes / Xdamage / zlib are **not** required at build time: the
compositor dlopens `libXcomposite.so.1` and `libXfixes.so.3`, the icon loader
dlopens `libz.so.1`, and the audio applet dlopens nothing (it shells out to
`pactl` or `amixer` only when one exists).

```sh
git clone https://github.com/HolliShake/galaxy-shell.git
cd galaxy-shell
make check-deps
make
./galaxy
```

Run `./galaxy` from an X11 environment where GalaxyShell can become the window
manager. To install the X session and desktop entries under the default
`/usr/local` prefix, use `sudo make install`, then choose **GalaxyShell** from
your display manager's X11 session list. Use `PREFIX` and `DESTDIR` to customize
the install layout. `make` also builds utilities including `galaxyctl` and
`galaxy-screenshot`.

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
./galaxy                     # normal start (composited if COMPOSITE is available)
GALAXY_NO_COMPOSITE=1 ./galaxy # force the software path (server-side rendering)
```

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
| `[material] blur` / `blur_strength` / `corner_radius` | `false` / `12` / `16` | optional frosted glass (disabled by default for performance), radius 0..16 px, window corners 0..24 px |
| `[windows] titlebar_position` | `top` | window controls/title decoration: `top` or `left` |
| `[panel] height` / `fullscreen_show` / `alpha` | `36` / `true` / `0` | top panel height 28..56 px; keep the panel above fullscreen windows (i3-style) or let fullscreen cover it (`false` = lower GPU, panel hidden); glass-bar background translucency 0..100 % (0 = opaque bar; frosted by the compositor when `[material] blur` is on) |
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
| `[panel] ws_style` | `pill` | workspace indicator: `pill` chips or `powerline` chevron segments |
| `[panel] status_style` | `module` | right-segment status modules: `module` chips or `powerline` chevron segments |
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

The compositor is damage-tracked and GLX-based.  It redirects root
subwindows manually, acquires the XComposite overlay, and binds each
`XCompositeNameWindowPixmap` directly with
`GLX_EXT_texture_from_pixmap`.  XDamage controls when a new frame is
submitted; window pixmaps are renamed only on map/resize and no window
contents are copied into client memory during the live render path.
Textured quads are drawn onto the overlay and swapped through an active
GLX vsync interval.  Fullscreen clients are unredirected while active.

Because the X server composites a redirected client window into its
frame's offscreen pixmap with Src semantics, any pixel a client leaves
transparent — the CSD shadow margins of Electron/GTK windows, plain
unpainted padding — erases the frame's own surface in the texture.  The
compositor therefore paints an opaque Material surface backing (the same
color `frame_draw()` uses, the frame's exact rounded outline) under
every WM-framed window before blending its texture, so transparent
client padding reads as shell surface instead of letting the desktop
bleed through the decoration; the backing follows every animation
(pop-in, move snapshots, fades, genie warps) with the same rect, alpha
and radius as the window itself.

Normal startup fails if the GLX context is indirect, the renderer is
identified as llvmpipe/softpipe/software, texture-from-pixmap is
unavailable, vsync is unavailable, or XDamage is missing.  This prevents
silently falling back to a CPU-bound compositor.  `GALAXY_ALLOW_SOFTWARE_GL=1`
is reserved for the Xvfb smoke test.

Frosted surfaces use a dual-Kawase shader pipeline on the GPU.  The
current framebuffer region is captured into an RGBA8 texture, downsampled
through a persistent FBO chain with five-tap filters, then restored with
eight-tap upsample filters.  Textures and framebuffer objects are grown
and reused rather than allocated per frame; `GL_CLAMP_TO_EDGE`,
region-sized viewports, and scissored presentation avoid wraparound and
unnecessary pixels.  The blur path contains no `glReadPixels`, XImage
readback, or CPU pixel loop, and skips opaque 24-bit windows.

Measured on a 1280×800 software-rendered X server (one core's worth of
CPU; shell process + X server): idle desktop 69% → 30%, three tiled
clients 87% → 31%, a continuous window drag 101% → 32% — the drag no
longer saturates a core, which is what made the shell feel laggy.
Set `GALAXY_PERF_DEBUG=1` for a once-per-5 s stderr report of paints,
skips, damage events and per-section timings.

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
  focus cycling, Alt-Tab, fullscreen (per-monitor through
  `_NET_WM_FULLSCREEN_MONITORS`), per-window opacity and rebindable
  shortcuts. Sticky windows (`Super+P`, `_NET_WM_STATE_STICKY`) live on
  every workspace; show-desktop (`Super+D`, `_NET_SHOWING_DESKTOP`)
  minimizes everything and restores exactly what it hid. Per-window rules
  in `[rules]` assign workspace / floating / sticky / size by WM_CLASS. Implements ICCCM
  (WM_DELETE, WM_TAKE_FOCUS, WM_STATE, size hints) and EWMH client lists,
  desktop state and `_NET_SUPPORTING_WM_CHECK`. Non-dock app windows are
  decorated regardless of client decoration hints.  A fullscreen window —
  whether it asks by ClientMessage, gets Super+F, or maps with
  `_NET_WM_STATE_FULLSCREEN` already set, as video players and games do —
  covers the whole screen with neither a border nor a corner radius.  In
  composited mode the top panel stays above the fullscreen window
  (i3-style, `[panel] fullscreen_show`); set it to `false` to let a
  fullscreen window cover the panel completely and bypass composition
  (the lower-GPU unredirect fast path).
- **Robust by design**: a client that dies without the WM ever seeing its
  destruction notification is caught by the X error handler and unmanaged
  automatically; the harness (`--state`) tolerates dead windows; children
  are reaped, never zombie.
- **Compiz-style minimize/restore genie**: the window funnels into its dock
  button through smoothly scaled bands (configurable count and duration)
  on an out-cubic curve that is under way from the first frame, and
  restores in reverse. Requires the compositor.
- **Enhanced compositor animation**: alpha fade-ins, a timed pop-in scale
  on window map that overshoots and settles, a close fade-out with a slight
  zoom from a snapshot of the window's last painted pixels (see
  *Animation*), soft shadows, frosted blur, rounded antialiased corners, and
  an optional repaint-rate cap.
- **GTK CSD transparency, with forced internal window decoration** — the
  shell speaks the GTK client-side decoration contract
  (`_GTK_FRAME_EXTENTS` in `_NET_SUPPORTED`, plus the `_NET_WM_CM_S0` root
  property), so gtk.css `border-radius` on GTK app windows and menus
  (nm-applet, pasystray, ...) renders with real alpha corners instead of
  black squares. Decoration policy is unified-desktop: the shell forces
  its OWN Material frame (title strip, traffic lights, borders, rounded
  corners, shadow) on every non-dock toplevel — non-overridable, NO CSD:
  a client's `_GTK_FRAME_EXTENTS` declaration or MWM decorations=0 hint
  never lifts the shell chrome, headerbar apps render their content
  inside the shell frame, and the session exports `GTK_CSD=0` so plain
  GTK windows stay server-side decorated. Menu item hover highlights
  carry a matching corner radius (GTK never clips children to the
  parent's `border-radius`), so the first/last item's hover background
  stays inside the rounded corner instead of poking out of it. See
  [Docs/gtk-csd-alpha-corners.md](Docs/gtk-csd-alpha-corners.md).
- **CSD content geometry — the app fills the frame** — a client that
  draws its own shadow (VS Code/Electron, GTK-CSD windows) sizes its
  window to *content + shadow margins*; the shell reads the client's
  `_GTK_FRAME_EXTENTS` and frames the **content**: the client window is
  placed so its content area exactly fills the frame interior, its
  shadow margins hanging outside the interior under a
  `ShapeBounding` clip (they never paint over — or steal clicks from —
  the shell's title bar and borders). The frame's own
  `SubstructureRedirectMask` routes the client's self-resize requests
  through the WM (translated through the same inset model instead of
  being applied raw by the server), refused requests and frame moves
  get the ICCCM 4.1.5 synthetic `ConfigureNotify` (menus open at the
  right position after a move), size hints are re-read when a client
  rewrites `WM_NORMAL_HINTS`, and `_NET_FRAME_EXTENTS` is published per
  client. The decoration policy is unchanged — the insets are a
  geometry contract, not a decoration request.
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
  user's XDG config; pinned items use their desktop-entry icon, while unpinned
  running windows use `_NET_WM_ICON` with the matched desktop-entry icon as
  fallback. Window matching uses `StartupWMClass` and WM_CLASS, not the
  mutable title.
- **Top panel — three segments, no collisions**: the bar is laid out as
  left (launcher button, workspace pills — rounded chips or
  powerline chevron segments via `[panel] ws_style`), center (focused-window title)
  and right (status group) segments, each packed into its own box with a
  guaranteed gap between boxes.  The layout engine measures every applet
  first and then assigns positions, so segments can never overlap no
  matter how wide the content grows.  When the three boxes do not fit the
  screen the title truncates, then hides, and finally the innermost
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
  `_GALAXY_COMMAND` root ClientMessage (the same guaranteed-delivery
  channel pagers use for EWMH requests), so it works no matter what owns
  the keyboard focus — and exits with a clear message when no window
  manager is running. `galaxy-settings --launcher` opens the app launcher
  the same way, for scripts.
- **Application launcher and icons**: Super+Space opens a fuzzy-search
  launcher for `.desktop` apps in the system and user application folders,
  with arrow-key navigation and a row for arbitrary shell commands.
  Icon lookup follows freedesktop.org themes with hicolor fallback; PNG,
  XPM and SVG are supported (SVG uses optional GdkPixbuf). App icons come
  from the selected `.desktop` entry on a uniform rounded tile; XDG
  user/system priority and hidden duplicate entries are respected. Missing
  icons fall back to `_NET_WM_ICON` or letter tiles. Rofi-style matching,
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
- **freedesktop.org compliance**: EWMH and ICCCM support, the XEmbed system
  tray, the Icon Theme and Desktop Entry specifications, XDG config/data
  dirs, and an install target that lays out an X session entry
  (`Data/galaxyshell.desktop`) and the Settings application entry
  (`Data/galaxyshell-settings.desktop`).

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
make asan        # the same run under AddressSanitizer + UBSan + LeakSanitizer
make check-cairo # panel surfaces draw through Cairo only (no display needed)
make check-anim  # numerical checks of Common/anim.c (no display needed)
```

`make test` runs the shell inside Xvfb, drives it with `Tools/galaxy-test`
(sample clients with `_NET_WM_ICON`s, synthetic key presses, EWMH messages)
and captures screenshots into `Tests/artifacts/`: tiling, workspace
switch, launcher, filtered launcher, a **real external app** (a Tk window
launched through the launcher's "Run:" row, verified to be managed *and*
decorated), OSD bubbles, the taskbar with icon buttons, the minimize genie
caught mid-warp, the **Settings GUI opened by the standalone
galaxy-settings tool**, and the software fallback — plus a narrow-screen
(640 px) run for the three-segment layout: the overflow chevron must
really paint, its popover must open below the bar and toggle closed
again. The suite also verifies edge resizing, client-content anchoring,
left titlebar geometry, OSD body text, audio mute state, session actions,
notification actions, and dock/taskbar behavior. The tray is asserted with
two test items from `Tools/`: a plain StatusNotifierItem (`sni-test`) must
paint and receive `Activate` when clicked, and an item that publishes a
DBusMenu (`sni-menu-test`, what pasystray and nm-applet do) must get the
shell's own menu on a click while the shell never calls the `Activate` it
does not have; a double click on it may activate no row and must leave the
session commands alone. The main lifecycle assertions are:
`_NET_CLIENT_LIST` must grow from 3 to 4 clients after launch and shrink
back after Super+Q (external apps open, get managed and close cleanly), the
genie step must leave exactly one window iconic while all three stay
managed, the settings frame must differ substantially from the frame
before it (the dialog really paints), the narrow-screen chevron must be
found by a color scan, its popover must change the pixels below the bar,
the toggle must close it again, and the whole run must survive querying
a dead window.

`make asan` rebuilds everything from scratch with `-fsanitize=address,
undefined -fno-omit-frame-pointer` and reruns the same suite underneath.
One such run here reported **no memory errors and no undefined behavior**
(no AddressSanitizer or UBSan finding anywhere in the suite). LeakSanitizer
is quiet now as well: the shutdown path releases the process-wide
PangoCairo font map (it owned every loaded face and its fontconfig
patterns), resets cairo's static font-face cache, and `dbus_shutdown()`
runs after the last connection closes, and every test tool closes its X
display on each exit path. What remains at exit is a residue inside
libdbus itself — 7,955 bytes in 15 blocks for the composited run, 208
bytes for the 640 px run, none for the software fallback and none for the
tools — with no GalaxyShell frame in any of its stacks.

`Tools/xshot` dumps the root window to a PPM for quick manual checks.
`GalaxyShell Screenshot` is available in the app launcher after installation.
It captures the whole screen or active window and saves PNGs under
`$XDG_PICTURES_DIR` (or the configured XDG Pictures directory, falling back
to `~/Pictures`); it creates the directory when needed and adds a numeric
suffix rather than overwriting a screenshot from the same day.

## Known limitations

- Single monitor, fixed screen size at startup (refresh-rate changes are
  detected through RandR, but screen-size changes are not applied yet).
- The compositor submits frames only for XDamage, geometry changes, or
  active window animations.  A direct hardware GLX context,
  `GLX_EXT_texture_from_pixmap`, `GLX_EXT_swap_control`, and XDamage are
  mandatory.  The XRender/Cairo surface path remains available only when
  compositing is explicitly disabled for fallback/testing.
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
```

`kill -HUP <pid>` also reloads `galaxy.conf` live. See
[`galaxy.conf.example`](galaxy.conf.example) for settings and shortcut options,
and [`Docs/BACKEND.md`](Docs/BACKEND.md) for the backend-neutral
event/surface interfaces.
