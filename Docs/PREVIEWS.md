# GalaxyShell — previews

Regenerated this round from LIVE compositor captures — the previous
round's files were design renders by necessity (that sandbox had no
wlroots); this round rebuilt the full wlroots 0.18 build environment,
so every image below is a real screenshot taken through the shell's own
composited readback (`galaxyctl screenshot`), pixel-checked (non-blank,
panel band painted over the wallpaper, dock band present).

## This round: the production session captures

| File | Shows |
|---|---|
| `production-wayland-session.png` | **The primary Wayland session, live.** 1280x720 captured mid-session through the real login path: `Tools/galaxy-session` started it the way a display manager does (minimal env, no greeter `DISPLAY`), the panel and dock initialized, the Control IPC answered, and the session logged out cleanly with `exit=0`. From `Tests/production-smoke.sh` (`wayland` phase). |
| `production-x11-nested.png` | **The X11 side, live.** 1920x1080: the shell running nested inside an X server (Xvfb stands in for an X11 desktop) — the development path for X11, filling the whole host screen via `galaxy_x11_fill_screens()`, no crash or keymap-error lines, graceful SIGTERM shutdown. From the `x11nested` phase. X11-only *apps* additionally go through the shell's own XWayland in the native session. |
| `production-headless-smoke.png` | **The `make test` gate capture.** 1280x720 from the headless smoke run (boot, GetState, workspaces, DND, launcher toggle, screenshot, SIGTERM — all green). This is the re-take the previous round's table asked for: compare it against `shell-running.png` below. |

## Previous round: the design renders (kept for reference)

The frost/palette/glass work was rendered without a wlroots session, so
these remain faithful design renders of the paint recipes — now
cross-checkable against the live captures above.

| File | Shows |
|---|---|
| `frost-corner-radius.png` | **The reported bug and its fix.** Left (before): the blurred backdrop was a square sheet that leaked past every rounded corner of the glass card. Right (after): `compositor_set_glass_radius()` + the rounded clip in `frost_refresh()` end the frost (and the aurora wash) exactly at the rounded edge. Magnified corner insets included. |
| `palette-and-pills.png` | **The palette follows the uploaded design sheet exactly.** All eight accents + the surface ramps, dark and light; the WCAG 2.2 AA text-dim fix; the panel before/after — the active workspace pill is the sheet's blue selection chip (`PAL_PRIMARY` + `PAL_ON_PRIMARY`), the panel background reads the sheet's panel surface (`PAL_PANEL`). |
| `unified-glass-level.png` | **One frosted blur level for every element.** Before: the launcher (veil `0xd0`) and Settings (`0xf2`) smothered their frost — three visible blur strengths. After: every glass surface paints the one veil (`theme_glass_veil()` — `PAL_PANEL` at `0xb4`) over the same frost, all radius-clipped. |
| `shell-running.png` | **The shell running, as its code paints it.** A full 1920x1080 desktop through the real recipes (aurora wallpaper -> 14px frost -> vibrancy -> aurora wash -> `PAL_PANEL` veil @ `0xb4` -> radius clip): the top panel with workspace pills, SystemTray icons and clock; the Launcher overlay with search + app grid; the GalaxyShell Settings window; a notification toast; and the volume OSD. |

See also `Docs/LOGIN-MANAGERS.md` (what each smoke phase maps to on
Greetd/SDDM/GDM/LightDM), `Docs/PALETTE.md` and
`Common/style.md`, and `MEMORY.md`'s latest round entry for the
change-by-change rationale.
