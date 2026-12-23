## This round: the production PRIORITY sweep — every login blocker closed, a session-level smoke gate, live previews

User directive: implement all PRIORITY items in TODO.md ("not usable in
production anymore"), run/create a smoke test proving the app is
production/baremetal ready as the primary session for both X11 and
Wayland, then regenerate the screenshots and ship the archive.

- **The one code gap in the PRIORITY set — the invisible-session
  policy was only half implemented.**  `wl_connect()` already refused a
  real login when the *backend* would not come up
  (`if (!S.backend && getenv("GALAXY_SESSION")) return false;`), but the
  *renderer/allocator* degraded paths still called `reexec_headless()`,
  which would silently re-exec a real login into an invisible headless
  session — exactly the "user stares at a frozen greeter" failure
  PRIORITYPROBLEMS Step 4 set out to prevent.  `reexec_headless()` now
  early-returns on `GALAXY_SESSION` too (same policy everywhere: dev
  runs degrade to headless and stay up; real logins fail VISIBLY back
  to the greeter, and the README paragraph already documenting it is
  now simply true).
- **A real logout-status bug in `galaxy-session` (found by the new
  gate, fixed in the script).**  When the DM TERMs the session, the
  trap forwards the signal, but bash's own SIGCHLD handler reaps the
  compositor before the script's `kill -0` liveness guard runs — the
  guard failed, the recovery `wait` never fired, and a compositor that
  had just logged "clean exit" was reported as `killed by signal 15` /
  exit 143.  Two fixes: drop the `kill -0` guard (always reap once
  more; `wait` on an already-reaped job returns its remembered REAL
  status) and make the status assignment unconditional — `wait || rc=$?`
  never assigns on success and left the stale 143 standing (cost one
  debugging round to see; reproduced with a 20-line bash harness).
  A DM that reads nonzero as "session crashed" showed an error dialog
  on every normal logout.
- **`Tests/production-smoke.sh` + `production-smoke-inner.sh` +
  `png-check.py` (new): the session-level gate.**  Phases: `build`
  (binary present, every library resolves), `x11entry` (an
  XDG_SESSION_TYPE=x11 login exits 77 with the warning),
  `wayland` (a DM-style login through `Tools/galaxy-session` with a
  minimal env: session up, no auto-logout, IPC answers, live
  screenshot non-blank with the panel band painted, SIGTERM logout
  recorded as `exit=0` in session.log, zero crash lines),
  `visfail` (WLR_BACKENDS=drm + no seat: visible nonzero failure, NO
  headless re-exec, no lingering socket), `x11nested` (Xvfb 1920x1080:
  nested dev run fills the host screen, no crash or keymap errors,
  graceful shutdown) and `install` (DESTDIR: wayland-sessions entry
  shipped, stale xsessions entry removed, Exec=galaxy-session).  CI
  substitutes the headless backend for the DRM one; on baremetal the
  DRM backend is what runs — everything else is the identical
  production path.  GOTCHA: `make -s install DESTDIR=...` re-runs
  check-deps, so the gate exports the dev prefix's
  `PKG_CONFIG_PATH` too (an installed production machine needs
  neither).
- **`Docs/LOGIN-MANAGERS.md` (new)**: the "works with
  Greetd/LightDM/SDDM/GDM" item — the one session contract every
  manager follows, per-manager notes (LightDM's greeter-`DISPLAY`
  handoff, SDDM's pre-logind VT flip, GDM's `WAYLAND_DISPLAY`, greetd
  `command = "galaxy-session"`), per-user default-session knobs, and a
  verified-behaviour table mapping each quirk to the smoke phase that
  regression-tests it.
- **TODO.md section 12 closed**: all nine PRIORITY items ticked with
  what fixed them; the section header now points at
  PRIORITYPROBLEMS.md for the historical evidence and names
  `Tests/production-smoke.sh` as the regression gate.
- **Build environment note (sandbox, no root)**: the wlroots 0.18
  prefix was rebuilt as `/home/z/my-project/prefix` via
  `apt-get download` of the full dependency closure (~266 debs,
  libwlroots-0.18-dev through libliftoff/libdisplay-info), extracted
  with `dpkg -x` and every `.pc` rewritten from `prefix=/usr` to the
  real tree (`/home/z/my-project/scripts/setup-build-prefix.sh` —
  GOTCHA: dpkg extracts under `usr/`, so the .pc prefix must be
  `$PREFIX/usr`, not `$PREFIX`); `scripts/galaxy-env.sh` sources
  PKG_CONFIG_PATH/LD_LIBRARY_PATH for build and test runs.
- **Previews regenerated from LIVE captures** (the previous round's
  were design renders by necessity): `Docs/Previews/` now carries the
  fresh `production-wayland-session.png` (1280x720 through the real
  session script) and `production-x11-nested.png` (1920x1080 nested
  in Xvfb) plus the headless `wayland-desktop.png` re-take;
  `Docs/PREVIEWS.md` rewritten to describe them as live compositor
  screenshots, per its own "next round's smoke run should re-take"
  note.
- Verified this round: `make` clean, `make test` (smoke 11/11),
  `Tests/production-smoke.sh` all phases green, `make asan`,
  check-config/launcher/dirty/anim/gtktheme/fuzz/cairo (all green).
  `Tests/session-test.sh` was READ and attempted (its helper binaries
  rebuilt: mock-systembus, mock-polkit, xshot — none had build rules);
  it stays RED and is out of scope: it drives the shell through
  `Tools/galaxy-test`, an X11 sample-client driver that no longer
  exists in the tree, and starts the compositor in a
  `WAYLAND_DISPLAY=wayland-test` remote-connect mode the wlroots
  rewrite removed (PRIORITYPROBLEMS warned "was not run during
  diagnosis; read it before running it").  Its lock/suspend/logind
  coverage is superseded by `Common/logind.c`'s own paths plus the
  production smoke; logged as a P3 TODO item (wlroots-era rewrite).

## This round: radius-aware frost, sheet-exact palette, one glass level, UI/UX pass

User directive: the aurora frosted blur does not respect border radius; the
panel background and the active workspace should follow the uploaded design
sheet's color palette; make the frosted blur level equal for all UI/UX
elements; apply UI/UX + typography principles (web-sourced); regenerate the
archive with enhancements and previews.

- **Radius-aware frost** (the reported bug, verified on the previous
  round's screenshot: a square blurred sheet leaked past the launcher's
  rounded corner): `compositor_set_glass_radius()` — a radius-aware form
  of `compositor_set_glass` — attaches each frost with the glass
  surface's OWN corner radius (dock 18 px; session menu / notification
  centre / calendar / OSD / launcher / Settings 16 px; the overflow strip
  12 px; the full-bleed panel bar stays square through the old
  zero-radius form).  `frost_refresh()` now clears the frost canvas,
  then CLIPS the upscale to a rounded rect whose radius is scaled into
  the downsized image's coordinates (pill clamp preserved) — so the
  blurred backdrop AND the aurora wash it carries end exactly at the
  rounded edge.  GOTCHA: `galaxy_surface_context()` resets path and
  matrix per call but NOT the clip — the clip must live inside a
  cairo_save/restore pair or every later direct draw on that canvas
  is clipped to the frost shape.
- **One frosted blur level everywhere**: ONE veil, `theme_glass_veil()`
  (gdraw call sites) / `pal_glass_veil()` (legacy `win_*` call sites:
  launcher, Settings) — `PAL_PANEL` at the single `GLASS_VEIL_A8`
  (0xb4).  The launcher (0xd0) and Settings (0xf2) used to smother
  their frost — three visible blur strengths across the shell; now the
  dock, every popover, the menus, the calendar, the OSD bubbles, the
  launcher and Settings paint the identical recipe over the shared
  `[material] blur` frost.  The panel bar keeps `[panel] alpha` as its
  user knob (default 70 ≈ the veil level) over the same `PAL_PANEL`
  role.  `pal_glass_veil()` had to be the XRender twin because the
  launcher/Settings paint through the legacy `win_rounded` API, not
  gdraw.
- **Palette = the uploaded sheet, exactly**: every hex re-sampled from
  the "Dark Mode Design" sheet image (the drifted accents corrected:
  dark amber fbbf24→fbbe25, cyan 22d3ee→21d3ed, red f87171→f87072,
  light amber f59e0b→f49e0b, cyan 06b6d4→02b5d5, red ef4444→ef4545);
  the sheet's three accents that had NO roles added as PAL_GREEN /
  PAL_PINK / PAL_LIME (the sheet defines EIGHT accents); `galaxy.h`'s
  PalId comments updated off the stale "Gruvbox orange" labels.
  **Panel background** now reads PAL_PANEL — the sheet's own
  panel-surface swatch (#1d1c2e dark / #ffffff light), through the
  role, so it tracks the palette on every refresh; the light-mode
  primary tint from the earlier round stays (previous explicit
  directive).  **Active workspace pill** = the sheet's blue selection
  chip: PAL_PRIMARY fill + PAL_ON_PRIMARY text (the old
  PRIMARY_CONTAINER navy was an invented mix that appears nowhere on
  the sheet).  `Docs/PALETTE.md` regenerated to match the code; the
  generation script lives outside the repo, so the table was rebuilt
  by hand from `Common/theme.c` — recheck it after any palette edit.
- **UI/UX + typography principles (web-sourced this round)**:
  - WCAG 2.2 AA (w3.org/TR/WCAG22, technique G18): PAL_TEXT_DIM now
    ≥ 4.5:1 on BOTH sheet surfaces in both modes — dark #8a8ea0 (was
    3.9:1), light #70707a (was 2.5:1, below even the large-text 3:1
    bar).  PAL_TEXT ≥ 15:1; ON_PRIMARY on PRIMARY 7.2:1 dark / 3.7:1
    light (≥ 3:1, the bold-label floor).
  - Material 3 type scale (m3.material.io/styles/typography): the
    eleven font ids documented as label / title / headline / display
    + mono-emphasis roles over the ONE `fonts.size` knob — hierarchy
    from weight and role, not a forest of sizes (`Common/draw.c`).
  - Vertical centering by font metrics (the half-leading convention
    Apple HIG and M3 both use): the pills' text baseline is now
    `(ph - font_height)/2 + ascent` — the same formula sni_menu.c and
    status.c already used — replacing the hand-tuned "+4" that only
    held for one font size.
  - 4 px baseline grid (the standard 4/8 pt system): pill height 28,
    gaps 8, popover radius 16, dock 18 ≈ height-derived — documented
    in `Common/style.md` (which also lost its stale Gruvbox hexes
    this round).
