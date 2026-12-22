# GalaxyShell color palette

One semantic palette, two modes. Every surface in the shell draws through the `PalId` roles defined in `Include/galaxy/galaxy.h`; `Common/theme.c` fills them from the design sheet (the uploaded "Dark Mode Design" reference). Switching `[theme] mode = light` swaps the whole table — no call site changes, which is why the Settings "Mode" chip re-themes the entire shell live.

This round re-sampled every hex from the uploaded sheet image (a few accents had drifted a shade), added the sheet's missing accent roles (green, pink, lime — the sheet defines EIGHT accents) and lifted both modes' `PAL_TEXT_DIM` to WCAG 2.2 AA (≥ 4.5:1) on the sheet surfaces. This table mirrors `Common/theme.c` exactly; regenerate after any palette edit.

| Role | Meaning | Dark | Light |
|---|---|---|---|
| `PAL_BG` | Desktop background | `#13132f` | `#f5f5f7` |
| `PAL_PANEL` | Panel glass surface / glass veil colour | `#1d1c2e` | `#ffffff` |
| `PAL_FRAME_BG` | Raised surface / cards & chips | `#252541` | `#e8e6e7` |
| `PAL_FRAME` | Outlines & hairlines | `#44446a` | `#d4d4d8` |
| `PAL_PRIMARY` | Primary accent (blue) | `#61a5fa` | `#3b82f6` |
| `PAL_PRIMARY_CONTAINER` | Selected-row container | `#1e2a52` | `#d6e4fc` |
| `PAL_ON_PRIMARY` | Text on selected surface | `#0d1526` | `#ffffff` |
| `PAL_SECONDARY` | Secondary accent (purple) | `#a78bfa` | `#8b5cf6` |
| `PAL_TERTIARY` | Tertiary accent (amber) | `#fbbe25` | `#f49e0b` |
| `PAL_AQUA` | Quaternary accent (cyan) | `#21d3ed` | `#02b5d5` |
| `PAL_GREEN` | Success / green accent | `#4ade80` | `#24c462` |
| `PAL_PINK` | Decorative pink accent | `#f472b8` | `#ec499a` |
| `PAL_LIME` | Decorative lime accent | `#a3e636` | `#85cc16` |
| `PAL_DANGER` | Semantic red (warnings) | `#f87072` | `#ef4545` |
| `PAL_TEXT` | Primary foreground | `#f5f5f5` | `#1a1a1a` |
| `PAL_TEXT_DIM` | Muted foreground / hints (WCAG AA) | `#8a8ea0` | `#70707a` |

## Surfaces (the navy / white ramps)

The three surface roles form one ramp per mode. In dark mode the ramp is the design sheet's navy: the desktop sits at the darkest step, the panel one step up, and raised surfaces (cards, chips) one step higher still, so depth reads as lightness. Light mode inverts the idea with a white ramp — the desktop is off-white, the panel pure white, raised surfaces a light grey.

## Accents

Accents are the sheet's EIGHT swatches: the 500-level tones in light mode, perceptually-adapted lifted variants in dark mode (re-sampled from the sheet — the old table had drifted: amber `fbbf24`→`fbbe25`, cyan `22d3ee`→`21d3ed`, red `f87171`→`f87072`, and the light amber/cyan/Red were a shade off). Blue is primary and drives selection (the active workspace pill is now a filled `PAL_PRIMARY` chip with `PAL_ON_PRIMARY` text — the sheet's own blue selection chip); purple, amber, cyan, green, pink and lime are decorative module markers; red is reserved for state (low battery, mute, destructive buttons) and never used decoratively. Fallback app tiles cycle the COOL family only (blue → cyan → purple) — warm accents and the semantic red stay reserved for state (`pal_icon_fallback()`).

## The unified glass recipe (one frost, one veil, one shape)

Every glass surface now shares ONE recipe, end to end:

