# GalaxyShell style reference

Extracted from the shell's C source (`HolliShake/galaxy-shell`, `dev`). It describes the shell's own drawing, not the GTK theme. Use it as the target when editing `gtk.css`. Updated for the sheet-palette round (see `Docs/PALETTE.md`, `Docs/PREVIEWS.md`).

Sources: `Common/theme.c`, `Common/draw.c`, `Include/galaxy/default_config_value.h`, `Components/`, `Panel/`, `Applets/`, `Launcher/`, `OSD/`, `Window/frames.c`, `Taskbar/`, `Settings/`, `Compositor/`.

## 1. Palette (the design sheet — dark mode; light mode swaps to the sheet's light tones)

| Role | Hex | Used for |
|---|---|---|
| `BG` | `#13132f` | background; scrim |
| `PANEL` | `#1d1c2e` | top panel, glass veil colour (`theme_glass_veil`), window title bars |
| `FRAME_BG` | `#252541` | raised surfaces: menus, popups, OSD, cards |
| `PRIMARY_CONTAINER` | `#1e2a52` | selected or active row and chip |
| `FRAME` | `#44446a` | borders, separators |
| `TEXT` | `#f5f5f5` | foreground |
| `ON_PRIMARY` | `#0d1526` | text on `PRIMARY` |
| `TEXT_DIM` | `#8a8ea0` | secondary and disabled text (WCAG AA ≥ 4.5:1) |
| `PRIMARY` | `#61a5fa` | accent: blue — selection, active workspace pill |
| `SECONDARY` | `#a78bfa` | purple |
| `TERTIARY` | `#fbbe25` | amber |
| `AQUA` | `#21d3ed` | toggle on, healthy status |
| `GREEN` | `#4ade80` | success (light `#24c462`) |
| `PINK` | `#f472b8` | decorative (light `#ec499a`) |
| `LIME` | `#a3e636` | decorative (light `#85cc16`) |
| `DANGER` | `#f87072` | destructive, error (light `#ef4545`) |

Light mode (`[theme] mode = light`): `BG #f5f5f7`, `PANEL #ffffff`, `FRAME_BG #e8e6e7`, `FRAME #d4d4d8`, `TEXT #1a1a1a`, `TEXT_DIM #70707a`, `PRIMARY #3b82f6`, `SECONDARY #8b5cf6`, `TERTIARY #f49e0b`, `AQUA #02b5d5`, `DANGER #ef4545` (see `Docs/PALETTE.md`, which mirrors `Common/theme.c`).

Window controls only: close uses `DANGER`, minimize `TERTIARY`, maximize `GREEN`-family `AQUA`. Hover glyph darkens to `FRAME_BG`.

## 2. Typography (defaults; `galaxy.conf [fonts]` can override)

- UI: `DejaVu Sans` 10pt. Mono: `DejaVu Sans Mono`.
- Body, menu rows, panel text: 10pt regular.
- Workspace chips, section headings: 10pt bold.
- Window titles, OSD titles: 11pt bold. Clock: mono 11pt bold.
- Launcher: query 15pt bold, rows 11pt, footer hints 9pt. Large OSD: 20pt bold.

## 3. Corner radii

| Element | Radius |
|---|---|
| Window frame (`[material] corner_radius`, 0–24) | 16px |
| Dock | 18px |
| Launcher box, settings dialog, large OSD, lock card | 16px |
| Controls (buttons, select, combobox) | height/2, max 14px |
| Menus, popovers, session menu, notifications, previews | 12px |
| Launcher row | 12px |
| Dropdown list, choice group, launcher icon tile | 10px |
| Session menu row and button | 9px |
| Stepper button, notification action | 8px |
| Menu row hover, workspace chip | 7px |
| Panel hover tint | 6px |
| Panel status module | 5px |
| Menu checkbox | 3px |

Borders are 1px.

## 4. Components

Alpha is given as a percentage of the role color.

### Buttons (label: 10pt bold)
| Variant | Rest | Hover / pressed |
|---|---|---|
| Default (filled) | `PRIMARY_CONTAINER`, text `ON_PRIMARY` | `PRIMARY`, text `BG` |
| Primary | `PRIMARY`, text `BG` | same |
| Tonal | `PANEL`, text `TEXT` | `PRIMARY` 22% |
| Outlined | clear, 1px `FRAME` | `PRIMARY` 13% |
| Text | clear, text `PRIMARY` | `PRIMARY` 13% |
| Disabled | text `TEXT_DIM` 63%; outline `FRAME` 44% | |

### Toggle switch
- On: track `AQUA`, knob `BG`.
- Off: 1px `FRAME` 75% outline, knob `TEXT_DIM`.
- Fully rounded; knob inset 2px.

### Select / combobox
- Field: `FRAME_BG` 91%, 1px `FRAME`, chevron `TEXT_DIM`, text inset 8px.
- List: `FRAME_BG` 95%, 1px `FRAME`, radius 10, padding 4, gap 4 from field.
- Selected row: `PRIMARY_CONTAINER` 85%, inset 3px.

### Stepper and choice group
- Stepper buttons: `PRIMARY_CONTAINER`, 1px `FRAME` 56%.
- Choice group: selected `PRIMARY_CONTAINER` with `ON_PRIMARY` text; others 1px `FRAME` 56% with `TEXT_DIM` text.