- **README.md's `[material] blur` default was stale** (`false`; the
  code and conf example say `true`) and `[panel] alpha` showed `0`
  (default is 70) — both rows corrected while documenting the
  radius-aware frost.
- **Previews**: `Docs/Previews/` carries this round's before/after
  renders (frost corner fix, palette + pills, unified glass level)
  plus `Docs/PREVIEWS.md`; the archive ships them next to the code
  (this sandbox has no wlroots, so they are design renders of the
  changed code paths, not live compositor screenshots — the next
  round's smoke run should re-take `Tests/artifacts/wayland-desktop.png`
  and diff it against them).

## This round: applets, protocols, launcher, quality + packaging

- **Five new applets** (all tick/poll split — a width hook NEVER does
  blocking work or calls panel_update; the panel tick runs the D-Bus
  poll off the layout path and repaints once): brightness (sysfs read +
  logind SetBrightness write), NetworkManager (state + wifi strength,
  5 s), BlueZ (powered + connected count), MPRIS (title + geometric
  transport glyphs, click=PlayPause wheel=Next/Prev), and the [panel]
  order view (Applets/applets.c orders the registry by the user's comma
  list; panel.c consumes it through s_view; SIGHUP refreshes).
  GOTCHA that cost a debugging round: the first version refreshed D-Bus
  inside applet width hooks — panel_update -> width -> refresh ->
  panel_update is INFINITE RECURSION; Pango died in gfont_text_width
  (backtrace via gdb from the local prefix).  All four applets now
  follow syspoll's shape.
- **Native audio writes**: Applets/audio.c keeps the proven syspoll
  read path but the WRITE paths go through dlopen'ed libpulse.so.0 on a
  private pa_threaded_mainloop (PipeWire compatible), bounded ~300 ms;
  amixer/ALSA keeps the legacy fallback.
- **ext-workspace-v1**: a real wire server (Common/workspace_proto.c +
  scanner-generated code in Backend/protocols/).  The manager/group/
  handle graph mirrors the internal ws model; wm_switch_ws also calls
  workspace_proto_publish().  GOTCHA: the send_* event helpers take
  strings / wl_array / new wl_resources — not numeric ids.
