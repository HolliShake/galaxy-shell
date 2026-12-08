# MEMORY.md — GalaxyShell implemented-feature inventory

This file is the project's long-term memory: a checklist of what is
already built and working, so future sessions never re-implement (or
worse, re-break) something that exists.  Everything listed here is
**verified by `make test`** unless marked otherwise.  Update this file
whenever a feature lands.

Last verified: 2026-12-08 — `make test` green (7 assertions incl. the
narrow-screen overflow run), `make asan` green (zero leaks, zero UB),
build clean under `-Wall -Wextra`.

## Window management (Window/)
- [x] Reparenting WM: frames, decorations, ICCCM (WM_DELETE,
      WM_TAKE_FOCUS, WM_STATE, size hints), focus-follows-mouse
- [x] EWMH: `_NET_SUPPORTED`, desktop count/names/current, client list
      + stacking, active window, workarea, allowed actions, per-client
      state; `_NET_SUPPORTING_WM_CHECK` (name: GalaxyShell)
- [x] External `_NET` client messages: desktop switch, activate, close,
      move-to-desktop, fullscreen/maximize state changes
- [x] **`_GALAXY_COMMAND` private root ClientMessage protocol** (fixed
      2026-12-08): cmd 0 = toggle Settings GUI, 1 = toggle launcher —
      the guaranteed-delivery channel `tools/galaxy-settings` uses.
      Root ClientMessages MUST be sent with a non-empty event mask the
      WM selected on root (`SubstructureNotifyMask`); an empty mask
      delivers to nobody (this exact bug shipped in the first
      galaxy-settings, which also tried a synthetic Super+S keypress
      that never reached the WM's passive grabs on real desktops)
- [x] Key grabs tolerate lock modifiers (fixed 2026-12-08): every
      binding is grabbed for all 8 combinations of Caps/Num/ScrollLock —
      before, Super+S died the moment NumLock was on
- [x] Six named workspaces, master/stack tiling, Super+H/L ratio,
      Super+T toggle, alt-tab, fullscreen/maximize, nudging, urgent
- [x] Minimize/restore genie (compositor warp into the dock button)
- [x] Crash recovery: adopting pre-existing windows at startup;
      **silently-dead clients self-heal** (BadWindow from the X error
      handler queues the id; the main loop unmanages the ghost)

## Panel & applets (Panel/, Applets/)
- [x] **Three-segment layout engine** (added 2026-12-08): left / center /
      right segments packed into non-overlapping boxes (SEG_GAP 24 px);
      measure-then-place — every applet has a width() hook, layout
      assigns exact positions, so segments can never collide (the old
      hardcoded sw-430/360/270/170 anchors are gone)
- [x] **Overflow popover** (Panel/popover.c): when the bar does not fit,
      the title truncates → hides, then the innermost applets of the
      wider side move into a system-tray-style glass strip that slides
      out below the bar; menu-style pointer grab dismisses on outside
      click; applets inside stay fully interactive (click + wheel).
      ButtonRelease is ignored — the release of the opening click
      arrives above the strip and would instantly dismiss it
- [x] **Smooth animation**: applet x positions glide to layout targets
      (anim_exp_approach τ=110 ms, driven by panel_tick in the main
      loop); the popover slides out from behind the raised panel
      (τ=90 ms); the tray host window glides with its slot
- [x] The tray is pinned (never overflows) and capped at 200 px;
      icon dock/undock re-triggers panel_update via tray_relayout
      (tray_layout itself never calls panel_update — no recursion)
- [x] Chevron chip is the only solid PRIMARY (orange) chip on the bar
      — the affordance AND what the smoke test scans for
- [x] Top panel (height configurable 28..56, live), click/wheel routing
- [x] Pinned session-menu applet: Sleep, confirmed Log out and Shut down
- [x] Applets: logo/launcher, workspace pills, title, **sysmon (CPU +
      RAM from /proc)**, **audio (pactl→amixer, speaker=mute,
      pasystray tray menu, wheel=volume)**, **battery (sysfs uevent)**, XEmbed tray
      (starts nm-applet and pasystray when available), clock (configurable strftime
      formats, 12/24 h)
- [x] Each status applet hides via its `[applets]` key (width() reports
      0); each opens a detail OSD bubble on click

## Taskbar (Taskbar/)
- [x] Floating intellihide dock: hover magnification (eased), running
      dots, click-to-focus/minimize/restore, letter-tile icon fallback
- [x] `_NET_WM_ICON` loading with aspect-preserving scaling

## Compositor (Compositor/)
- [x] Manual-redirect XComposite compositor (runtime dlopen), rounded
      antialiased corners, soft shadows (toggle), frosted blur, fades
- [x] **Pop-in map animation** (0.94→1.0 scale + fade, shared curve)
- [x] **Ghost fade-out on unmap** (pixel snapshot before the window
      vanishes)
- [x] Genie warp with configurable duration/bands, in-out cubic ease
- [x] FPS cap (0=auto), refresh-rate detection via RandR
- [x] Software fallback path (GALAXY_NO_COMPOSITE=1): root background,
      square windows, no blur — all features degrade, none break

## Wallpaper (Compositor/wallpaper.c)
- [x] Modes: nebula / gradient / solid(#rrggbb), aurora curtains,
      twinkling starfield (0..400), **shooting stars**; live reapply

## Launcher (Launcher/)
- [x] .desktop scan (XDG data dirs), fuzzy filter, themed icons
      (freedesktop Icon Theme Spec: PNG/XPM/SVG), arrow navigation,
      Run: row for arbitrary commands, Terminal=true support

## Settings GUI (Settings/) — NEW this round
- [x] Table-driven in-shell config window (21 rows, 7 sections):
      toggles, steppers, choice chips; two-column layout that adapts
      to short screens
- [x] Live apply: values go into the config store; cached readers
      (frame radius, dock icons, blur, panel height, fps) re-read on
      the bumped generation; hooks repaint/re-derive
- [x] Persistence: Save rewrites ~/.config/galaxyshell/galaxy.conf
      preserving unrelated lines/comments; atomic .tmp+rename; Reset
      restores factory values for managed keys
- [x] Opened by Super+S or `tools/galaxy-settings` (the .desktop entry);
      the opener sends a `_GALAXY_COMMAND` root ClientMessage, checks
      that a WM is running first, and `--launcher` opens the launcher
- [x] Smoke test asserts the dialog really paints (center-region pixel
      diff of the frame before/after opening)

## Common (Common/)
- [x] XDG config layering + **live set/touch/foreach API** (config.c)
- [x] Theme engine (Gruvbox dark/light) with live reapply (theme.c)
- [x] **anim.c**: shared easing curves (smoothstep, cubic in/out,
      out-back, elastic, exp-approach)
- [x] **syspoll.c**: async command runner watched by the main select()
- [x] Icon theme engine (zlib dlopen for PNG, optional GdkPixbuf SVG)
- [x] Detached double-fork spawn, SIGCHLD auto-reap, error traps

## Infrastructure
- [x] One process, one X connection, one event loop; select() watches
      the X socket + syspoll pipes
- [x] `make` / `make test` (Xvfb smoke at 1280×800 + 640×480 narrow run,
      13 screenshots, 7 assertions) / `make asan` (ASan+UBSan+LSan,
      clean) / `make install` (freedesktop layout: xsessions +
      applications + xdg config)
- [x] Tools: xshot (PPM), galaxy-test (remote control + test clients),
      galaxy-settings (`_GALAXY_COMMAND` opener + WM diagnostics)
- [x] freedesktop.org compliance: EWMH, ICCCM, XEmbed tray, Icon Theme
      Spec, Desktop Entry Spec (data/*.desktop), XDG dirs

## Known limitations (not bugs — design scope)
- Single monitor; screen-size changes are not applied live (refresh
  rate is).  Blur, rounded corners, genie and pop-in apply in
  composited mode only.  SVG icons need the optional GdkPixbuf.
  Audio applet needs pactl or amixer on PATH (otherwise it stays
  hidden).
