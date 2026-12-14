## Session actions actually work now + XSETTINGS/theme follow the config (this round)

- The "Sleep / Log out / Restart / Shut down do nothing" reports had
  three root causes, all fixed and asserted in session-run.sh against
  a stricter mock (mock-systembus.c now type-checks TerminateSession's
  argument and has a "strict" stdin command that answers power calls
  with the polkit-style error):
  1. sbus_dispatch() used dbus_connection_pop_message(), which never
     completes pending calls: every logind reply AND error was
     discarded (the failure OSD never fired, the PowerCall leaked).
     Now one filter + dbus_connection_dispatch() — the reply callback
     actually fires ("session action failed: Interactive
     authentication required" reaches the log and the OSD).
  2. Suspend/PowerOff/Reboot/Hibernate sent interactive = FALSE, so
     polkit never consulted the shell's agent. All four send TRUE now.
  3. Log out sent TerminateSession an OBJECT PATH (logind takes the
     session id as a string) and its empty-id loginctl fallback could
     never work. Logout is now wm_quit_graceful() — the shell is the
     session leader, no logind or XDG_SESSION_ID needed — plus a
     string-id TerminateSession when an id is known. galaxyctl logout
     ends the shell; the mock logs the string id.
- XSETTINGS now follows the config: Net/ThemeName / Net/IconThemeName
  are published from [gtk] theme / [icons] theme (xsettings_publish()),
  claimed AFTER config_load() (backend_x11_theme_init()), re-published
  with a fresh serial when the config generation moves
  (backend_x11_xsettings_refresh(), once per second → live theme
  switch for running GTK clients). tray.c exports GTK_THEME with
  overwrite from the same key — one source of truth.
- Theme-aware palette: Common/gtktheme.c parses the active GTK theme's
  gtk-3.0/gtk.css @define-color block (follows @import; searched in
  $GTK_THEME_PATH, ~/.themes, XDG_DATA_DIRS, /usr/share/themes) and
  palette_apply_gtk() maps it onto the PalId roles, Gruvbox as base
  and fallback; [gtk] follow_theme (default true) gates it, refreshed
  once per second. make check-gtktheme asserts the parser with a
  fixture theme.
- NEW REAL-BUG FIX: clicks on XEmbed tray icons were swallowed by the
  tray host. GtkStatusIcon clients (nm-applet!) dock their plug
  without ButtonPressMask, so the server delivers the press to the
  PARENT (the shell's tray host), which dropped it — the applet's own
  menu could never open. tray_forward_to_plug() now forwards presses
  in the XEmbed zone to the plug under them.
- [tray] menu = native | shell (default native) gates the GTK helper;
  GALAXY_SNI_DEBUG=1 logs SNI registrations (slot, bus name, menu
  path) and click routing.
- Real-applet verification this round (not stand-ins): the REAL
  pasystray 0.8.2 supervised by the shell paints its full native GTK
  menu through the REAL helper (download/tray-demo/menu-pasystray.png,
  vision-verified: Default Sink/Source, Playback/Recording Streams,
  Volume Control, Manager, About, Quit); the REAL nm-applet 1.36 runs
  against a mock NetworkManager on a private system bus
  (scripts/mock-networkmanager.c + scripts/real-tray-final.sh under
  Xvfb). nm-applet's menu screenshot uses a stand-in SNI client with
  nm-applet's exact DBusMenu shape because 1.36's GtkStatusIcon
  ignores synthetic input in the sandbox; appindicator-based builds
  ride the pasystray path.
- Build sandbox notes: the GTK3 dev files live in
  /home/z/my-project/deps (debs extracted to deps/root; fixed .pc
  files in deps/pc — set PKG_CONFIG_PATH=/home/z/my-project/deps/pc
  LIBRARY_PATH=/home/z/my-project/deps/root/usr/lib/x86_64-linux-gnu
  for make, and LD_LIBRARY_PATH for running the real applets; the
  dangling dev .so symlinks were retargeted to the system runtime).
  The Makefile in the previous archive had SPACES instead of TABs
  (recipe lines) — fixed in place this round.

# GalaxyShell — landed features memory

What is DONE and verified (`make test` + `make asan` green when each
feature landed). Companion to `TODO.md`: items are moved here once
their boxes are ticked and the suites pass. Newest first.

## Lock-on-sleep wake-up fix (follow-up round)

User report: "i cant login back after waking up from sleep."  Three
defects in the section-4 lock path, all verified fixed through the
session harness (`Tests/session-test.sh` now drives the wake half too):

- **The password never reached unix_chkpwd** (`OSD/lock.c`):
  run_checker() wrote "user\npassword\n" to the checker's stdin, but
  /usr/sbin/unix_chkpwd reads exactly ONE line — the password — with
  the user name in argv (the contract pam_unix speaks).  unix_chkpwd
  therefore read the USER NAME as the password and every attempt
  failed, so the lock PrepareForSleep engaged could never be unlocked.
  The helper now gets the one password line; GALAXY_LOCK_HELPER keeps
  the same contract, and the harness's lock-check stub was aligned.
- **The delay sleep inhibitor never released** (`Common/logind.c`):
  the fd was held until shutdown, so logind waited out
  InhibitDelayMaxSec on every suspend.  It is now closed as soon as the
  lock card painted (lock_screen_show() draws synchronously), and
  re-taken on the wake side for the next suspend.
- **The wake side had no lock handling** (`Common/logind.c`): the
  PrepareForSleep(false) signal was ignored.  The new
  lock_screen_resume() re-raises the lock surface, re-asserts both
  grabs and repaints (X resets grabs across the VT switch, so without
  this a wake could leave the session ungrabbed/unlocked), and
  XResetScreenSaver un-blanks on both wake and unlock.

## Native-GTK popover made actually work + Settings modal Esc (follow-up round)

The GTK popover delegate existed but never engaged on a real machine, and
Settings could ignore Esc after a Save click. Both round-tripped through
live Xvfb reproductions (real XTEST key/button routing, not synthetic
XSendEvent) before fixing.

- **Helper actually found and working** (`Applets/sni_gtk.c`,
  `Tools/galaxy-sni-menu.c`): the PATH-only lookup missed the dev tree
  (shell at `./galaxy`, helper at `Tools/galaxy-sni-menu`, nothing on
  PATH) — the shell silently fell back to its own drawn menu, which is
  exactly what "the popover is still rendered by the shell" was.  The
  helper is now resolved next to the shell's own executable first
  (`<exe dir>/galaxy-sni-menu`, `<exe dir>/Tools/galaxy-sni-menu`;
  /proc/self/exe), then PATH; the `GALAXY_SNI_GTK_HELPER` override stays
  authoritative.  The helper itself did not even compile against GTK3
  (`gtk_menu_item_set_image` does not exist — icon rows are now an
  image+label `GtkBox` in the menu item), crashed on the test client's
  non-variant layout reply, read no properties at all (`a{sv}` values
  arrive variant-wrapped from libdbusmenu, bare from hand-rolled clients
  — `prop_value()` accepts both), and never showed its items (GTK3 does
  not realize menu items implicitly — `gtk_widget_show_all()` per row;
  without it the menu collapsed to a few pixels of padding).  Verified
  live: the spawned helper pops a real 149x95 GtkMenu below the tray
  icon under the shell's compositor.
- **No black GTK popover**: the menu's visual is chosen explicitly — the
  RGBA visual only while a compositing manager owns the CM selection
  (`gdk_screen_is_composited`), the opaque system visual otherwise.  An
  RGBA menu window nobody composites shows its transparent pixels as
  black; verified 0% black pixels in the menu region with the shell's
  compositor running (RGBA path) and a solid opaque-white menu without
  it (software/no-composite path).
- **Settings closes on Esc after Save** (`Settings/settings.c`): the
  dialog is modal for its whole lifetime now — `backend->grab_keyboard()`
  on open, `ungrab_keyboard()` on close, the same contract as the
  launcher, polkit dialog and lock screen.  Before, Esc reached the
  shell only while the input focus sat on the settings window
  (`XSetInputFocus` ... `CurrentTime`), so any focus reset (revert,
  client re-assert, a server rejecting CurrentTime, PointerRoot with
  the pointer off-dialog) silently ate the key.  Verified with real
  XTEST keys: Esc after a Save click with the pointer parked on the
  root background closes the dialog.
- **Smoke suite** (`Tests/smoke.sh`): the tray-menu section now drives
  the REAL helper — one click must spawn `galaxy-sni-menu`, paint the
  GtkMenu below the item, `GetLayout` asked, `Activate` never called;
  the helper is torn down between steps (its menu is a client window
  with its own grabs, so the shell-window dismiss click cannot close
  it).  The settings section locates the Save button on the dialog
  frame (orange primary fill in the footer band), clicks it, and
  asserts a following Esc leaves the dialog closed.

## Native-GTK SNI popovers (section 6) + Settings wallpaper choice (section 8)

- **Native-GTK popover delegate** (`Applets/sni_gtk.c` + `Tools/galaxy-sni-menu.c`):
  a click on a menu-bearing SNI item (pasystray, nm-applet, Chromium) is
  handed to a standalone GTK3 helper — it connects to the session bus,
  asks `AboutToShow(0)`, fetches `GetLayout(0, 4, [])` and shows the
  tree as a real GtkMenu (labels, separators, check/radio rows with
  proper GTK radio groups, themed icons, submenus with opened/closed
  events, Event "clicked" on activation, exits on selection-done).  The
  helper is optional — built only when pkg-config finds gtk+-3.0
  (nothing in the shell links GTK); the shell resolves it through the
  `GALAXY_SNI_GTK_HELPER` override or as `galaxy-sni-menu`
  on PATH, forks it detached with a clean descriptor table (same
  discipline as the tray applets), passes <bus name> <object path> <x> <y>
  from the translated click, and falls back to its own drawn menu when
  absent.  A 400 ms spawn guard keeps one popover per click burst.
  Asserted in `Tests/session-run.sh` with a stub helper (args + "no
  GetLayout by the shell"); the drawn-menu fallback stays covered by the
  smoke tray-menu section.
- **Settings "Backdrop" row fixed** (`Settings/settings.c` +
  `Components/choice_group.c`): the four Tech/Nebula/Gradient/Solid
  chips are wider than the label gutter, so the gutter guard (added for
  the label-covered-by-control fix) silently DROPPED the choice group —
  the row painted a label and nothing clickable and the wallpaper was
  stuck on Tech.  A choice row that cannot fit its chips beside any
  label now stacks them onto a second line, left-anchored
  (`galaxy_choice_group_measure` + `galaxy_choice_group_init_left`);
  the row grows to two lines, the split/height math counts the extra
  line, and the click range covers both lines.  Asserted in the smoke
  suite: click "Nebula" → `11-wallpaper-choice.ppm` — the margin beside
  the dialog changes (measured on the empty workspace so tiled clients
  do not cover the backdrop), "Tech" clicked back afterwards.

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
- Tray menus "still shell-drawn" on user machines: root cause was the
  Makefile — the HAVE_GTK3 gate was parsed AFTER `tools:`, and
  prerequisites expand at parse time, so GTK_TOOLS was empty where the
  rule needed it: `make` built everything EXCEPT
  Tools/galaxy-sni-menu, silently, even with gtk+-3.0 present, and the
  shell fell back to drawing nm-applet/pasystray menus itself.  The
  gate now sits above the tools rule (ORDER MATTERS note), check-deps
  prints "helper will be built"/"helper is SKIPPED, install libgtk-3-dev",
  and Applets/sni_gtk.c logs a one-time warning at click time when no
  helper resolves.  Verified end-to-end: make builds the helper
  automatically; smoke tray-menu asserts the spawned real helper again.
- Visual proof captured in download/tray-demo: bar with both SNI icons,
  nm-applet-like and pasystray-like native GTK menus below the tray
  (scripts/sni-applet-demo.c + repro-tray-demo.sh, Xvfb :93 +
  dbus-run-session; screenshot verified by vision: checkmarks,
  separators, submenu arrows, no glitches).
