# GalaxyShell — landed features memory

What is DONE and verified (`make test` + `make asan` green when each
feature landed). Companion to `TODO.md`: items are moved here once
their boxes are ticked and the suites pass. Newest first.

## Session services (section 4) — logind, UPower, lock, idle, polkit

- **logind over D-Bus** (`Common/logind.c` + `Common/systembus.c`): the
  shared system-bus connection; Suspend/Hibernate/PowerOff/Reboot and
  TerminateSession as async Manager calls with the OSD error reporting
  the old systemctl wrapper had; `PrepareForSleep` locks the screen
  while a delay sleep inhibitor is held. Without a system bus (or
  login1) everything transparently falls back to the async systemctl
  commands — same callbacks, same errors.
- **UPower battery feed** (`Common/upower.c`): the DisplayDevice
  through `GetAll` + `PropertiesChanged` pushes; the battery applet
  prefers it, sysfs stays the fallback. Pushes re-read OUT of the
  dispatch handler (`upower_tick`) — libdbus is not reentrant, a
  blocking call inside the handler re-enters the connection and
  crashes (learned the hard way).
- **Screen lock** (`OSD/lock.c`): fullscreen unmanaged glass surface,
  keyboard+pointer grabs held until authentication; PAM via
  `unix_chkpwd`, overridden by `GALAXY_LOCK_HELPER` (the tests' script
  protocol: "user\npassword\n", exit 0 on success). Shown by the idle
  timer, `[keys] lock` (default super+escape), `Control.Lock` and
  `PrepareForSleep`.
- **Idle detection**: `session_idle_tick()` from the main loop with
  `backend->idle_seconds()` (XScreenSaver dlopened at runtime);
  `[session] lock_minutes` / `blank_minutes` (0 = off), blanking via
  `XActivateScreenSaver`.
- **Polkit agent** (`Common/polkit.c`): registers
  `org.freedesktop.PolicyKit1.AuthenticationAgent` (subject
  "system-bus-name" + unique name); handles `BeginAuthentication`
  (signature `(ss message, s icon, a{ss} details, s cookie,
  a(sa{sv}) identities)` — identities are `(sa{sv})` structs with
  unix-user uids, NOT object paths; polkit ≥ 0.105 uses Begin, not
  Start) with DEFERRED replies (empty return = interaction finished,
  `Error.Cancelled` = dismissed) and `CancelAuthentication`; the
  password goes to `polkit-agent-helper-1 <user>` as "cookie\npassword"
  on stdin (CVE-2015-4625 protocol), verdicts `SUCCESS`/`FAILURE`;
  `GALAXY_POLKIT_HELPER` overrides the helper for tests. Gruvbox card
  dialog + scrim, Escape cancels. End-to-end: `Tests/polkit-test.sh`
  against `Tests/mock-polkit.c` (a mock authority on a private bus).
- **Session menu actions** now drive logind D-Bus calls (the
  systemctl fallback is inside logind.c); `session.confirm`
  (Settings toggle) gates the confirm step.

## IPC and scripting (section 9)

- **Event signals** on `org.galaxyshell.Control`: `WorkspaceChanged(i)`
  (from `wm_switch_ws`), `LockChanged(b)`, generic `ShellChanged(s)` —
  external bars subscribe with a match rule instead of polling
  GetState. `galaxyctl lock|suspend|poweroff|reboot|logout` added;
  `GetState` now also reports `locked yes/no` and
  `battery charging|discharging|full NN%`.
- **The append_args trap** (bit us twice): for `DBUS_TYPE_STRING` /
  `OBJECT_PATH`, `dbus_message_append_args` reads a `char **` — pass
  the address of a POINTER, never of an array (`sni.c`'s header warned
  about it; `GetState` and logind's logout both segfaulted on the array
  form; fixed with pointer locals).

## Cairo panel layer (section 0)

- **Glass bar**: `panel.alpha` (0..100 %, default 0 = opaque as before)
  paints the bar background as a vertical `gdraw_gradient` (top ~16 %
  lighter) with that alpha; the compositor frosts the backdrop behind
  a translucent bar when `[material] blur` is on (both render paths);
  non-composited sessions flatten to opaque.
