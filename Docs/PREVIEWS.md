# GalaxyShell — this round's enhancement previews

Design previews of the changes landed this round (the radius-aware aurora
frost, the sheet-exact palette, the one-level glass veil, the UI/UX +
typography pass). They are faithful renders of the recipes the C code now
paints — same hex values, same alphas, same radii as `Common/theme.c`,
`Compositor/compositor.c` and the call sites — not live compositor
screenshots (they were rendered without a wlroots session; the next smoke
run should re-take `Tests/artifacts/wayland-desktop.png` and compare).

Render note: the first cut of these previews placed the glass over a dark
starfield, where a frost reads as plain darkness and no before/after
difference was visible (confirmed by a VLM review pass). They were rebuilt
over a bright, high-contrast backdrop (vivid aurora curtains + a mock app
window under every glass card), with 3x corner-zoom callouts anchored to
the real card corners, edge-to-edge veil comparison cards, and every
swatch labelled. Same recipes, provable pixels.

| File | Shows |
|---|---|
| `frost-corner-radius.png` | **The reported bug and its fix.** Left (before): the blurred backdrop was a square sheet that leaked past every rounded corner of the glass card. Right (after): `compositor_set_glass_radius()` + the rounded clip in `frost_refresh()` end the frost (and the aurora wash) exactly at the rounded edge. Magnified corner insets included. |
| `palette-and-pills.png` | **The palette follows the uploaded design sheet exactly.** All eight accents + the surface ramps, dark and light, with the corrected hexes and the new green/pink/lime roles; the WCAG 2.2 AA text-dim fix; and the panel before/after — the active workspace pill is now the sheet's blue selection chip (`PAL_PRIMARY` + `PAL_ON_PRIMARY`), the panel background reads the sheet's panel surface (`PAL_PANEL`). |
| `unified-glass-level.png` | **One frosted blur level for every element.** Before: the launcher (veil `0xd0`) and Settings (`0xf2`) smothered their frost — three visible blur strengths. After: every glass surface paints the one veil (`theme_glass_veil()` — `PAL_PANEL` at `0xb4`) over the same frost, all radius-clipped. |
| `shell-running.png` | **The shell running, as its code paints it.** A full 1920x1080 desktop through the real recipes (aurora wallpaper -> 14px frost -> vibrancy -> aurora wash -> `PAL_PANEL` veil @ `0xb4` -> radius clip): the top panel with workspace pills, SystemTray icons and clock; the Launcher overlay with search + app grid; the GalaxyShell Settings window (CSD title bar, toggles, sliders); a notification toast; and the volume OSD. Rendered without a wlroots session (the sandbox cannot install it), so it is the paint pipeline of the C code, not a live compositor capture — the next smoke run's `wayland-desktop.png` should be compared against it. |

See also `Docs/PALETTE.md` (the palette as it now stands in code),
`Common/style.md` (the style reference, refreshed for the sheet palette and
the unified glass recipe) and `MEMORY.md`'s latest round entry for the
change-by-change rationale.
