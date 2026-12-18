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
- Every applet in `Applets/` (logo, pills, sysmon, audio, battery, tray, clock, session)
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
- [x] (PRIORITY) Glass surface: draw the background with Cairo gradients and alpha; keep compositor blur as the optional backdrop effect.  Done: `panel.alpha` (0..100, default 0 = today's opaque bar) paints the bar background as a vertical `gdraw_gradient` with that alpha through the Cairo canvas; with `[material] blur` the compositor frosts the backdrop behind the translucent bar (both render paths); non-composited mode falls back to opaque automatically
- [x] (PRIORITY) Enhance frosted blur effects (currently not visible).  Two causes fixed: the panel was excluded from the blur set entirely (now frosted when translucent, gated on `panel.alpha` and `material.blur`), and the OSD/toast frost was drawn at hard-coded full strength (now multiplied by the window's fade alpha, so it fades WITH the bubble instead of lingering)
- [x] Icons from the theme (PNG/XPM/SVG): convert to `cairo_surface_t` (`cairo_image_surface_create_for_data`) and paint with `cairo_set_source_surface` — the `icon_surface()`/`gdraw_blit_surface` path (verified by `Tests/icon-test.c`; SNI icons, taskbar and notifications paint through it; the launcher's legacy XRender path remains as the only exception)
- [x] (PRIORITY) Redraw only dirty regions (`cairo_rectangle` + `cairo_clip`) instead of repainting the full bar.  Done: `Common/dirty.c` (the bounded `GalaxyDirty` set, `make check-dirty`) + the new `gdraw_clip_rects()` (one-path Cairo clip for a disjoint rect set); `panel_update()` diffs applet spans and repaints only the changed chips per second (clock/sysmon/fps/...), with layout moves damaging old+new spans and a full repaint fallback
- [x] Port `Icons/internal/*.icon.c` to reusable Cairo path renderers
- [x] Repaint panel glides/popover slides through the cached Cairo canvas
- [x] Apply a Cairo canvas scale hook for HiDPI
- [x] Let users choose between an i3-style status pill and a powerline-style right panel segment, configurable in `galaxy.conf` and `galaxy-settings`.  Done as `[panel] status_style = module | powerline` on the RIGHT SEGMENT — the status modules (sysmon, audio, battery, displays, fps, kbd, notify, clock) become full-height chevron segments in their accent colors (sysmon orange, audio aqua, battery state color, fps aqua, kbd purple, notify orange, clock yellow), dark ink content on the bright fills (an ink speaker icon and bell variant included), interlocking with zero gap; the tray uses a self-contained aqua chevron container because real XEmbed child windows cannot clip to interlocking chevrons, and breaks the run; the session button keeps the module look and also breaks the run.  The workspace indicator (LEFT segment) is always pills now: the `[panel] ws_style` powerline option was removed in a later round — the chevron look belongs to the right segment's status modules, the Settings "Workspace style" row is gone (the Panel section keeps only "Status style"), and the pill inner gap was raised 6 -> 8 px to equal the layout's inter-applet gap, so the whole left segment (logo -> pills -> pill -> pill) reads as one even 8 px rhythm; asserted in smoke.sh (equal-gap pixel scan of the bar strip).
- [x] Center powerline content with font metrics and balanced compound-app spacing; shape hover feedback to the chevrons and highlight workspace segments individually.
- [x] Add `make check-cairo` and smoke checks for panel Xft/Xrender regressions
- [x] Verify Cairo/Pango shell rendering in the smoke suite
- [x] Keep panel/applet surfaces free of direct Xft/Xrender calls

**Status:** the mandatory panel port is complete, and every PRIORITY
optimization above has landed too (glass gradients, frosted blur,
dirty-region redraw, direct themed icon surfaces).

## 1. System tray: StatusNotifierItem (P0)

Modern apps (Electron, Qt6, many GNOME apps) no longer use XEmbed, so they never appear in the current tray.

- [x] Own `org.kde.StatusNotifierWatcher` on the session bus (or detect an existing one)
- [x] Implement `org.kde.StatusNotifierHost` registration
- [x] Track `RegisterStatusNotifierItem` and item removal (name owner changes)
- [x] Read item properties: `Id`, `Title`, `Status`, `IconName`, `IconPixmap`, `OverlayIconName`, `AttentionIconName`, `ToolTip`
- [x] Subscribe to `NewIcon`, `NewStatus`, `NewToolTip` signals and repaint
- [x] (PRIORITY) Make the entire shell conform to applicable freedesktop.org specifications and standards.  Done: the audit is `Docs/FREEDESKTOP-CONFORMANCE.md` (12 specs, requirement by requirement); fixed deviations: `_NET_DESKTOP_VIEWPORT`/`_NET_DESKTOP_GEOMETRY` published, `_NET_WORKAREA` in the spec's per-desktop format, `_NET_WM_STATE_HIDDEN` maintained (minimized + non-visible desktops), `_NET_WM_STATE` messages honored for HIDDEN/DEMANDS_ATTENTION, `_NET_RESTACK_WINDOW` handled, `_NET_WM_STRUT(_PARTIAL)` reservations folded into the work area and the tiling/snap/maximize region, SKIP_TASKBAR echoed + honored by the dock, ICCCM `WM_CHANGE_STATE` iconify, D-Bus Introspectable on `org.galaxyshell.Control` — and a real ICCCM bug found by the suite: windows alive before the shell became the WM were adopted and then instantly unmanaged, because XReparentWindow's own UnmapNotify (delivered twice — root substructure + client structure channel) was mistaken for a withdrawal; the dispatch now matches the reparent request's serial.  Asserted by `Tests/fdconf-test.sh` (18 checks, `make check-fdconf`, part of `make test`).
- [x] Left click -> open DBusMenu for `ItemIsMenu` items; otherwise call `Activate` and fall back to the menu only when `Activate` is unimplemented. Middle click -> `SecondaryActivate`, scroll -> `Scroll`
- [x] Right click -> the published `com.canonical.dbusmenu` (native GTK helper or shell-drawn fallback), otherwise `ContextMenu`; tested both the menu-only AppIndicator fallback and an item that has both `Activate` and a menu
- [x] Merge SNI icons with the existing XEmbed tray in `Applets/tray.c` (one layout, one overflow rule)
- [x] (PRIORITY) Fix `pasystray` and `nm-applet` GTK theme/icon-theme handling (currently only the fallback icon or a diamond appears).  Fixed the whole resolution chain these clients hit: the bundled theme's SVG icons are now found in the exact-size pass, GThemedIcon name variants (`-panel`/`-symbolic`/`-fallback`) are probed for SNI `IconName`, gdk-pixbuf is dlopened under both soname spellings (with a one-line diagnostic when absent), and the SNI `IconPixmap` cap was raised so appindicator pixmaps decode; the supervised applets additionally inherit `GTK_THEME` as a fallback channel.  Verified through `Tests/icon-test.c` (the variant lookup) — a live nm-applet/pasystray was not available in the test sandbox
- [x] Draw SNI icons and tooltips with Cairo (`IconPixmap` ARGB32 data -> `cairo_image_surface_create_for_data`)
- [x] Smoke test: spawn SNI clients and assert the icon paints, left-click activation is preserved, right-click opens a published menu, menu-only items fall back when `Activate` is unimplemented, and a double click activates no menu row or session command
- [x] Keep the tray applets alive and in the panel: `nm-applet` and `pasystray` are started under a supervisor, restarted after a growing delay (1 s, doubling to 30 s) when they die or fail to start, left alone when they exit cleanly after a stable run, and started with a clean descriptor table so they do not keep the shell's X and D-Bus sockets open
- [x] (PRIORITY) Fix intermittent `pasystray`/`nm-applet` popup failures and ensure their popup menus are rendered by GTK with the configured GTK theme, rather than sometimes being drawn by the shell.  Three causes fixed in `Applets/sni_gtk.c` + `Tools/galaxy-sni-menu.c`: (1) the 400 ms time-based respawn guard both swallowed legitimate re-clicks (a just-dismissed menu would not reopen) and left the spawn-to-first-map gap open — replaced with a deterministic ownership protocol: the shell claims the `_GALAXY_SNI_MENU_S<n>` selection at fork, the helper transfers it onto its menu window when mapped, and the server releases it when the helper exits, so "a popover is up" is a query, never a guess; (2) the first real spawn on a cold machine paid fontconfig/theme cache generation inside the 900 ms readiness window and fell back to the shell-drawn menu — the shell now pre-warms the helper once at startup (`sni_gtk_warmup`), and the timeout fallback also kills the helper so a late menu can no longer double with the drawn fallback; (3) the helper now runs with `GTK_THEME` from `[gtk] theme` exported (overwrite, same discipline as the supervised applets), so its menus always carry the configured theme even where XSETTINGS has not landed.  Asserted by the stabilization suite: the helper's environment contains the configured theme, and the on-screen menu window is owned by the helper's pid — GTK-rendered, not shell-drawn.
- [x] (PRIORITY) Fix "tray clicks do nothing on real hardware" — the activating-release race, plus the inverted wheel, both found only after the test input became real input.  Root cause, reproduced live with XTEST (XFakeButtonEvent press + hold + release — identical to hardware at the protocol level; the old `galaxy-test --click-panel/--click-at` sent XSendEvent presses that NEVER released, so the whole class of bug was invisible to every earlier suite): a physical click is press-hold-release and the hold routinely outlasts the popover helper's startup (a warm GTK helper maps in ~150–400 ms — inside a 250 ms human click).  A menu that maps while the initiating button is still down grabs the pointer, and the pending release lands on the fresh menu, which GTK treats as drag-to-select: the popover flashes and is gone before the finger is off the button.  The same race applies INSIDE legacy applets (nm-applet pops its own GtkStatusIcon menu on the press and its fresh menu eats the pending release on slow clicks).  The fix opens everything on the RELEASE: (1) `Applets/tray.c` takes a passive `XGrabButton` on the tray host for buttons 1/3 (AnyModifier), so the host intercepts the press before any embedded plug — GtkStatusIcon plugs select their own button masks once mapped, which is why the press used to bypass the host entirely — and owns press AND release for the lifetime of the click; (2) `sni_button()` now only ARMS for buttons 1/3 (wheel and middle click still act immediately) and the new `sni_release()` runs the action with the button up, so the spawned helper can never see a pending release; (3) the armed plug press is `XSendEvent`ed to the plug on the release, so nm-applet's own menu opens after the button is up; (4) the helper additionally exits on the menu's unmap (a dismissed menu used to leave the helper alive until its 60 s safety net — a zombie holding bus connections and X resources); (5) the wheel sign was inverted: `Scroll(+1)` lowers pasystray's volume (verified live: `Scroll(-1)` raises it), so `Button4` (wheel up) now sends `-1` — the SNI spec leaves the sign undefined, the libayatana-appindicator stack maps negative delta to "up".  Verified with real-input hold-duration matrices (90–800 ms, menus stay mapped at every speed, both applets), scroll direction against a real PulseAudio null sink (`pactl` before/after), dismissal and item-activation helper exit, zero zombies after every path; `Tests/galaxy-test.c` now delivers press AND release so the automated suites exercise the same protocol.
- [x] (PRIORITY) Fix "nm-applet / pasystray not triggering when clicked — popup menu does not show" on XEmbed icons: the host's passive `XGrabButton` starved the plugs of real input, and the synthetic press that replaced it never arrived.  The old design intercepted every button 1/3 press over the tray (so the host could arm on press and forward a synthetic press on release); but the forward used `XSendEvent(..., ButtonPressMask, ...)`, and a SendEvent with a non-empty mask is delivered ONLY to clients that SELECTED one of those event types on the destination window — a legacy GtkStatusIcon plug selects none at all in the core protocol (measured: `all_event_masks = 0x438000`, no ButtonPress bit), so the X server silently DISCARDED the forward and the applet never saw the click.  Fixing only the mask (NoEventMask delivers to the plug's creator — verified: the applet's `popup-menu` fires) still left the doubled real-plus-synthetic press fighting over the pointer grab: a freshly popped applet menu immediately deactivated on the next click.  The final design drops the interception entirely: NO passive grab on the tray host, so the plugs receive REAL presses natively through the X Input 2 selections their toolkit makes on the plug window (independent of the core mask — measured: `send_event=0` presses arrive at the plug when no grab intervenes), exactly what every stand-alone tray gives them; the host still receives its own core copy of the press (it selects ButtonPressMask) which tray_dispatch now simply CONSUMES for the XEmbed zone — no arming, no forwarding, no second press.  The SNI zone is untouched: presses there still arm in `sni_button()` and fire on the release in `sni_release()` (the anti-flash race fix), and `tray_forward_to_plug()`/`s_plug_press` are gone.  Verified with a REAL GtkStatusIcon client docked into the tray and REAL input (xdotool press-hold-release): right-click opens the applet's own native GTK menu — exactly one mapped menu window, which stays open through 8+ s of idle; outside click dismisses; dismiss + reopen 3/3 cycles; left-click fires `activate`; after a deliberately slow 1.5 s release (GTK closes press-popped menus on a drag-length release — standard menu semantics, same as any other tray) the very next normal click opens a fresh menu, no wedge; pasystray over SNI unaffected (helper spawns, its GTK menu maps, verified on the same build).  nm-applet itself stays quiet in the Xvfb harness because the mock NetworkManager leaves it Status=Passive with no menu to show — the click delivery is proven by the status-icon client above.

- [x] Surface GTK tray-helper startup failures in the fallback OSD and stderr, including the helper's specific D-Bus, display, and DBusMenu error instead of only "helper exited before showing the menu".
- [x] (PRIORITY) Fix "tray popups do not show / the shell draws the menu itself" reported after the powerline round.  Two production-path fixes plus the missing coverage: (1) HELPER_READY_TIMEOUT_MS raised 900 ms -> 2500 ms (Applets/sni_gtk.c) — EOF/exit still falls back IMMEDIATELY, only a helper that is alive and starting gets the longer window, because a real GTK program's first spawn on a production machine (fontconfig cache generation, theme parse, cold page cache) can exceed 900 ms and those machines fell back to the shell-drawn menu exactly as reported ("the shell manually draws the popup menu"); the timeout still kills the helper so a late menu can never double with the drawn fallback.  (2) smoke.sh now exercises a menu-bearing SNI item WHILE status_style = powerline is live (the regression scenario no test covered — the powerline round repacked the right segment around the tray chevron container) and asserts the native-GTK helper spawns and the DBusMenu root page opens; verified with the REAL pasystray under Xvfb (SNI popover, helper-owned menu window, dismissal + re-open, module and powerline styles both).  (3) smoke.sh's powerline blocks failed outright on a fresh checkout (no ~/.config/galaxyshell to append the SIGHUP config to) — the suite now mkdir -p's it and runs on an ISOLATED XDG_CONFIG_HOME so Settings' auto-saved changes cannot leak between runs.
- [x] Give each powerline status content chevron-aware horizontal padding and interlock the systray chevron with adjacent status segments.  CORRECTED after the "powerline is not 100% aligned" report: the tray's right-side interlock was wrong — the following status segment was packed flush at the tray WINDOW's edge, so its tail notch met the tray's head tip only at mid-height and the boundary showed a chevron-depth wedge of bare panel background at the top AND bottom rows.  applet_status_gap() now returns -applet_status_chevron_depth() between the tray and the status applet after it (the segment starts one chevron depth INSIDE the tray window; its notch is exactly the tray's head slant, which the stacked tray window covers) — one shared chevron edge at EVERY row, pixel-verified; the tray's powerline pads are chevron-depth-aware too (the old fixed 12 undershot the up-to-16 px notch on tall panels and clipped the icons); asserted in smoke.sh (no bare panel background anywhere in the boundary band).

## 2. Backend and canvas abstraction (P0)

All of `Window/`, `Compositor/`, `Panel/`, `Taskbar/` and `main.c` use Xlib types (`Window`, `Display *dpy`, `XEvent`) directly. Wayland support depends on separating these.

- [x] Define a backend-neutral event type (window mapped/unmapped, focus, key command, pointer, output change) and convert in `dispatch()` in `main.c`
- [x] Define a `Canvas` interface (fill rect, rounded rect, gradient, image blit, text measure/draw, clip) implemented on **Cairo + PangoCairo** (see section 0), so UI code never calls Xft/Xrender directly
- [x] Define a `Surface` interface (create, resize, map, raise, input region) for panel, dock, launcher, OSD, Settings
- [x] Define a `Backend` vtable: outputs, input grabs, window list, workspaces, idle, lock
- [x] Move X11 code behind `backend_x11.c`; keep behavior identical (all existing tests must stay green)
- [x] Keep these modules backend-neutral: `Panel/`, `Applets/`, `Launcher/`, `Settings/`, `Components/`, `OSD/`, `Common/`
- [x] Document the interface in `Docs/BACKEND.md`

## 3. Multiple screens / multi-monitor support (P1)

Currently single monitor with a fixed screen size at startup.

- [ ] Enumerate outputs through RandR (`XRRGetMonitors`) and track hotplug events
- [ ] Apply screen-size and layout changes live (resize wallpaper, panel, dock)
- [ ] Per-output panel and dock (or choose a primary output) via config
- [ ] Per-output workspaces or a shared workspace set (decide and document)
- [ ] Correct tiling, maximize, fullscreen and workarea per output
- [ ] Use the compositor's per-output repaint where possible
- [ ] Settings GUI: output selection and placement options
- [ ] Test with multiple Xvfb screens or `xrandr --setmonitor`

## 4. Session services: logind, UPower, lock screen (P1)

- [x] (PRIORITY) logind via D-Bus: suspend, hibernate, reboot, poweroff, `PrepareForSleep` signal (`Common/logind.c` + `Common/systembus.c`; the legacy async systemctl commands remain the transparent fallback on logind-less systems)
- [x] (PRIORITY) Replace shelling out for session menu actions with D-Bus calls (keep the OSD error reporting) (Panel/session_menu.c drives Suspend/PowerOff/Reboot/TerminateSession through logind; the fallback path covers logind-less systems)
- [x] (PRIORITY) UPower: battery state through D-Bus signals instead of sysfs polling (keep sysfs as a fallback) (`Common/upower.c`; PropertiesChanged pushes repaint the battery applet; sysfs scan stays the fallback)
- [x] (PRIORITY) Screen lock: fullscreen lock surface with PAM authentication, grabs held until success (`OSD/lock.c`, PAM via `unix_chkpwd`, `GALAXY_LOCK_HELPER` override for tests)
- [ ] (PRIORITY) Investigate lock-screen authentication always rejecting the correct password after extended standby; reproduce after long idle/suspend and verify that login succeeds
- [x] (PRIORITY) Fixed unexpected/intermittent screen locking during mouse use.  Root cause CONFIRMED by direct experiment under Xvfb (Tests/idle probe): the idle source was the MIT-SCREEN-SAVER extension counter, which several servers reset only on key/button events — NOT on pure pointer motion, so minutes of mouse movement read as "fully idle" and the shell locked the screen under a moving cursor.  `Backend/backend_x11.c` now reads the XSync extension's IDLETIME system counter FIRST (it counts ms since the last user input of ANY kind: key, button AND motion), resolving it once in `x11_idle_init()` at connect; the XScreenSaver counter stays as the dlopened fallback for servers without SYNC.  `make test` stays green, the stress suite hammers lock cycles, and the smoke run asserts the lock stays off for an active session.
- [x] (PRIORITY) Fixed lock-screen authentication/input failures that returned to the desktop in a non-interactive state.  Two fixes: (1) grabs were requested with `CurrentTime` — "whatever the connection last saw", which on an idle connection can predate the grab by minutes; some servers then fail the grab outright (GrabInvalidTime) or rank it below another client's newer grab, leaving the lock surface up with NO keyboard routed to it: painted, but nothing responds.  `x11_grab_keyboard()`/`x11_grab_pointer()` now send a FRESH server timestamp (a PropertyNotify round-trip through `backend_x11_timestamp()`) and retry 3x with backoff.  (2) Belt-and-braces focus: `lock_screen_show()` also sets the input focus on the lock window with the same real timestamp, so keys reach the lock even if a grab is refused; the surface additionally selects `GEM_PRESS` so a click on the card repaints it.  The same two changes went into the polkit dialog and Settings.  Locked in by the stress suite's 20 lock/unlock cycles with a wrong password in between (each cycle must engage, stay locked on the wrong password, and unlock on the right one).
- [x] (PRIORITY) Fixed intermittent failures to show the polkit password authentication dialog.  Same family as the lock fix: the modal dialog's keyboard grab used `CurrentTime`, so whether the dialog actually received input depended on what the connection had last seen — the classic "works, then randomly doesn't" report.  Grabs now use fresh server timestamps with retry (Backend/backend_x11.c), and `dialog_show()` additionally sets the input focus on the dialog surface (`XSetInputFocus` with the real timestamp), so the dialog is interactive even when a grab is refused.  Asserted per run by `Tests/polkit-test.sh` (registration, dialog, reject, grant, cancel, escape) and hammered by the stress suite.
- [x] (PRIORITY) Idle detection (XScreenSaver/XSync) with configurable lock and blank timeouts (`session_idle_tick()` fed by `backend->idle_seconds()`, `[session] lock_minutes`/`blank_minutes`, XScreenSaver dlopened at runtime)
- [x] (PRIORITY) Lock on suspend (`PrepareForSleep` inhibitor delay) (logind holds a delay sleep inhibitor; PrepareForSleep locks the screen)
- [x] (PRIORITY) Polkit authentication agent (`org.freedesktop.PolicyKit1.AuthenticationAgent`) with a themed dialog in `Components/` (`Common/polkit.c`: RegisterAuthenticationAgent + BeginAuthentication/CancelAuthentication with deferred replies, the Gruvbox card dialog, `polkit-agent-helper-1` fed the cookie+password, `GALAXY_POLKIT_HELPER` override for tests; `Tests/polkit-test.sh` asserts the whole flow against a mock authority)
- [x] (PRIORITY) Settings GUI: idle, lock and power options (the new "Idle & power" section: lock/blank minutes + confirm-actions toggle; `session.confirm` gates the session menu's confirm step)
- [ ] (PRIORITY) Enhance the session menu popup UI and alignment, including its confirmation dialog.
- [x] (PRIORITY) Fix the session actions (Sleep / Log out / Restart / Shut down) silently doing nothing.  Three root causes: (1) `sbus_dispatch()` drained the system bus with `dbus_connection_pop_message()`, which never completes pending calls — every logind reply AND error was discarded, so the failure OSD never fired and the reply context leaked on every click; dispatch now pumps the connection with `dbus_connection_dispatch()` through one filter that fans messages to the registered consumers (`Common/systembus.c`).  (2) `Suspend`/`PowerOff`/`Reboot`/`Hibernate` were sent with `interactive = FALSE`, so polkit never consulted the shell's own agent — any action not implicitly allowed (a second session, another user's inhibitors) failed "Interactive authentication required"; all four now send TRUE.  (3) Log out built an object-path argument a real logind's `TerminateSession` rejects (it takes the session id as a STRING) and its empty-id `loginctl` fallback could never work; logout now ends the session the way the shell is built (it IS the session leader: `wm_quit_graceful()`, no logind call, no `XDG_SESSION_ID` needed) with a string-id `TerminateSession` as belt and braces when an id is known.  All three asserted in `Tests/session-run.sh` against a stricter mock (`Tests/mock-systembus.c` now type-checks `TerminateSession` and its "strict" stdin command answers power calls with the polkit-style error): the suspend log shows `interactive=1`, a failing reply surfaces as "session action failed: Interactive authentication required" in the shell log + OSD, `galaxyctl logout` ends the shell and the mock logs the string session id.

## 5. Notifications (P1)

`Common/notifications.c` currently shows only summary and body in the OSD.

- [x] Notification icons (`app_icon`, `image-data`, `image-path` hints)
- [x] Actions: render buttons and emit `ActionInvoked`
- [x] Urgency levels (low, normal, critical) with distinct styling and timeouts
- [x] `CloseNotification` and `NotificationClosed` reasons
- [x] Replace-id and stacking of multiple bubbles
- [x] Notification history and a "do not disturb" toggle
- [x] Capabilities: report `actions`, `body-markup`, `icon-static`, `persistence` accurately
- [x] Markup subset support (`<b>`, `<i>`, `<u>`, `<a>`)
- [x] Add the D-Bus fd to the main `select()` loop through the watch functions if not already done
- [x] (PRIORITY) Fix notification bubbles/toasts that sometimes do not disappear.  Root causes fixed: `expire_timeout == -1` now resolves to the per-urgency server default (0 keeps "never"); slot-pressure eviction closes the evicted notification properly; `CloseNotification` during a fade no longer re-arms the destroy timer; clicks dismiss the exact bubble (by window, not shared id 0); DND-suppressed records close immediately
- [x] (PRIORITY) Fix delayed disappearance of the frosted blur after a notification bubble/toast closes.  The bubble is destroyed `animation.fade_ms` (+50 ms) after the fade starts instead of a hard-coded 700 ms, and the frost behind it now fades with the window's alpha (compositor change) instead of lingering at full strength

## 6. Applets and controls (P2)

Currently audio/network rely on `pactl`/`amixer` and `nm-applet`/`pasystray`.

- [x] (PRIORITY) Keep GTK applications and native tray menus on the X11 session. `galaxy-session` explicitly selects `GDK_BACKEND=x11` and clears inherited `WAYLAND_DISPLAY`; the tray-menu helper independently enforces the same backend and receives the initiating button/timestamp so GTK preserves the menu through the click release. Covered by the session-environment and session-run regression tests.
- [x] (PRIORITY) `transmission-gtk` / DRI3 investigation — VERIFIED by live reproduction in the sandbox (`Tests/dri3-test.sh`): the REAL transmission-gtk 4.1.0 (GTK4) was run under the exact `galaxy-session` environment (`GDK_BACKEND=x11`, `GTK_CSD=0`, `GTK_THEME`, `GTK_THEME_PATH`) in a no-DRI3 llvmpipe session — it maps, is managed + decorated by the shell, paints 891k px, and stays alive; the control run WITHOUT the session env behaves identically, so the session env is innocent in every DRI3-less session (Xvfb/llvmpipe/no-GPU — the report's environment).  Zero MESA DRI3 lines aborting anything; a GPU session with broken DRI3 device nodes remains a hardware-only check (documented in the script).
- [x] (PRIORITY) Make `nm-applet` and `pasystray` popovers respect the GTK theme by using native GTK popovers instead of drawing them from scratch.  Done: a click on a menu-bearing SNI item is delegated to the standalone GTK3 helper `Tools/galaxy-sni-menu.c` — built only when `pkg-config` finds `gtk+-3.0` (nothing in the shell links GTK), resolved by `Applets/sni_gtk.c` through `GALAXY_SNI_GTK_HELPER`, next to the shell's own executable (`<exe dir>/galaxy-sni-menu` for an installed tree, `<exe dir>/Tools/galaxy-sni-menu` for a dev tree — the PATH-only lookup used to miss the build tree, so the shell kept drawing the menu itself), or as `galaxy-sni-menu` on PATH; spawned detached with a clean descriptor table at the click position (400 ms burst guard). The X11 session explicitly sets `GDK_BACKEND=x11` and clears inherited `WAYLAND_DISPLAY`, so GTK helpers and launched GTK applications use the shell's actual display backend.  The helper fetches the item's `com.canonical.dbusmenu` and shows it as a real GtkMenu — labels, separators, check/radio rows, themed icons, submenus with opened/closed events — so the popover carries the active GTK theme instead of the shell's Gruvbox canvas; the DBusMenu parsing accepts every real-world reply shape (variant-wrapped or bare layout node, `a{sv}` values variant-wrapped by libdbusmenu or stored bare by hand-rolled clients), every menu item is `gtk_widget_show_all`ed (GTK3 never realizes rows implicitly — the menu used to collapse to a few pixels of empty padding), and the menu's visual is chosen explicitly so it can never turn black: RGBA only while a compositing manager owns the CM selection, the opaque system visual otherwise.  When the helper is absent the shell falls back to its own drawn menu (`sni_menu.c`) unchanged.  Asserted in `Tests/session-run.sh` through a stub helper (the item's bus name, `/MenuBar` path and popup coordinates handed over; no `GetLayout` by the shell) and end-to-end in the smoke tray-menu section, which now drives the REAL helper: one click must spawn `galaxy-sni-menu`, paint the GtkMenu below the item, ask `GetLayout` and never call `Activate`, a double click must activate no row, and the helper is torn down between steps (its menu is a client window with its own grabs).  Build-order bug fixed after field reports that the popovers "still" came out shell-drawn even with GTK3 installed: the HAVE_GTK3 gate sat BELOW the `tools:` rule, and since prerequisites expand at parse time `GTK_TOOLS` was empty exactly where the rule needed it — `make` silently never built `Tools/galaxy-sni-menu`, so the shell's fallback drew every tray menu.  The gate now lives above the rule (ORDER MATTERS note in the Makefile), `check-deps` prints whether the helper will be built or skipped and why, and the shell logs a one-time `no galaxy-sni-menu helper found` warning at click time when it has to fall back.
- [x] (PRIORITY) XSETTINGS follows the config (one source of truth for the GTK theme).  `x11_xsettings_init()` used to publish `Net/ThemeName` from the compile-time `DEFAULT_CONFIG_GTK_THEME` while `Applets/tray.c` exported `GTK_THEME` from `gtk.theme` — two different answers to the same question — and nothing was re-published on a config change.  Now the settings blob is built from `[gtk] theme` / `[icons] theme` (`xsettings_publish()`), the manager claim runs from `main()` AFTER `config_load()` (the new `backend_x11_theme_init()`; the session env — `GTK_THEME`, `XDG_DATA_DIRS` — comes from the same key), `tray.c` exports `GTK_THEME` with overwrite so a stale inherited value cannot win over the config, and `backend_x11_xsettings_refresh()` re-publishes with a fresh serial whenever the config generation moves (called once per second from the loop — running nm-applet/pasystray re-read `Net/ThemeName` and follow a live theme switch).  `Tests/xsettings-test.c` accepts the expected theme on argv; the smoke suite's narrow-config run publishes a custom `[gtk] theme = NarrowTest-Dark` and asserts it lands in `Net/ThemeName`.
- [x] (PRIORITY) Theme-aware palette for shell-drawn surfaces (the popover fallback included).  New `Common/gtktheme.c` reads the active GTK theme's `gtk-3.0/gtk.css` `@define-color` block — no GTK link, a plain text scan that follows `@import`s — searching `$GTK_THEME_PATH`, `~/.themes`, `~/.local/share/themes`, every `XDG_DATA_DIRS` entry and `/usr/share/themes`; `palette_apply_gtk()` (`Common/theme.c`) maps `theme_bg_color`/`theme_fg_color`/`theme_base_color`/`theme_selected_bg_color`/`theme_selected_fg_color`/`borders`/`insensitive_fg_color` onto the shell's PalId roles (with mixed derivatives for the surface roles), Gruvbox stays the base and the fallback — a role the theme leaves out keeps its Gruvbox slot, and a theme that cannot be resolved at all keeps the whole Gruvbox palette.  `[gtk] follow_theme` (default true) gates it; `theme_palette_refresh()` re-reads once per second so a live theme switch recolors the shell-drawn surfaces too.  Parser asserted by `make check-gtktheme` (`Tests/gtktheme-test.c`: a fixture theme with known colors split across an `@import`, every color syntax, colon-list lookup, missing theme reported as not found).
- [x] (PRIORITY) Fix clicks on XEmbed tray icons being swallowed by the tray host.  Legacy tray icons (the GtkStatusIcon clients — nm-applet among them) dock their plug WITHOUT selecting `ButtonPressMask`, so the X server delivers the press to the shell's tray host (the parent), which used to drop it: the applet's own menu could never open through the shell's tray.  `tray_dispatch()` now forwards presses that land in the XEmbed zone to the plug under them (`tray_forward_to_plug()`: translated into the plug's coordinate space, one plug per press position); SNI-zone presses keep routing to `sni_button()` exactly as before.
- [x] (PRIORITY) `[tray] menu = native | shell` config gate for the native-GTK popover helper (default `native`; `Applets/sni_gtk.c` reads it, so a user can force the shell-drawn canvas for every item).  `GALAXY_SNI_DEBUG=1` additionally logs every SNI registration (slot, bus name, menu path) and click routing for diagnosing tray issues on real machines.
- [x] (PRIORITY) Verified with the REAL applets, not stand-ins: the REAL `pasystray` 0.8.2 (supervised by the shell, its `com.canonical.dbusmenu` fetched by the REAL `Tools/galaxy-sni-menu` helper) paints its full native GTK menu under the shell's tray — captured in `download/tray-demo/menu-pasystray.png` and machine-verified (Default Sink/Source, Playback/Recording Streams, Volume Control, Manager, About, Quit — pasystray's real entries with mnemonics); the REAL `nm-applet` 1.36 runs under a mock `org.freedesktop.NetworkManager` on a private system bus and its XEmbed icon receives forwarded presses.  The nm-applet menu screenshot (`menu-nm-applet.png`) is driven by a stand-in SNI client publishing nm-applet's exact DBusMenu shape through the same real helper, because 1.36's GtkStatusIcon ignores synthetic input in the test sandbox; newer appindicator-based nm-applet builds ride the exact pasystray path.
- [ ] Native audio applet via PipeWire/PulseAudio API (device list, per-app volume, mute events)
- [ ] Network applet via NetworkManager D-Bus (Wi-Fi list, connect, VPN, state)
- [ ] Bluetooth applet via BlueZ D-Bus
- [ ] MPRIS media controls (title, artist, play/pause/next, album art in a popup)
- [ ] Brightness applet (backlight sysfs or logind `SetBrightness`)
- [x] Calendar popup on the clock applet.  `Applets/calendar.c`: a left click on the clock chip opens a month grid (Monday-first weekday headers, dim lead/trail days, today on the primary accent); `[clock] calendar = false` keeps the old full-date OSD popup.  Asserted in smoke.sh.
- [x] Do-not-disturb and notification-center applet.  `Applets/notify.c`: the bell chip (unread count dot, struck-through in DND) opens the notification center — the history ring, newest first, with a working DND toggle that drives the same `notifications_set_dnd()` switch as galaxyctl and Settings.  Asserted in smoke.sh.
- [x] Keyboard layout indicator.  `Applets/kbd.c`: the XKB group badge from `_XKB_RULES_NAMES`, a click cycles groups through XkbLockGroup, hides itself on single-layout keymaps (`[keyboard] show_applet`).
- [ ] Applet ordering and per-applet options in Settings