- **Frosted blur fixes**: the OSD/toast frost now multiplies the
  window's fade alpha (GLX `gl_blur_region`, XRender via a 1×1 solid
  mask `PictOpOver`) so it fades WITH the bubble; blur geometry caches
  are keyed on the config generation, so `panel.alpha` changes refresh
  the frost live.
- **Dirty-region repaints**: `Common/dirty.c` (bounded `GalaxyDirty`,
  merging with a 4 px gap, capacity → full fallback) +
  `gdraw_clip_rects()` (N rects into ONE cairo clip — per-rectangle
  `cairo_clip` calls INTERSECT and would clip a disjoint set to
  nothing); `panel_update()` diffs applet spans (old+new), repaints the
  per-second content chips only (clock/sysmon/fps/title/audio/battery),
  full repaint on first layout / config generation / geometry change /
  capacity overflow. `make check-dirty` locks the set's rules.

## Notifications (section 5)

- **Bubbles that never disappeared** fixed: `expire_timeout -1`
  resolves to the per-urgency server default (0 stays "never";
  critical without timeout keeps waiting for the user), slot-pressure
  eviction routes through `osd_notification_close` (records close
  properly), `CloseNotification` mid-fade no longer re-arms `t_die`,
  clicks dismiss by WINDOW (internal bubbles share id 0),
  DND-suppressed notifications close immediately.
- **Frost lingering after close**: the destroy grace follows
  `animation.fade_ms` (+50 ms) instead of a hard-coded 700 ms, and the
  frost fades with the window alpha (see above).

## SNI tray icons (section 1)

- pasystray/nm-applet resolution chain: SVG allowed in the exact-size
  icon pass (the bundled MacTahoe theme is SVG-only at 22 px status
  sizes), GThemedIcon variants (`-panel`, `-symbolic`, `-fallback`)
  probed for bare SNI IconNames, gdk-pixbuf/gobject dlopened under
  both soname spellings (diagnostic when absent), SNI `IconPixmap` cap
  128×128, supervised applets inherit `GTK_THEME` as a fallback
  channel (XSETTINGS stays primary).

## Window manager (section 7)

- **Titlebar icons**: `taskbar_icon_draw` resolves per client —
  desktop-entry themed icon (the dock's launcher identity machinery) →
  `_NET_WM_ICON` → themed icon by WM_CLASS → letter tile — one cached
  resolution shared by the dock, previews and both titlebar positions.
- **Translucent selection boxes**: client-side rubber bands composite
  pixel-exact through both render paths (verified; `Tests/selbox-test.c`
  + the smoke pixel assertion locks it). Root-window XOR rubber bands
  still cannot show through manual-redirect composition — blocked on
  GLX dirty-region rendering (the next compositor work item).

## Settings GUI (section 8)

- Labels no longer covered by buttons (rows re-shrunk after the final
  height clamp + guaranteed label gutter; unfittable rows are not
  painted and not hit-testable), section rules paint opaque
  `PAL_FRAME`, and the new "Idle & power" section exposes
  `session.lock_minutes` / `session.blank_minutes` /
  `session.confirm`.

## Test infrastructure

- `make test` = xsettings check + smoke.sh + `session-test.sh`
  (section-4: mock logind/UPower on a private system bus, lock
  auth, suspend, events) + `polkit-test.sh`.
- `make asan` passes: `GALAXY_ALLOW_SOFTWARE_GL=1 dbus-run-session`
  in the recipe, and third-party leaks (fontconfig, GLX_mesa, libxcb)
  suppressed via `LSAN_OPTIONS=suppressions=Tests/asan-suppressions.txt`
  — shell-owned leaks stay reported.
- `make check-dirty`, `make check-anim`, `make check-cairo`,
  `Tests/icon-test.c` (theme-flip generation + variant lookups).
- The smoke "audio mute toast" threshold was recalibrated (1200 px):
  the toast's above-noise diff is ~1600 px with the default no-blur
  config; 2000 had been calibrated with the frost on.