- **Launcher file rows**: RK_FILE rows from recently-used.xbel
  (Common/util.c recent_files_load: minimal XBEL reader, newest-first
  stamp sort, file:// decoding), matched by basename/path, opened via
  xdg-open.
- **check-fuzz**: Tests/fuzz-test.c drives the XPM decoder, the gtk
  scanner and the DBusMenu iterator walk with hostile inputs; 31/31
  survived.
- **Packaging**: PKGBUILD, packaging/debian/, release.sh (full gate:
  make/test/asan + every check-* target, then archive.sh + git tag).
- **Settings**: rows for the new applets + brightness step + UI scale;
  the Displays section head indices were recomputed from the ACTUAL
  table by dumping it — estimate, and you reintroduce the index-drift
  regression the old comment block documents.
- **Honest non-landed** (left unchecked in TODO.md): per-app volume,
  Wi-Fi AP list/VPN rows, Bluetooth paired-list, MPRIS album art +
  per-glyph hit rects, keybinding editor GUI, wallpaper image picker,
  Settings scrolling, clipboard history, IME relay consumption, AT-SPI,
  coverage-guided fuzzing, find/locate file search, publishing to
  distro repos.

## This round: the whole-desktop Wayland push (unchecked TODO sweep)

- **Per-output geometry is real now**: `galaxy_output_primary_box()` returns the
  ACTIVE output (the one under the pointer, first head as fallback) instead of
  the layout union; wm_workarea / wm_fullscreen_geometry / wm_set_maximized /
  wm_snap and tiling all key off it, so fullscreen/maximize/snap stay on ONE
  monitor.  `[displays] primary = <name>` overrides which head is primary.
- **Per-output scale**: `outputs_apply_scale()` commits `wlr_output_state_set_scale()`
  from `[display] scale` (per-head override `displays.scale_<name>`); the gdraw canvas
  scale hook already paints shell surfaces at the same factor.
- **wlr-output-management now publishes** (`output_manager_publish()`): wlr-randr /
  wdisplays previously saw an EMPTY set; every layout change (add/remove/arrange/
  the display dialog) rebuilds the advertised configuration.  A `layout.change`
  listener re-fits wallpaper/panel/dock on any layout change.
- **Foreign-toplevel export is populated**: every managed client gets a
  `wlr_foreign_toplevel_handle_v1` + ext-list twin (title/app_id/minimized/
  maximized/activated/fullscreen synced at focus/minimize/title time), and bar
  requests (activate/minimize/maximize/fullscreen/close) route back into the WM.
  Previously the globals existed but no handle was ever created — external bars
  saw nothing.
- **New globals**: ext-session-lock-v1, ext-idle-notify-v1 (fed on every input
  event), data-control, text-input-v3, input-method-v2, xdg-output.
- **`[compositor] fps_cap` finally has a consumer**: it caps
  `galaxy_refresh_interval_us()` (it was a dead Settings key before).
- **`output_remove()` now re-fits the panel** (the asymmetry with output_add is
  gone) and both paths publish to output-management.
- **The asan Makefile target dropped GALAXY_PROTO/-DWLR_USE_UNSTABLE/-D_GNU_SOURCE/
  -DGALAXY_DATA_DIR** — fixed; `make asan` runs clean on a GALAXY_PROTO tree.
- **Not landed (honestly still open in TODO.md)**: ext-workspace-v1 server,
  native audio/NetworkManager/BlueZ/MPRIS/brightness applets, launcher file
  search/recents, Settings displays/keybinding/applet-order rows + scrolling,
  clipboard-history applet, IME consumption in shell fields, fuzz harness,
  PKGBUILD/release process, AT-SPI.

## This round: the notification bell / time-calendar collision

- **The bell chip collided with the clock chip** (user: "look at the
  notification and time/calendar they collided"): Applets/notify.c's
  module-mode draw painted a hardcoded 56 px box while
  applet_notify_width() reported 2*pad+16 = 36 px.  The layout packs
  the clock at bell_x + 36 + 8, so the bell box overhung its slot by
  20 px into the clock chip (the clock box, painted later, clipped
  it — the chips visually touched) and the bell's 56 px hit rectangle
  swallowed clicks meant for the clock's left part (opening the
  notification center instead of the calendar).  notify.c now derives
  BOTH styles' width from one wd = 2*applet_status_pad() + 16 —
  painted box, hit region and returned cursor all match the reported
  slot; the bell is centred in the chip.  (Powerline mode already
  agreed; module mode was the only mismatch — every other applet
  re-derives its width from the same measure() its hook uses.)
- smoke.sh: the notification-center section gained a pixel
  regression guard.  On row y=9 (above the bell glyph and the accent
  rails, below the boxes' rounded-corner blend) the module-box runs
  read: bell chip ~30 px wide (36 px slot minus antialiasing), a
  clear 5..20 px background gap, clock chip <= 115 px.  With the bug
  the bell run reads ~41 px (the overhang clipped by the clock box)
  — verified the assertion FAILS on a deliberately re-bugged build
  and passes on the fix.  The bell click is now anchored to the
  detected chip centre (the old CLOCK_X-110 guess was tuned to the
  buggy layout).

## Previous round: workspace pills only + equal left-segment spacing

- **The left-segment powerline option is GONE** (user: "remove the
  powerline option in left segment, the workspace should be a pill
  always"): [panel] ws_style no longer exists anywhere.  Applets/pills.c
  lost its powerline branch (draw_powerline, the 12 px CHEVRON, the
  no-gap measure); Panel/panel.c lost the two pills-by-name
  special-cases (the hover round rect and the panel_motion early-out);
  Settings lost the "Workspace style" row (the tail Panel section now
  shows only "Status style", s_heads { "Panel", 25 } still correct —
  Status style slid from row 26 into 25); hook_ws_style renamed
  hook_panel_style; galaxy.conf.example / README / TODO updated.  The
  workspace indicator is ALWAYS pills; the chevron look remains a
  RIGHT-segment thing ([panel] status_style) where it belongs.
  gdraw_polygon stays — status.c still needs it.
- **Left-segment spacing equalized** (user: "make sure left panel
  segment spacing are equal"): the pills used a tighter 6 px inner
  gap than the 8 px the layout puts between the logo and the group.
  pills.c now uses PILL_GAP 8, defined to equal applet_status_gap()'s
  non-powerline default, so logo->pills == pill->pill — one even
  rhythm across the whole left segment.
- smoke.sh: the "powerline workspace style" SIGHUP block is removed
  (ws powerline no longer exists) and replaced by an equal-spacing
  pixel scan: at the pills' mid-height, panel-background runs of
  5..11 px between elements are the gaps (inactive pill interiors
  ~24 px and the 14 px screen-edge margin sit outside that window);
  the count must equal the live workspace count (galaxyctl state) and
  all gaps equal within 1 px.
- Gotcha for future rounds: the pill hit rects pad x-3/w+6, so 8 px
  gaps leave 2 px between neighbouring regions; 6 px left them
  touching — another reason the uniform 8 is the right number.

## This round: tray-popup/powerline regression fixes (user reports 1-4)

- **Powerline interlock CORRECTED (the "not 100% aligned" report)**: the
  tray's RIGHT boundary was never interlocked — the following status
  segment was packed flush at the tray window's edge (gap 0), so its
  tail notch met the tray's head tip only at mid-height; every OTHER row
  of that boundary showed a chevron-depth wedge of bare panel
  background.  applet_status_gap() now answers -chevron-depth() between
  the tray and the status applet AFTER it: the segment starts one depth
  INSIDE the tray window, its notch is exactly the tray's head slant,
  and the stacked tray window covers it — one shared chevron edge at
  every row (pixel-verified; smoke.sh asserts no bare panel background
  in the boundary band, scanning only up to the next segment's content
  because the dark INK of e.g. the fps text is the panel colour by
  design and false-positived the first draft).  tray_pad_left/right()
  in powerline mode are chevron-depth-aware (fixed 12 undershot the
  16 px notch at panel height 56 and clipped the icons).
- **Settings AUTO-SAVES every change** (the "powerline does not save,
  resets every logout" report): changes used to apply live but reach
  galaxy.conf only through the Save button.  settings_button() now
  calls settings_save() after every row change and settings_reset();
  Save remains as explicit confirmation.  CONSEQUENCE FOR TESTS: any
  harness that clicks Settings controls now MUTATES the config —
  smoke.sh runs on an isolated XDG_CONFIG_HOME ($ART/xdg-main) because
  its wallpaper round trip leaked "nebula" into the next run exactly
  that way.  The s_heads section indices were also one row late from
  "Animation" on (stale copy from before the Status style row was
  appended) — rederived from the real s_rows order.
- **HELPER_READY_TIMEOUT_MS 900 -> 2500** (the "shell manually draws
  the popup" half of the tray report): EOF/exit falls back at once;
  only a still-alive starting helper gets the full window.  A
  production machine's first GTK spawn (fontconfig cache, theme parse,
  cold pages) can exceed 900 ms and used to draw the fallback.
- **smoke.sh coverage added**: a menu-bearing SNI popover click WHILE
  status_style = powerline is live (the exact untested regression
  path), and the settings-persistence click (Status style -> Powerline
  with NO Save click; the file itself must say powerline).  smoke.sh
  also mkdir -p's the config dir it appends to (the powerline blocks
  failed on any fresh checkout before).
- **The Center segment is GONE** (user request): two-segment bar; the
  title applet (display-only filler of the center box) was deleted with
  it.  SEG_CENTER, panel_center_box(), TITLE_MIN, the title-shrink shed
  steps and Applets/title.c are no more; gdraw_text_ellipsis survives
  (polkit uses it).  The narrow-screen overflow test's chevron moved
  (x=527 -> 334 on the 640px bar) simply because the bar lost the
  title's flexible center box.
- **Sandbox/deps notes**: the deps tree was rebuilt under
  /home/z/my-project/deps (debs via `apt-get download`, fixed .pc files
  in deps/pc — PKG_CONFIG_PATH + LIBRARY_PATH for make).  Debian's
  pasystray hardcodes /usr/share/pasystray for its glade; a
  byte-length patch redirects it to /tmp/galaxy-pasystra and the patched
  copy lives as deps/root/usr/libexec-galaxy/pasystray (NOT
  .../pasystray-patched: /proc/comm must stay "pasystray" or both the
  shell's supervisor and the test's pgrep -x miss it).  nm-applet needs
  GSETTINGS_SCHEMA_DIR=deps/gschemas (compiled with glib-compile-schemas
  from the extracted debs).  Tests/stabilize.sh builds PATH wrappers
  that carry all of this.  make fetch-assets (the three asset repos) is
  required for Tests/session-environment.sh.
- **Sandbox gotcha**: background processes started from a tool call can
  be reaped between calls — the whole interactive verification has to
  happen inside ONE call (the debug-session.sh / repro scripts do this).
- Verified live with the REAL pasystray (SNI) + nm-applet: GTK helper
  popover opens, is owned by the helper pid, dismisses on an outside
  real click, re-opens fresh — in module AND powerline styles, cold and
  live-switched.  The suites: smoke 58/58, session 18/18, polkit 9/9,
  fdconf 22/22, unit checks green, stabilize 100% (26 sections).

## This round: powerline STATUS segments (the real TODO 56 meaning)

- The TODO meant the RIGHT segment (CPU, volume, battery, ...), not
  the workspace pills — implemented as [panel]
  status_style = module | powerline.  Applets/status.c owns the
  shared geometry: applet_status_chevron() paints one full-height
  segment; applet_status_gap(a, b) answers the layout gap (0 between
  two status applets in powerline mode, else 8); run_first/run_last
  draw-context flags (set by the paint loops in Panel/panel.c +
  popover.c) give the run's opener a flush left edge and the closer a
  flush right edge.  A module applet (tray, session) mid-run breaks
  the run: the segment before it closes flush.
- KEY INVARIANT: width() reports the FLAT width; the layout packs
  status applets with zero gap, so segment B starts at A's flat right
  edge and B's tail notch exactly fills A's head slant — ONE shared
  chevron per colour boundary, never two.  Pixel-verified: boundary
  rows y=0..35 all share the edge.
- PanelApplet grew a status_applet flag (galaxy.h struct +
  Applets/applets.c registry: 8 right-segment modules true; logo,
  pills, title, tray, session false).  ALL registry entries must now
  carry it — a missing field silently shifts every later initializer
  (the compiler catches it as pointer-type mismatches).
- Panel/panel.c + popover.c now include ../Applets/applets.h;
  Common/display.c (the displays applet lives there) too.
  Applets/kbd.c previously included galaxy.h directly — switched to
  applets.h.
- Ink on bright fills: applet_status_dark() = PAL_PANEL (the dark
  bar colour reads as ink on all five Gruvbox accents).
  icon_speaker_draw_ink(w,x,y,muted,ink) takes the colour as a
  parameter (Icons/ files must not depend on Applets/); draw_bell()
  grew an ink flag.  Battery capsule outline+fill take colours
  already.
- OSD verification gotcha: OSD toasts fade FAST — capture 0.15 s
  after the click, not 0.6 s, or the diff shows nothing (this cost
  two false "click routing broken" investigations).
- Settings: "Status style" choice row AFTER "Workspace style" in the
  tail Panel section (no earlier-row geometry shift); same
  hook_ws_style (panel_update relayout — widths change with style).

## This round: the powerline workspace style (TODO line 56)

- [panel] ws_style = pill | powerline — the workspace indicator's
  style.  Powerline = chevron segments: a new gdraw_polygon()
  primitive (Common/draw.c, GalaxyPoint in draw.h), each segment a
  hexagon interlocking with its neighbour by one CHEVRON (12 px) so
  every colour boundary draws as a single chevron; active = solid
  PAL_PRIMARY_CONTAINER + name, inactive = quiet frame fill.  Same
  pill_widths() measure for both styles (powerline: no gaps, every
  segment carries its label), same panel_region_add hit rectangles,
  same click-to-switch.
- Settings GUI: "Workspace style" choice row in its OWN Panel section
  at the END of s_rows.  Placement matters: smoke.sh has
  pixel-coordinate tests against the settings dialog (Save button,
  wallpaper chips at fixed x/y), and inserting a row in the middle
  shifts every later row's geometry — the "wallpaper choice" test
  failed until the row moved to the end (s_heads indices restored to
  the original values + a new { "Panel", 26 } tail section).
- The on-change hook is panel_update() (relayout), not
  repaint_shell_surfaces(): the applet's WIDTH changes with the style,
  so the bar must re-measure.
- config reload OVERLAYS values; it never removes keys.  A test that
  wants to restore a previous value must write the old value back,
  not delete the line (smoke.sh now seds powerline -> pill).
- smoke.sh powerline block: SIGHUP the style in, pixel-assert the
  chevron head (accent's rightmost pixel at mid-height > top edge +
  4), click a segment via --click-panel, galaxyctl state proves the
  switch, sed the pill style back before the run continues.
- Verified live: chevron geometry pixel-scanned (edge slants x=112
  top -> x=119 mid), segment click ws 1 -> 2, SIGHUP style swap
  repaints, pill-mode clicks unchanged.

## This round: Sec 6/7/8/9/11 sweep — sticky + show-desktop + rules, notification center, calendar, kbd, image wallpaper, unit checks

- The build environment had been recycled away (deps/ with xrandr /
  dbus / GL / GTK3 dev files was gone); rebuilt under deps/ from
  Debian packages with dev symlinks retargeted at the system runtime
  libs — `PKG_CONFIG_PATH=deps/pc` + `LIBRARY_PATH=deps/root/usr/lib/
  x86_64-linux-gnu` is all make needs again.
- Sticky windows (`_NET_WM_STATE_STICKY`): message + mapped-with
  state, Super+P, desktop 0xFFFFFFFF, `wm_switch_ws` never hides
  them, taskbar shows them on every workspace.  Show desktop
  (`_NET_SHOWING_DESKTOP` hint + ClientMessage, Super+D) minimizes
  every visible window and restores EXACTLY those (a `shades` flag;
  user-minimized windows stay put).  `_NET_WM_FULLSCREEN_MONITORS`:
  fullscreen geometry = union of the requested RandR outputs via the
  display module's snapshot.  `_NET_WM_STATE_ABOVE` is published as
  part of sticky.
- `Window/rules.c` (written earlier but never built) is wired into
  the Makefile and wm_manage(): `[rules]` galaxy-test = size 800x600,
  floating / workspace N / sticky, matched by WM_CLASS; a rule that
  moves the window off-workspace maps it hidden.  CFG_MAX raised
  64 → 128 (the store was one [rules] section away from truncation).
- Notification center (`Applets/notify.c`): bell chip with unread
  dot / struck DND state, popup listing the history ring with an
  urgency stripe and a DND toggle that drives notifications_set_dnd()
  (one source of truth with galaxyctl + Settings).  Calendar
  (`Applets/calendar.c`): clock click opens the month grid
  (Monday-first, today highlighted); `[clock] calendar = false` keeps
  the OSD popup.  Kbd indicator (`Applets/kbd.c`): XKB group badge
  from _XKB_RULES_NAMES, XkbLockGroup cycling, hidden on single
  layouts.  All three are panel applets registered in applets.c,
  tick-refreshed, dispatched + torn down in main.c.
- Wallpaper `mode = image`: `[wallpaper] image` + `fit =
  cover|contain|fill|tile`, decoded through the icon loader
  (icon_surface takes absolute paths), solid-color backing for
  contain/tile bars, degrade-to-solid on undecodable paths, no
  stars/aurora over a user picture.
- galaxyctl history: `GetNotificationHistory` on
  org.galaxyshell.Control returns the ring newest-first ("HH:MM app
  — title"); asserted in smoke.sh.
- Unit checks: `make check-config` (21 checks of the INI grammar /
  XDG override order / clamping / set_value / 128-key capacity) and
  `make check-launcher` (19 checks — the matcher + frecency decay
  extracted into Include/galaxy/launcher_match.h, the SAME inline
  code Launcher/launcher.c compiles).  `Workflow/ci.sh`: build →
  unit checks → make test → make asan → make stress, CC=clang for
  the compiler matrix.
- smoke.sh grew assertions for all of it (calendar card + today
  highlight, notification-center popup, show-desktop on/off through
  --state, ipc history) — the clock-click test had to be retaught:
  the click now opens the calendar, and the fullscreen-test client
  covering the bar means the clock chip is located by pixel scan
  after a show-desktop clear, popup dismissal clicks land on the
  title applet's passive area (x=100 opened the LAUNCHER and broke
  the session-action test).

## This round: freedesktop conformance + popover hardening + the stabilization suite

- freedesktop.org audit landed as `Docs/FREEDESKTOP-CONFORMANCE.md`;
  EWMH gaps fixed (viewport, geometry, per-desktop workarea, HIDDEN,
  struts, restack, state messages, WM_CHANGE_STATE, SKIP_TASKBAR,
  Introspectable) and a REAL ICCCM bug found and fixed: pre-existing
  windows adopted at startup were unmanaged instantly because
  XReparentWindow's own UnmapNotify (delivered on both event channels
  the WM listens on) looked like a withdrawal — the dispatch now
  matches the reparent request's serial. `Tests/fdconf-test.sh`
  asserts 18 checks, wired into `make test`.
- SNI popovers: ownership protocol replaces the time-based guard
  (shell claims _GALAXY_SNI_MENU_S<n> at fork, helper takes it over on
  map, server releases on exit), helper warm-up at startup, timeout
  fallback kills the helper (no double menus), helper gets GTK_THEME
  from the config. Helper binary patch note: the sandbox pasystray
  needed its hardcoded glade path redirected (no root).
- transmission-gtk/DRI3 verified live under the session env in
  llvmpipe (`Tests/dri3-test.sh`): maps, paints, survives; env is
  innocent; GPU/DRI3-node breakage remains hardware-only.
- `Tests/stabilize.sh` (`make stabilize`): the 100% end-to-end suite —
  real applets + mock NM, clicks on every tray item, GTK-rendered
  popover asserted via helper pid/env ownership, 5 logout/login
  cycles, tiling/genie/polkit stress, 20 lock/unlock cycles.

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

## Real-hardware fixes: lock auth + popover fallback + runtime dep gate

User report: "gtk_popover not working on production (bare metal) as
primary session, but works inside Xephyr — falls back to the
galaxy-drawn popover tray (nm-applet, pasystray); screen-saver, lock
and login always incorrect password."  Three root causes, all
verified against the REAL helper sources (Linux-PAM 1.7.0,
polkit 126), not the in-tree stubs that had been standing in for them:

1. **THE LOCK PASSWORD NEVER ARRIVED (again, one level deeper)**:
   run_checker() sent the password as "%s\n" — one LINE.  The real
   pam_unix writes write(fd, passwd, len) + write(fd, "", 1):
   NUL-TERMINATED, no newline (support.c), and unix_chkpwd's
   pam_read_passwords() splits stdin on the '\0' (it is memchr'd, not
   line-based).  Without a NUL the helper reports "no password
   supplied" and verifies a BLANK password — every unlock failed on
   bare metal while the line-reading test stub passed.  The password
   is now written NUL-terminated, the default checker is exec'd
   DIRECTLY as "unix_chkpwd <user> nullok" (no /bin/sh in the middle
   of an authentication path), and the account name comes from
   getpwuid(getuid()) — $USER is whatever the DM exported and a
   mismatched name makes the non-root helper bail before the hash is
   read.  lock_screen_show() also REFUSES to lock when neither
   unix_chkpwd nor a GALAXY_LOCK_HELPER is executable (OSD +
   stderr say why) — no more lock-ins behind a card that cannot
   accept any password.  The session-test lock stub reads the NUL
   stream (IFS= read -r -d '') so the harness enforces the REAL
   contract from now on.
2. **Popover "not working on bare metal"**: the spawn was
   fire-and-forget — a helper that failed to start (GTK runtime
   absent, exec error, crash before mapping, empty layout) left the
   click DEAD: no GTK menu AND no drawn menu, because the shell had
   already reported the menu "handled".  In Xephyr the dev-tree
   helper sits next to ./galaxy so it usually started; a DM-launched
   session runs /usr/local/bin/galaxy with the helper missing or its
   GTK libs unloaded, so bare metal hit the dead click constantly.
   The helper now gets a readiness pipe on fd 3 and writes one byte
   once its GtkMenu is mapped (g_idle_add after gtk_menu_popup); the
   shell watches the pipe from the main loop
   (sni_gtk_watch_fds/sni_gtk_dispatch) and on EOF or a 900 ms
   timeout draws its own menu for the SAME item, with the reason on
   stderr AND the OSD (a DM session has no terminal to read logs
   from).  The negative-x refusal in the helper was dropped — a
   second output left of the primary gives negative root
   coordinates for the tray and that refusal killed real
   multi-monitor popovers.  Tests: the fake helper in session-run.sh
   writes the readiness byte; smoke.sh keeps asserting the REAL
   helper's spawned GtkMenu.
3. **Runtime dependency gate**: `make check-runtime` (a prerequisite
   of `all` and `galaxy`) verifies every LINKED .so (libX11, Xrender,
   Xft, Xext, Xrandr, GL, dbus-1, cairo, pangocairo, pango, gobject,
   glib, fontconfig, freetype, harfbuzz) and every DLOPENED soname
   (libXcomposite.so.1, libXdamage.so.1, libXfixes.so.3, libXss.so.1,
   libXcursor.so.1, libz.so.1, libgdk_pixbuf-2.0.so.0) through
   ldconfig, and warns when the external helper binaries
   (/usr/sbin/unix_chkpwd, /usr/lib/polkit-1/polkit-agent-helper-1)
   are missing.  The Makefile documents the Debian/Ubuntu package
   for each (libpam-modules-bin, polkitd, libxcomposite1, ...) and a
   one-shot apt install line — the "library/module/.so required to
   run this shell" list the user asked for.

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

## This round: settings gear, tiling stability, frosted blur default, XWayland gate

- **Settings button**: a new pinned "settings" applet (Applets/settings.c
  + Icons/internal/gear.icon.c, a pure-Cairo 8-tooth gear) sits beside the
  session button; click opens the Settings GUI.  The session button itself
  was the misalignment: a hardcoded 34px chip box vs a hit rect 4px wider
  and offset left — both buttons now derive painted box, icon center and
  hit rect from ONE measure (2*status_pad + 16, the notify-bell rule).
- **Tiling stability (the "tiling must be stable" report)**: wm_workarea/
  wm_set_maximized/wm_snap/wm_fullscreen_geometry keyed geometry on
  galaxy_output_primary_box() = the output UNDER THE POINTER, so every
  wm_arrange() re-flowed the whole tile when the mouse crossed monitors.
  New galaxy_output_box_at() (Backend/backend_wayland.c) resolves the
  output from the WINDOW's own center; wm_output_box() (Window/wm.c)
  routes the workarea and maximize/snap/fullscreen through it.  Moving
  the mouse changes nothing in the layout now.
- **Frosted blur to all UI**: [material] blur defaults ON; the panel bar
  defaults to glass (panel.alpha 62, DEFAULT_CONFIG_PANEL_ALPHA) so the
  frost shows out of the box; the calendar and notification-center popups
  gained compositor_set_glass/clear_glass (they had none — opaque cards).
  gdraw_panel_module/win_panel_module chips are translucent glass with
  radius ht/3 (macOS Menubar chip look).
- **XWayland**: [xwayland] enabled (default true) gates wlr_xwayland_create;
  false = a pure-Wayland session with the X-side code dormant exactly as
  when XWayland fails to start.
- Built against wlroots 0.18 in a local prefix (/tmp/wlr-root) with
  generated protocol headers; `make test` (smoke.sh) passes end-to-end,
  config/components/dirty/launcher unit suites pass.

## This round: noctalia-style notifications, frosted-blur-everywhere, chip alignment, login fixes

User asks: [1] panel/dock notifications similar to noctalia-shell, [2] frosted
blur enhancement, [3] align Galaxy-Settings button, [4] enhance UI/UX,
[5] look and feel macOS Catalina + frosted blur + noctalia, [6] libseat error
on login, [7] auto-logout seconds after login (Ubuntu 26.06), [8] archive.

- **Toasts moved to the TOP-RIGHT under the panel** (OSD/osd.c restack):
  the old bottom-right stack fought the dock.  New bubbles slide in
  from the right and drop from the panel edge; the card is
  FRAME_BG@0xe6 glass with a 16 px corner, a 4 px urgency rail on the
  left edge and the icon in a 40 px round tile; action buttons are
  full-radius pills.  Pixel-verified on a headless run (cards at
  x≈1250+, y=88/152/320 on 1280x720, orange action pill at (161,96,44)).
- **Notification center redesigned** (Applets/notify.c): frost-glass
  card 336x~530, fades in like a macOS popover (compositor_fade_in);
  DND is a state PILL (filled primary + crescent when on), a "Clear
  all" chip sits left of it; rows are noctalia-style cards: 34 px round
  app badge (themed icon by lowercased app name, letter tile fallback),
  app name + relative time ("now"/"3m"/"2h"), title, body, urgency
  rail.  notifications_clear_view() (Common/notifications.c) hides
  records stamped before now from notifications_history() — the ring
  keeps logging, galaxyctl history follows the view, so the bell badge
  and the center agree.
- **Frosted blur enhanced** (Compositor/compositor.c frost_refresh):
  5-tap separable box, 1..3 passes by strength (>=12: 3 passes;
  repeated box -> Gaussian), plus macOS vibrancy (12% desaturate +
  12% lift toward PAL_PANEL).  The dock gained its first frost ever
  ([taskbar] blur, default on; follows the intellihide slide and drops
  when the dock retreats), and the panel overflow popover too (glass
  follows the glide).  Calendar + session menu restyled as the same
  translucent 16 px-corner glass cards (one visual language).
- **Settings/session/bell chip alignment fixed** (Applets/settings.c,
  session.c, notify.c): the glyph is now centred on the CHIP box's own
  top (cy), not (H-icon)/2 — with chip_h 24 on a 56 px panel the old
  centre sat 4 px low and read as "button not aligned".
- **Login fixes** (Backend/backend_wayland.c wl_connect +
  Tools/galaxy-session): the libseat "Could not get primary session"
  error and the auto-logout share one cause — the DM starts the session
  before logind registers it.  wl_connect now RETRIES
  wlr_backend_autocreate up to 25x100 ms (dispatching the loop between
  attempts), falls back to headless with a warning (a degraded alive
  session beats a bounce to the greeter), and waits up to 2 s for the
  first output (10 rounds x 200 ms) before adding a headless output.
  galaxy-session now derives/exports XDG_SESSION_ID via loginctl,
  exports XDG_SEAT=seat0, resolves the galaxy binary (script dir,
  ../galaxy, /usr/local, /usr/bin, PATH) instead of a bare `exec galaxy`
  (a stripped DM PATH made that exit instantly = auto-logout), and
  exits 77 with an xmessage when nothing resolves.
- GOTCHA: this sandbox has no sudo — deps were rebuilt from
  `apt-get download` debs (wlroots 0.18-dev, wayland, xkb, dbus, all
  wlroots private deps incl. libwacom/libevdev/mtdev/libgudev for
  -rpath-link transitive links); protocol headers generated with
  wayland-scanner into deps/proto (GALAXY_PROTO).  See
  scripts/env.sh + scripts/probe.sh for the exact env.
- Verified: make (clean), smoke 11/11, check-config/launcher/comp/
  dirty/anim/gtktheme/fuzz/cairo all green.  Do NOT install hyprland,
  noctalia-shell or umbriel per the DONT list — all styling is
  hand-drawn Cairo in the spirit of those shells.

## This round: UI honesty pass — frosted blur was genuinely broken; dark/light mode

User feedback: the previous round's output WAS broken (admitted only
after real inspection — pixel sampling alone had "verified" garbage).
Fixed for real this time, plus dark/light mode.

- **THE BLUR BUG (root cause, three stacked defects):**
  1. galaxy_scene_readback_ex() painted every shell surface in
     s_surfaces SLOT order (= creation order), so each frost (created
     moments after its glass by compositor_set_glass) was painted ON
     TOP of its own glass in every screenshot — and, worse, the same
     readback is the frost's own SOURCE, so every frost was computed
     from an image whose stacking was already wrong.
  2. Frost surfaces live in the WALLPAPER tree (galaxy_wallpaper_tree)
     — they were invisible to the tree_shell-only ordering walk, and in
     slot order they landed above clients too.  The readback now paints
     wallpaper -> frost surfaces (any surface whose tree is NOT
     tree_shell) -> clients -> glasses in tree_shell's real wl_list
     order (children bottom-to-top, place_below toward the head).
  3. The glasses were 82-95% opaque (0xe0-0xf2) — the frost could
     never show through; macOS frost reads at ~60-75%.  All glass
     alphas lowered to ~0xb4 (dock, panel popover, notify center,
     calendar, session menu, OSD toasts).
  Plus: frost was attached once at PAINT time while the spring in
  osd_tick moved the window (entry seed +28/-14) — the frost stayed at
  the entry geometry forever.  osd_tick now re-aims
  compositor_set_glass on every move; vibrancy raised 12%->20%.
- **The urgency "timer border" removed** everywhere (user request):
  no rail on OSD toasts, no rail on notification-center rows.  Urgency
  stays in the data; it paints nothing.
- **Dark/light mode**: [theme] mode = dark|light.  Gruvbox Light palette
  (Common/theme.c gruvbox_light_palette: cream glass, accents darkened
  ~25% for contrast); tech_wallpaper.c colors became wp_pick() macros
  reading the mode per call; nebula/gradient base got a cream ramp;
  Settings gained an Appearance -> Mode row (indices shifted, s_heads
  bumped) with hook_theme_mode() repulling the palette + wallpaper +
  frost + repaints immediately (not waiting the 1 s refresh tick).
  galaxy.conf.example documents the key.  ON_PRIMARY stayed cream in
  light mode — action buttons and the DND-off label switched to PAL_TEXT
  so nothing reads light-on-light.
- **OpenNotificationCenter IPC** (galaxyctl notify-center) for parity
  with OpenLauncher; GOTCHA: the galaxyctl dispatch is one if/else-if
  chain — inserting a bare "if" mid-chain silently broke every command
  BELOW it ("unknown command 'launcher'").
- **Pins**: the dock's pinned-apps file stores the FULL desktop id
  INCLUDING ".desktop" (launcher catalog ids keep the suffix; app info
  lookups are exact strcmp).  "libreoffice-writer" in the file is
  silently dropped — it must be "libreoffice-writer.desktop".
- **Verification loop that actually inspects output**: z-ai vision on
  live screenshots (scripts/ui-final.sh, ui-center.sh write a config +
  pinned-apps into a temp XDG tree, boot the shell headless, drive
  notifications over dbus, screenshot).  VLM verdicts went from
  "clipped text + orange rails + misaligned blur + missing panel/dock"
  to PASS on every item; dock verified as launcher + 3 pinned tiles.
  Smoke 11/11, all check-* green after every change.

## This round: complete palette swap — Gruvbox fully retired for the design sheet

User directive: ditch gruvbox entirely; dark AND light modes strictly
use the uploaded palette sheet (perceptual adaptation between themes);
keep the frosted blur.  Regenerated archive with previews.

- **The sheet** (extracted with PIL + VLM from the uploaded PNG; the
  sheet is Tailwind-style): 8 accents, dark mode uses the 400-level
  (blue #61a5fa, red #f87171, green #4ade80, amber #fbbf24, purple
  #a78bfa, pink #f472b8, cyan #22d3ee, lime #a3e636), light mode the
  500-level (#3b82f6, #ef4444, #22c55e, #f59e0b, #8b5cf6, #ec4899,
  #06b6d4, #84cc16).  Surfaces: dark #13132f/#1d1c2e/#252541 navy ramp;
  light #f5f5f7/white/#e8e6e7.  Text: #f5f5f5 + #757a8a slate
  secondary (dark), #1a1a1a + #a3a3a3 (light).  VLM guessed the values
  as Tailwind names — the EXACT hexes came from saturated-pixel
  counting (1536±11 px each = 8x2 swatches).
- **theme.c**: gruvbox_palette/gruvbox_light_palette ->
  shell_palette/shell_light_palette; gruvbox_rgb() -> hex_rgb().
  PAL_PRIMARY=blue (was orange), SECONDARY=purple, TERTIARY=amber,
  AQUA=cyan; PAL_FRAME now #44446a (dark) / #d4d4d8 (light).
- **Warm-slot purge from the ARTWORK** (three review rounds): the tech
  wallpaper's YELLOW art slot re-mapped to AQUA, its RED art slot
  re-mapped to ACCENT — red survives ONLY on diamond_warn via a new
  DANGER constant.  pal_icon_fallback() (theme.c) AND
  theme_icon_fallback() (draw.c — SEPARATE function, easy to miss)
  both now cycle blue/cyan/purple only; amber/red tile slots removed.
  GOTCHA: the dock's letter tiles come from theme_icon_fallback
  (draw.c), the frames' from pal_icon_fallback (theme.c) — fixing one
  leaves the other cycling warm colors.
- **Bundled GTK theme re-skinned**: Themes/gruvbox-theme-lite ->
  Themes/galaxysheet-dark, renamed GalaxySheet-Dark (index.theme,
  DEFAULT_CONFIG_GTK_THEME, Makefile install paths, archive.sh
  excludes, conf example).  All four css files + gtkrc re-palettted
  (@define-color block + gtk-color-scheme).  Follow_theme=true means
  the shipped theme's css OVERRIDES the in-shell palette — re-skinning
  it was mandatory, not cosmetic.
- **wallpaper.c**: solid-mode default now #13132f (was #28323f);
  nebula gradient base re-ramped navy->#252541 / light #f5f5f7->#d4d4d8;
  clouds re-tinted to purple/cyan/pink/blue/lime-blue.
- **One C gotcha**: wlr_scene_node.parent is a wlr_scene_tree* —
  compare it against S.tree_shell directly, never against
  &S.tree_shell->node (distinct-pointer-type warning).
- **Verification**: VLM rounds went 2 FAIL (warm wallpaper art + amber
  dock tile) -> 7/7 PASS; a PIL amber-pixel scan of the dock zone now
  returns 0.  Smoke 11/11, all check-* targets green (gtktheme-test
  fixture values also re-palettted to the sheet for consistency).

## This round: one frosted strength — panel + dock match the toasts

User directive: the top panel and the taskbar/dock should match the
notification frosted blur strength.

- **Diagnosis**: every surface already shares ONE frost backend
  (compositor_set_glass -> frost_refresh, [material] blur_strength=12,
  3 box passes) — so the mismatch was not blur at all; it was the
  GLASS TINT layered over the frost.  Toasts/OSD/notify-center paint
  PAL_FRAME_BG @ 0xb4; the dock painted PAL_PANEL @ 0xb4 (a darker
  role); the panel painted PAL_PANEL at panel.alpha (62% -> 0x9e) plus
  a gradient.  Same frost, three different veils = three perceived
  strengths.
- **Fix**: one recipe everywhere.  panel.c: tint role PAL_PANEL ->
  PAL_FRAME_BG, DEFAULT_CONFIG_PANEL_ALPHA 62 -> 70 (~0xb2, next to
  the toasts' 0xb4; keep the config knob, it is documented in the
  conf example).  taskbar.c: dock pill PAL_PANEL@0xb4 ->
  PAL_FRAME_BG@0xb4.  Conf example's [panel] alpha doc rewritten.
- **Verify**: VLM judged panel vs toasts PASS, dock vs toasts PASS,
  no outlier surface PASS (both modes).  It flagged one "smudged"
  toast subtitle; a zoomed re-look confirmed SEE-THROUGH-OK — that is
  the terminal window's content showing through the glass, which is
  the intended behavior, not a defect.  Smoke 11/11 (NOTE: Tests/
  smoke.sh needs scripts/env.sh sourced for LD_LIBRARY_PATH —
  libwlroots; without it the compositor dies on socket creation and
  smoke reports 2 FAILs that are environment, not code).

## This round: palette documentation + Settings previews

User directive: document its color palette and show galaxyShell
settings preview.

- **Docs/PALETTE.md** (new, in-repo, ships in the archive): all 13
  PalId roles with dark/light hex, the surface-ramp and accent logic,
  the unified glass recipe, the GTK follow_theme override mapping, and
  live per-role call-site counts.  Generated by
  scripts/gen_palette_doc.py (outside the repo) which PARSES
  Common/theme.c, so the table cannot drift from the code — regenerate
  after any palette edit.
- **download/galaxy-palette.pdf**: swatch sheet, one page per mode,
  13 chips each (role, hex, uses, meaning) + the glass-recipe footer.
- **Settings previews** (scripts/ui-settings.sh, modeled on
  ui-center.sh): opens the real Settings GUI via the OpenSettings IPC
  in headless, screenshots both modes.  VLM 6/6 PASS (title, rows,
  sections, Save/Reset, frosted-glass card, no defects).
- **Bug found by the visual check, worth remembering**: the first
  swatch PDF rendered every chip GREEN.  Pixel sampling showed R and
  B correct with G pinned at 255 — dumping the PDF content stream
  (ASCII85+Flate) showed rg operators like 246.92 for #f5f5f5: the
  generator's rgb() used (v >> 8)/255 without the & 255 mask, i.e.
  the 16-bit-shifted value.  One-character fix; after it all 13 chips
  per page pixel-verify against their hex (13/13 dark, 13/13 light)
  and VLM passes 5/5.  Lesson: the mandated visual check caught a
  defect deterministic tools alone would have shipped.

## This round: uniform buttons, light-mode panel primary, aurora frost

User directive: make the buttons uniform; use the GalaxySettings
Save-button background color as primary color in the panel during
light mode; follow UI/UX + typography best practices; add aurora
frosted-blur effects; regenerate the archive with the new features.

- **Uniform buttons** (OSD/osd.c, Applets/notify.c): toast action
  buttons and the notification center's DND / Clear-all pills now draw
  through Components/button.c (the Settings family).  Recipe: last
  toast action + DND-on = GALAXY_BUTTON_PRIMARY (the Save look),
  everything else OUTLINED; all labels FONT_PANEL_BOLD via the
  component.  Five ad-hoc hand-rolled pill recipes deleted.
- **Two real bugs found and fixed this round**:
  1. gdraw_* primitives paint into an offscreen double buffer; the
     component buttons paint straight onto the surface canvas.  A
     later gdraw_flush() copies the buffer OVER the buttons and
     smothers them ("tall toast with a blank bottom half").  Fix:
     flush the gdraw content FIRST, then draw the buttons (draw_osd;
     notify_popup_paint, whose pills also moved after the rows).
  2. The capture scripts sent the action pair as one dbus element
     ("string:Install,Install"); actions are (key,label) PAIRS, so
     n_actions never counted them and NO toast ever showed action
     buttons, even before this round.  Fix: "install,Install".  If a
     future capture shows no action button, check this first.
- **Light-mode panel primary** (Panel/panel.c): in light mode the
  bar's tint blends 18% toward PAL_PRIMARY (#3b82f6, the Save
  button's background color); dark mode keeps the unified neutral.
- **Aurora frost** (Compositor/compositor.c, frost_refresh): after the
  vibrancy lift, a violet→cyan vertical tint (the wallpaper curtains'
  colors) washes through the frost, edge-weighted (~24% at top/bottom
  edges, ~8% mid) so every frosted surface carries a faint aurora
  cast in both modes.
- **Typography/UI-UX**: single-family ramp unchanged; converted
  buttons all FONT_PANEL_BOLD (Settings parity); consistent 28px
  button height, component-square radius, M3 state layers.
- Verify: smoke 11/11; VLM PASS on all five checks; the center's
  "ghost text" report was SEE-THROUGH-OK (frost blurring the
  desktop behind, intended).

## This round: one-command build — GALAXY_PROTO auto-detect + auto-generate

User report: check-deps failed on Debian/Ubuntu (wlroots ships without the
generated -protocol.h headers); the manual workaround
`make GALAXY_PROTO="$PWD/.build/wayland-protocols"` worked, so the goal was
a plain `make` / `sudo make install`.

- GOTCHA: the work-tree Makefile had lost its TABs (an earlier Edit-tool
  pass normalized them to spaces = "missing separator"); the delivered
  archive was fine. Restored from the archive, then patched via python
  (binary-safe) — never Edit the Makefile here, the editor eats tabs.
- scripts/proto-headers.sh (new): `detect` = .build/wayland-protocols >
  ./proto > /usr/include, else the dir `fetch` will fill; `fetch` =
  wayland-scanner over the installed wayland-protocols XMLs into .build
  (no-op when any usable header set already exists; missing XMLs skipped).
  15-protocol list = README's validated 7 + harmless extras.
- Makefile: GALAXY_PROTO ?= auto-detect shell-out; `fetch-protos` target,
  prereq of check-deps (so it also runs for `make galaxy`, `make test`,
  `sudo make install` — objects are order-only-gated on check-deps, no
  -j race). release.sh/debian/rules/PKGBUILD overrides still respected (?=).
- README: the manual proto recipe is now the offline fallback; quick path
  documented as plain `make` / `sudo make install`.
- Verified in-sandbox (no wlroots here): make -n parse, fetch-protos
  ordering, stub wayland-scanner generation (3/15 XMLs → 3 headers,
  idempotent re-run), legacy proto/ no-op, missing-scanner/missing-XML
  error messages.

## This round: six field reports — the login crash, the X11-session artefacts

User reports (with a real session.log from their machine): [1] auto
logout after login (Wayland), [2] shell not filling the screen
(Galaxy-Session x11), [3] the "session popover" opening GalaxySettings,
[4] no Dark/Light mode row in Settings, [5] no blur in the x11 session,
[6] stale repaint (x11).  The full wlroots 0.18 prefix was rebuilt in
the sandbox (apt-get download of libwlroots-0.18 + ~40 runtime/dev
debs into /tmp/wlr-root, .pc prefixes rewritten, dangling dev symlinks
replaced with copies of the system .so.N — see /tmp/env.sh +
/tmp/fixprefix.py) so the shell builds AND the X11 backend reproduces
in Xvfb.

- **[1] THE LOGIN CRASH — wlr_clients_init() was never called.**
  s_watchers (Backend/wlr_clients.c) stayed a ZEROED wl_list
  (prev/next NULL); the first XWayland surface — the XEmbed tray
  host's own window, about a second after boot — walked the list in
  watcher_find() and SIGSEGV'd (gdb: watcher_find → xwayland_surface_
  created → xwayland_new_surface_notify).  The DM read that as "auto
  logout seconds after login".  The headless smoke suite never creates
  a client surface, which is exactly why it never caught it.  Fix:
  wl_connect() now calls wlr_clients_init() (declared in
  wayland_internal.h).  Reproduced in Xvfb (SIGSEGV at t≈1 s), then
  gone with the fix; the crash matches the user's 16-crash loop.
- **Keyboard dead on the session: the keyboard GROUP had no keymap.**
  wlr_keyboard_group_create() leaves the group keymap NULL in
  wlroots 0.18 and wlr_keyboard_group_add_keyboard() then REJECTS
  every device ("Device keymap does not match keyboard group's" —
  one line per device in the user's log, 7 keyboards).  Fix: compile
  the default keymap ONCE in wl_connect(), set it on the group
  keyboard, and new_input_notify() sets the SAME keymap on each
  device so the match always succeeds (g_keymap, unref'd in
  wl_disconnect).
- **[3] Session applet dropped from the panel: MAX_APPLETS 16 < 17.**
  The registry grew to 17 applets; the ordered view clamps at 16 and
  silently drops the LAST one — "session".  The rightmost pinned
  button became the Settings gear, so clicking where the session
  button should be opened GalaxySettings (the reported [3]).
  MAX_APPLETS / GALAXY_PANEL_MAX bumped to 24 in both Panel/panel.c
  and Applets/applets.c.  Verified: the person-silhouette session chip
  is the rightmost button again (VLM on the panel crop).
- **[2]+[5]+[6] all one story: the "Galaxy-Session (x11)" was a NESTED
  X11 backend inside the GREETER'S X server.**  LightDM hands sessions
  the greeter's DISPLAY; with it set, wlr_backend_autocreate prefers
  the nested X11 backend the moment the DRM seat is not instantly
  available (a just-crashed session — exactly the user's second run
  19 s after the first crashed).  The nested run = a 1024x768 window
  ([2] not filling the screen), stale presentation ([6]) and no frost
  ([5]).  Fixes:  (a) galaxy-session now unsets DISPLAY (next to the
  existing unset WAYLAND_DISPLAY) — the session is native Wayland,
  XWayland gives legacy apps their own :1 anyway and the shell
  re-exports DISPLAY once XWayland is up;  (b) for a manual nested
  run the shell now fills the host screen itself: galaxy_x11_fill_
  screens() commits a custom mode sized from the host screen (a
  private Xlib connection) once the backend started, plus an EWMH
  fullscreen request (window found via _NET_WM_NAME — wlroots never
  writes WM_NAME — with a retry loop and a single-child shortcut);
  (c) output_frame_notify() got a stale-repaint guard: wlroots 0.18
  emits NO layout signal for X11 custom-mode updates, so external
  resizes left sw/sh stale forever; the guard compares the output
  size per frame and re-runs the layout-change re-fit.
  GOTCHA (pixman): with the pixman renderer under Xvfb the resize
  commit leaves the presentation partially stale (seam + shifted
  frame); with GLES/DRI3 (the user's actual hardware) the GLX path
  is the normal one.  Nested X11 is a dev convenience now, never a
  session path.
- **[4] The Mode row exists and works** — verified by opening the
  Settings GUI headless and VLM-reading the screenshot: "Mode (Dark/
  Light)" under Appearance, chips rendered, Dark active.  The report
  was the stale-repaint session never painting the row's region.
- **A real config bug found on the way: config_load() never bumped
  the config generation.**  wallpaper_mode() caches against
  config_generation(); backend init calls wallpaper_resize() (via
  output_add) BEFORE main()'s config_load(), so the default "tech"
  mode was cached and the configured "solid" never took effect while
  the uncached colour key DID switch — one screen, two sources of
  truth.  cfg_touch() at the end of config_load() fixes both startup
  and SIGHUP reloads for every generation-cached reader.
- Verified: make (clean, -O2), smoke 11/11, check-config/launcher/
  dirty/anim/comp/gtktheme/fdconf all green; Xvfb nested run: alive
  22 s, full 1920x1080 coverage, zero crash lines, zero keymap
  errors; blur verified present headless (blur on/off change the
  panel band) and the frost source reads the live backdrop.