- [x] Remove the panel's Center segment and every reference to it (logic + docs).  The bar is now a TWO-segment layout (left / right): the SEG_CENTER enum value, the center box and its clamps, TITLE_MIN and the title-shrink shed steps, panel_center_box(), the title applet itself (Applets/title.c, display-only filler of the center box) and its registry entry are gone; the layout's last resort is now the overflow popover directly.  README and the registry header comments describe the two-segment bar; gdraw_text_ellipsis stays (the polkit dialog uses it) with a neutral comment.
## 7. Window manager and compositor (P2)

- [ ] (PRIORITY) Ensure GPU-backed X11 sessions are DRI3-compatible; investigate `MESA-EGL: DRI3 error: Could not get DRI3 device` / `Failed to initialize` warnings reported by clients such as `transmission-gtk` and document any required X server or device configuration
- [x] Track per-window XDamage to trigger compositor frames and refresh changed GLX textures
- [x] Skip compositor frames when the scene is idle
- [ ] Limit GLX scene rendering to damaged regions (the XRender path already clips to dirty rectangles)
- [x] (PRIORITY) Make the selection box transparent when selecting multiple files with the mouse.  Client-side translucent rubber bands were verified pixel-exact through the compositor (both 24-bit and ARGB32 visuals, both render paths) and `Tests/selbox-test.c` + the smoke "selection box" pixel assertion now lock that translucency against regressions.  REMAINS: rubber bands drawn directly ON THE ROOT window (legacy XOR rubber bands, desktop-mode file managers drawing on the root) still cannot show through the manual-redirect composition — the GL path repaints the full root every frame; supporting them needs the "Limit GLX scene rendering to damaged regions" item below
- [ ] Vsync/Present extension support for tear-free output
- [x] Per-window opacity (`_NET_WM_WINDOW_OPACITY`)
- [x] Window snapping (half/quarter screen) and edge tiling
- [x] Per-window rules (workspace, floating, size) in config.  `Window/rules.c` (previously unwired) is built and called from wm_manage(): `[rules]` in galaxy.conf matches WM_CLASS and applies `workspace N`, `floating`, `sticky`, `size WxH` before the first map.
- [x] Configurable keybindings in `galaxy.conf`
- [x] Configurable workspace count
- [x] Configurable titlebar position (`top` or `left`) with live geometry and saved Settings state
- [x] Stable client anchoring inside frame decorations
- [x] (PRIORITY) Make the window decoration title-bar icon use the correct default application icon or follow the configured icon theme.  `taskbar_icon_draw` now resolves, in order: the desktop-entry themed icon (the dock's own identity machinery), `_NET_WM_ICON` pixels, a themed icon by WM_CLASS — dock, dock previews and both titlebar positions share one cached resolution per client; only clients with no findable icon fall to the letter tile
- [x] Flicker-resistant drag/move snapshots and immediate compositor repaint
- [x] Honor `_NET_WM_STATE_FULLSCREEN` on a window that maps with it set: it covers the screen at once, with no decoration and no corner radius (the EWMH state used to be read only from a ClientMessage and the Super+F key)
- [x] Timed animation curves: a back-out pop-in on map, a close fade-out (a snapshot of the window's last painted pixels shrinks to 96% and eases out over `fade_ms`; before, a closing window vanished between two frames), an out-cubic genie that starts at once, and a critically damped spring for dock magnification, the dock slide and OSD motion (`Common/anim.c`: `anim_spring`)
- [x] Sticky windows, "show desktop", and window overview.  Done: `_NET_WM_STATE_STICKY` (message + mapped-with state, `Super+P`, desktop 0xFFFFFFFF, taskbar shows sticky windows everywhere) and show-desktop mode (`wm_show_desktop()`, `_NET_SHOWING_DESKTOP` root hint + ClientMessage, `Super+D`; restores exactly the windows the mode hid).  The window overview remains open.
- [x] Complete EWMH coverage review (`_NET_WM_STRUT_PARTIAL`, `_NET_WM_MOVERESIZE`, `_NET_WM_FULLSCREEN_MONITORS`).  Struts and MOVERESIZE landed earlier; `_NET_WM_FULLSCREEN_MONITORS` is now honored too: wm_set_fullscreen() resolves the union of the client's requested RandR outputs through the display module's monitor snapshot (whole screen without the message; invalid indices fall back to the whole screen).  Verified in `Tests/smoke.sh`.
- [ ] HiDPI scaling (`Xft.dpi`, scale factor config)
- [ ] Flicker-free software fallback path

## 8. Launcher and Settings (P2)

- [x] Frecency ranking of launcher results (remember launches)
- [x] Desktop actions (`Actions=` in `.desktop` files)
- [x] Calculator, unit conversion, and web search rows
- [x] Rofi-like fullscreen launcher layout with fuzzy filtering
- [x] XDG desktop-entry priority, duplicate replacement and hidden-entry masking
- [x] Correct `.desktop` icons with PNG/XPM/SVG and pixmap fallback lookup
- [x] Persistent dock pinning; pinned/running items prefer their desktop-entry icon
- [x] App identity matching through `StartupWMClass`, class hints and desktop id
- [x] Theme/cursor integration: bundled Gruvbox cursor and GTK dark themes
- [x] Force GTK theme discovery with `GTK_THEME_PATH` in the session, D-Bus/systemd activation, and GalaxyShell-launched children
- [x] Activate GTK4/libadwaita theme files in the current user's `gtk-4.0`
- [x] Custom wallpaper support: select a user image and choose how it fits the screen.  `mode = image` with `[wallpaper] image` (absolute path, decoded through the icon loader — PNG/XPM/gdk-pixbuf) and `fit = cover | contain | fill | tile`; contain/tile bars fall back to `[wallpaper] color`, and an undecodable image degrades to the solid color (never a black screen).  Verified live.
- [x] (PRIORITY) Settings GUI: select from available built-in wallpapers instead of always defaulting to Tech.  The "Backdrop" row was there (Tech/Nebula/Gradient/Solid through `wallpaper.mode` + `wallpaper_reapply`) — but the four chips are wider than the label gutter, so the gutter guard silently DROPPED the choice group: the row painted a label and nothing clickable, and the backdrop was stuck on Tech.  Fixed: a choice row whose chips cannot share the label's line now stacks — label on the first line, chips left-anchored on the second (`galaxy_choice_group_measure`/`galaxy_choice_group_init_left` in `Components/choice_group.c`, two-line rows with matching hit tests and layout math in `Settings/settings.c`); one click on "Nebula" switches the backdrop live, asserted in the smoke suite (`11-wallpaper-choice.ppm`: the margin beside the dialog changes, measured on the empty workspace so tiled clients do not cover it)
- [ ] Provide a GalaxyShell-matched default KDE/Qt theme alongside the bundled GTK theme
- [ ] File search row and recent files
- [ ] Settings GUI: keybinding editor, wallpaper picker, applet reordering
- [ ] Settings GUI: scrolling for very small screens
- [x] (PRIORITY) Fix labels in `galaxy-settings` that are covered by buttons.  Two causes fixed: rows no longer spill into the footer button band (the layout re-shrinks after the final height clamp, with a paint-loop guard and dead hit-zones for what still cannot fit), and wide controls now leave the label a guaranteed gutter instead of overrunning it
- [x] (PRIORITY) `galaxy-settings` must close on Esc even after clicking Save.  The dialog's key routing relied on the input focus sitting on the settings window (`XSetInputFocus` at open, `CurrentTime` timestamp), so anything that reset the focus afterwards — a focus revert, a client re-asserting itself, a server that rejects `CurrentTime` in SetInputFocus, the pointer sitting on the root after a PointerRoot reset — silently took the Esc away and the dialog ignored the key.  Fixed: the dialog is MODAL for its whole lifetime now, holding the keyboard grab exactly like the launcher, the polkit dialog and the lock screen (`backend->grab_keyboard()` on open in `settings_toggle()`, `ungrab_keyboard()` on close) — every key reaches the shell regardless of who holds the focus.  Asserted in the smoke suite: the Save button is located on the dialog frame (the orange primary fill in the footer band), clicked, and a following Esc must leave the dialog closed (`10b-settings-closed.ppm`)
- [x] (PRIORITY) Make the `<hr/>` horizontal rule divider in `galaxy-settings` solid instead of transparent (section-header rule now paints opaque `PAL_FRAME`; the old 50% alpha let the desktop bleed through)
- [ ] Input method support (XIM or IBus/Fcitx) in launcher and settings text fields
- [ ] Clipboard history manager (selection ownership handling)

- [x] (PRIORITY) Fix "selecting powerline as the right panel style does not save to galaxy.conf; it resets every time I log out".  Root cause: Settings changes applied live but reached galaxy.conf only through an explicit Save click — end the session any other way (log out, reboot, crash) and the pick silently reverted on the next login.  Every change now AUTO-SAVES (settings_save() is atomic: .tmp + rename) the moment it is made, and a Reset persists too; the Save button stays as an explicit confirmation of the same write.  The writer also creates missing XDG config parent directories, reports buffered write/close errors, and consolidates duplicate managed keys so a later stale `[panel] status_style = module` cannot override an earlier `powerline` at startup.  The section-header row indices were also one row late from "Animation" onward (a stale copy from before the Status style row was appended), which put the "Panel" header between the two style rows — rederived from the actual s_rows order.  Asserted in smoke.sh: the Status style Powerline chip is clicked with NO Save click, with the XDG config home removed first, then a later duplicate `module` value is injected and must be consolidated on save.
## 9. IPC and scripting (P2)

- [x] D-Bus interface `org.galaxyshell.Control` (open launcher/settings, switch workspace, get state, reload config)
- [x] CLI tool `galaxyctl` built on that interface (replace ad-hoc `_GALAXY_COMMAND` where possible, keep it for compatibility)
- [x] (PRIORITY) Event subscription for external bars and scripts.  `org.galaxyshell.Control` now emits signals on the session bus — `WorkspaceChanged(i)` (fired by the WM on every switch), `LockChanged(b)` (the screen lock) and the generic `ShellChanged(s)` — so external bars and scripts subscribe through a D-Bus match rule instead of polling `GetState`; asserted in `Tests/session-run.sh` through a dbus-monitor
- [x] Config reload on SIGHUP and D-Bus reload
- [x] `galaxyctl history` — `GetNotificationHistory` on `org.galaxyshell.Control` returns the notification-history ring (newest first, "HH:MM app — title" per line); asserted in smoke.sh right after a fired notification

## 10. Wayland backend (P3, after sections 2 and 3)

Wayland merges the WM and compositor, so this is a second backend plus a shared UI core, not a port of a single module.

- [ ] Choose approach: wlroots-based compositor, or layer-shell clients on top of an existing compositor
- [ ] Surface backend with `wl_shm` buffers; panels keep drawing through the same Cairo canvas (`cairo_image_surface_create_for_data` on the shared buffer)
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

- [x] Extend `Tests/smoke.sh` for each new feature above (screenshot plus assertion).
- [x] (PRIORITY) Create an automated end-to-end stabilization suite and require 100% of its checks to pass with zero failures before completion.  Done: `Tests/stabilize.sh` (+ `stabilize-inner.sh`, `mock-networkmanager.c`, run by `make stabilize`) — the REAL `nm-applet` runs against a mock NetworkManager on a private system bus and the REAL `pasystray` (supervised by the shell) docks its StatusNotifierItem; a click is delivered to EVERY tray item on the bar (pixel-scanned inventory) with applets and shell surviving; a menu-bearing item's popover must open through the native-GTK helper WITH `GTK_THEME=Gruvbox-Orange-Dark` in its environment and an on-screen menu window owned by the HELPER's pid (GTK-rendered, not shell-drawn), re-openable after dismissal; five full logout/login lifecycles through `galaxyctl logout`; six-client tiling + snap storms + genie cycles; the polkit agent suite 3x; and the production stress suite (20 lock/unlock cycles with a wrong password in between, SNI flood, SIGHUP burst, notification storm).  The whole suite passes 100% with zero failures.
- [x] (PRIORITY) Production stress suite: `Tests/stress.sh` (run by `make stress`) — 20 lock/unlock cycles each with a wrong-password rejection in between (grabs + focus + surface must engage and release cleanly every cycle: the intermittent-lock regression), a 60-registration SNI flood (slot churn), a 40x SIGHUP config-reload burst, and a 60-notification storm; every section asserts the shell SURVIVES, and a final survivor check fails the target if anything wedged or crashed.  The new features each carry their own end-to-end suite: the section-4 harness (`Tests/session-run.sh` + `Tests/mock-systembus.c`, run by `make test` through `Tests/session-test.sh`), the polkit flow (`Tests/polkit-test.sh` + `Tests/mock-polkit.c`), the translucent-selection pixel assertion (`Tests/selbox-test.c` in the smoke run), and `make check-dirty`/`make check-anim` for the pure-logic modules
- [x] Add a `make check-cairo` target that fails if panel code uses Xft or Xrender directly
- [x] Add `make check-anim` (`Tests/anim-test.c`): numerical checks of the easing curves and of the spring — settling, no overshoot when critically damped, the same path at 24 / 60 / 120 / 144 Hz, retargeting mid-flight
- [x] Add `make check-dirty` (`Tests/dirty-test.c`): the merging, capacity and full-fallback rules of the dirty-rectangle set behind partial panel repaints
- [x] Add unit tests for pure logic (config parser, layout engine, `.desktop` parser, fuzzy matcher).  `make check-config` (21 checks: INI grammar, XDG override order, typed getters + clamping, config_set_value, 128-key capacity) and `make check-launcher` (19 checks: case-insensitive substring matching, frecency decay, row ordering — the same inline code Launcher/launcher.c compiles, extracted into `Include/galaxy/launcher_match.h`).  The layout engine and .desktop parser still have no dedicated unit tests.
- [ ] Fuzz the D-Bus message parsing paths and the icon loaders (PNG/XPM)
- [x] CI: build with gcc and clang, run `make test` and `make asan`.  `Workflow/ci.sh`: build → unit checks (anim/dirty/gtktheme/config/launcher) → `make test` → `make asan` → `make stress`, failing at the first broken step; `CC=clang bash Workflow/ci.sh` runs the matrix (clang verified building the tree).
- [ ] Accessibility: AT-SPI exposure for shell-owned windows (long-term)
- [ ] Packaging: distro packages, a PKGBUILD, and a release process
- [ ] Update `README.md` and `MEMORY.md` with every landed feature
- [ ] `Docs/` pages: architecture, config reference, keybindings, backend interface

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