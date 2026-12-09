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
      WM_TAKE_FOCUS, WM_STATE, size hints), click-to-focus windows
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

## StatusNotifierItem tray (Applets/sni.c + tools/sni-test.c)
- [x] Owns org.kde.StatusNotifierWatcher + host registration on the
      session bus; name-based and path-based RegisterStatusNotifierItem
- [x] Async GetAll property reads (Id/Title/Status/IconPixmap/ToolTip)
      with generation tickets; NewIcon/NewStatus/NewToolTip/NameOwnerChanged
      tracking; Activate/SecondaryActivate/ContextMenu/Scroll routing
- [x] Merged into the XEmbed tray module layout (sni_count/sni_paint
      extend the same host window)
- [x] **libdbus gotcha that cost a day**: a test client MUST NOT call
      dbus_connection_dispatch() when it serves method calls by popping
      them — dispatch runs the built-in default handler, which
      auto-replies UnknownMethod and CONSUMES the call before pop ever
      sees it; also close_container(parent, sub) not (sub, sub), and
      never open_container() a basic type

## Backend seam (Backend/, include/galaxy/backend.h, docs/BACKEND.md)
- [x] GalaxyEvent translation in dispatch() (main.c): the backend
      translates every native event; shell_dispatch() routes the
      neutral events to the UI layer first, wm_dispatch() only sees
      what it did not consume
- [x] All shell surfaces created through backend_surface_create()
      (glass override-redirect windows); lifecycle ops map/unmap/raise/
      move/configure/destroy/input-region; UI modules use
      GalaxyPointerEvent/GalaxyKeyEvent (keysym + unicode resolved by
      the backend), never X event structs
- [x] Backend vtable: outputs (XRRGetMonitors), lock-tolerant key
      grabs (all 8 lock states), keyboard/pointer grabs, window list,
      workspaces, idle (XScreenSaver dlopen), lock (stub, section 4)

## Freedesktop Notifications, complete (Common/notifications.c)
- [x] Actions render as bubble buttons -> ActionInvoked; urgency
      low/normal/critical with distinct outline colors and default
      timeouts (critical never auto-expires); image-data/image-path/
      app_icon icons; replace-id; NotificationClosed reasons 1/2/3;
      capabilities: body, body-markup, actions, icon-static
- [x] Markup subset sanitized to <b>/<i>/<u> (links render underlined
      — Pango has no <a> tag); history ring (20) + [notifications] dnd
      with a Settings toggle row
- [x] OSD bubbles: urgency borders, icons, action buttons recorded as
      hit rects; a grown bubble MUST restack (restack_msgs) or it
      overlaps its neighbor and steals clicks

## WM section 7 (Window/, Compositor/)
- [x] Per-window opacity: _NET_WM_WINDOW_OPACITY read at manage +
      PropertyNotify, multiplied into the compositor fade at paint
- [x] wm_snap(): 8 half/quarter zones; Super+arrows snap halves,
      ctrl/shift variants quarters, nudges moved to Super+Alt;
      edge tiling on drag release ([windows] edge_snapping)
- [x] Configurable keybindings: [keys] action = "super+ctrl+left"
      combos (keysym names are CASE SENSITIVE in XStringToKeysym —
      parse with case fallbacks); workspace count [workspaces] count
      (1..12, ws_count replaces GALAXY_WS_COUNT at runtime)

## Launcher section 8 (Launcher/launcher.c)
- [x] Frecency ranking persisted in $XDG_CACHE_HOME/galaxyshell/
      frecency (count / (1+hours)^1.25); desktop-entry Actions= parse
      and run (Ctrl+1..3 on a selected row); calculator row (manual
      recursive-descent parser, no strtod/locale traps) and web-search
      row (launcher.search_url)

## IPC section 9 (Common/ipc.c + tools/galaxyctl)
- [x] org.galaxyshell.Control on the session bus: OpenLauncher,
      OpenSettings, SwitchWorkspace, SetDnd, GetState, ReloadConfig;
      galaxyctl CLI; SIGHUP reloads galaxy.conf live (theme, wallpaper,
      panel, dock)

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
- [x] Theme engine (fixed Gruvbox dark) with live reapply (theme.c)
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