### Tray menu (`Applets/sni_menu.c`)
- Surface `FRAME_BG`, 1px `FRAME`, radius 12, vertical padding 6px.
- Row 26px; horizontal padding 12px; width 140–340px.
- Hover: `PRIMARY` 22%, inset 4px, radius 7.
- Separator: 1px `FRAME`, inset 12px.
- Checkbox and radio: 11×11px, radius 3, 1px `TEXT_DIM`; checked fill `PRIMARY`.
- Icon 16px. Submenu mark `›` in `TEXT_DIM`. Disabled text `TEXT_DIM`.
- The 22px shared icon/toggle column comes from `tray-menu-alignment.patch`, not yet in `main`.

### Session menu
- 228px wide; `FRAME_BG`, 1px `FRAME`, radius 12.
- Rows 30px: tint `PRIMARY` 8% (shutdown: `DANGER` 13%).
- Icon badge 22px: `PRIMARY` 16% (shutdown: `DANGER` 19%).
- Confirm buttons 34px: cancel `PANEL` + `FRAME`; destructive `DANGER` 21% + 1px `DANGER`.

### Top panel
- Height 36px (28–56), fill `PANEL` (opaque mode) / glass gradient on `PANEL` at `[panel] alpha` (default 70%).
- Status module: 24px high, `FRAME_BG` 85%, 1px `FRAME` 44%, 2px accent bar at left (half height, inset 4px).
- Workspace chip: 28px high, 8px apart. Active: `PRIMARY` fill with `ON_PRIMARY` text (the sheet's blue selection chip). Inactive: 1px `FRAME` 56%, text `TEXT_DIM`. Pill text is centred on the font's own metrics (half-leading), like every other centred label.
- Hover: white 13%. Pressed: black 31%.
- Overflow chevron: `PRIMARY` pill, glyph `BG`.

### Window frame
- Title bar 30px, `PANEL`, no separate border color.
- Controls: 14px circles, centers at x = 18, 40, 62.
- Title centered; focused `TEXT`, unfocused `TEXT_DIM`.

### Launcher
- Scrim `BG` 38%. Box `FRAME_BG` 82%, 1px `FRAME` 50%, 600px wide.
- Selected row: `PRIMARY_CONTAINER` 82% with 1px `PRIMARY`.
- Icon tile: `FRAME_BG`, 1px `FRAME` 44%. Prompt and caret `PRIMARY`.

### Popups — the unified glass recipe

Every popup is a glass surface over the compositor's frosted backdrop. ONE recipe: the veil is `PAL_PANEL` at 71% (`theme_glass_veil()`/`pal_glass_veil()`), the frost is the shared `[material] blur` behind it, and the frost is CLIPPED to the surface's own corner radius (`compositor_set_glass_radius`) — the aurora wash follows the rounded shape, so no blurred square corner leaks past a rounded edge. (Historic per-surface alphas — 82/95/88/94/93% — were retired this round.)

| Surface | Veil | Border | Frost radius |
|---|---|---|---|
| Panel overflow popover | `PANEL` 71% | `PRIMARY` 71% | 12px |
| Settings dialog | `PANEL` 71% | `PRIMARY` 71% | 16px |
| Notification center / calendar / session menu | `PANEL` 71% | `FRAME` 50% | 16px |
| OSD bubble | `PANEL` 71% | none | 16px |
| Window preview | `PANEL` 71% | `FRAME` 56% | — |
| Dock | `PANEL` 71% | `FRAME` 50% | 18px |
| Launcher dialog | `PANEL` 71% | `FRAME` 50% | 16px |
| Top panel bar | `PANEL` gradient at `[panel] alpha` | — | square (full-bleed) |

### Settings layout
Row 34px, section header 26px in bold `PRIMARY` with a 1px `FRAME` 50% rule.

## 5. Shadows and motion
- Windows and dock: very soft shadow (sigma 1.5, opacity 0.07).
- Panel: sigma 1.0, opacity 0.10.
- Fade 200ms; minimize (genie) 280ms.

## 6. Notes for editing gtk.css

- Map surfaces: title/header bars → `PANEL`; windows and views → `BG`; menus, popovers, cards → `FRAME_BG`; selected rows → `PRIMARY_CONTAINER`.
- The shell uses `PRIMARY` (the sheet blue) for the active workspace pill, primary actions and checked menu boxes; `PRIMARY_CONTAINER` for selected rows inside popovers.
- Shell toggles switch on in aqua, while tray-menu checkboxes check in `PRIMARY` (the sheet blue). Keep that split.
- Shell menus use radius 12 and `FRAME_BG`; the current theme uses 8 and `#32302f`.
- GTK popups and the shell are separate renderers: `gtk.css` does not change the tray menus.
- GTK decorations: the shell's compositor already rounds and shadows framed windows, so do not add GTK CSD radius or shadow to them.
- GTK3 rejects GTK4-only properties such as `border-spacing`. Test both `gtk-3.0` and `gtk-4.0`.
- libadwaita apps read `~/.config/gtk-4.0/gtk.css` overrides rather than the installed theme.