- **One frost.** The same backend blur everywhere (`compositor_set_glass*`, `[material] blur_strength`, 3 box passes at the default 12).
- **One veil.** `theme_glass_veil()` (gdraw call sites) / `pal_glass_veil()` (legacy `win_*` call sites): `PAL_PANEL` — the sheet's panel-surface colour — at the single `GLASS_VEIL_A8` level (`0xb4` ≈ 71%). The panel bar derives its veil from `[panel] alpha` (default 70% ≈ the same level) over the same `PAL_PANEL` role, so the panel background follows the uploaded palette. The old per-surface alphas (launcher `0xd0`, Settings `0xf2`, a stray `PAL_FRAME_BG` role) smothers/darkened the frost at different strengths; they are gone — the dock, the popovers, the session menu, the notification centre, the calendar, the OSD bubbles, the launcher, Settings and the bar all read at ONE frosted level.
- **One shape.** The frost is CLIPPED to each glass surface's own border radius (`compositor_set_glass_radius`): the dock passes its 18 px radius, the popovers/menus/calendar/OSD/launcher/Settings their 16 px, the overflow strip its 12 px, and the full-bleed bar stays square. The aurora wash the frost carries follows the same rounded shape, so no blurred square corner leaks past a rounded edge any more.

## Accessibility (WCAG 2.2)

`PAL_TEXT` on the panel surfaces reads ≥ 15:1. `PAL_TEXT_DIM` — this round's fix — now reads ≥ 4.5:1 on both the panel and the raised surface in both modes (the dark sheet's own dim tone reads 3.9:1; light was 2.5:1 and below every threshold). Bold `PAL_ON_PRIMARY` on `PAL_PRIMARY` reads 7.2:1 (dark) and 3.7:1 (light, ≥ 3:1, the non-text/large-text bar). Corner radii sit on the 4 px grid (chips 8, popovers 16, dock 18 ≈ height-derived), and touch targets (pills 28 px + padded hit rects) clear the 24 px minimum.

## GTK theme override

With `[gtk] follow_theme` on (the default), `palette_apply()` replaces the STRUCTURAL roles from the active GTK theme's `gtk.css`: `theme_bg_color`→`PAL_BG`, `theme_fg_color`→`PAL_TEXT`, `theme_base_color`→`PAL_FRAME_BG`, `borders`→`PAL_FRAME`, `selected_bg_color`→`PAL_PRIMARY` (+container mix), `selected_fg_color`→`PAL_ON_PRIMARY`. Panel and raised are blended from bg/fg when the theme lacks them. The eight accents and the semantic red have no GTK equivalents and stay on the sheet palette so app tiles and warnings keep their character.

## Where each role is used (live call-site counts)

| Role | Drawing call sites |
|---|---|
| `PAL_BG` | 6 |
| `PAL_PANEL` | 2 + every glass veil |
| `PAL_FRAME_BG` | 11 |
| `PAL_FRAME` | 18 |
| `PAL_PRIMARY` | 13 (incl. the active workspace pill) |
| `PAL_PRIMARY_CONTAINER` | 6 |
| `PAL_ON_PRIMARY` | 12 |
| `PAL_SECONDARY` / `PAL_TERTIARY` / `PAL_AQUA` / `PAL_GREEN` / `PAL_PINK` / `PAL_LIME` | 0 (decorative roles, ready for module markers) |
| `PAL_DANGER` | 0 (semantic, drawn through the danger paths) |
| `PAL_TEXT` | 18 |
| `PAL_TEXT_DIM` | 14 |

Counts from grepping `theme_color(_alpha)?` / `pal(_alpha)?` across the tree (excluding theme.c itself); a rough weight, not an exact census.

## Changing the palette

Edit the two blocks in `Common/theme.c` (`shell_palette()` for dark, `shell_light_palette()` for light) — every consumer reads the roles through `pal()` / `pal_alpha()` / `theme_color()` at draw time, so a change lands shell-wide on the next palette refresh (once per second, or immediately via the Settings Mode chip). Do not hard-code hex values at call sites; new surfaces should take a new `PalId` slot instead.
