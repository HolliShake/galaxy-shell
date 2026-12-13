# GTK client-side decorations: the black-corner fix

## Symptom

Setting `border-radius` on GTK windows or menus through `gtk.css` (a user
theme override or the shipped Gruvbox theme) painted the corners of the
*original square* as a black, opaque background — most visibly on the
pop-up menus of tray applets such as **nm-applet** and **pasystray**.

## Root cause

GTK3 only draws a client-side decorated (CSD) window — rounded corners,
translucent shadows, real alpha — on a 32-bit ARGB visual, and it decides
whether it may do so *by asking the window manager*:

```c
gtk_window_supports_client_shadow()      /* gtkwindow.c */
{
  if (!gdk_screen_is_composited (screen))                  return FALSE;
  if (!gdk_x11_screen_supports_net_wm_hint (screen,
          "_GTK_FRAME_EXTENTS"))                           return FALSE;
  if (!gdk_screen_get_rgba_visual (screen))                return FALSE;
  return TRUE;
}
```

GalaxyShell owned the `_NET_WM_CM_S0` compositing-manager selection (so
`gdk_screen_is_composited()` was true) but never advertised
`_GTK_FRAME_EXTENTS` in `_NET_SUPPORTED`. GTK therefore fell back to its
"solid CSD" mode: the window is created with a 24-bit opaque visual, and
the pixels a `border-radius` leaves unpainted have no alpha channel to be
transparent through — they show the backing store's undefined content.
On real X servers that is the classic black square behind the rounded
window (the same report exists for i3wm and Qtile users); the old theme
worked around it by forcing `border-radius: 0` on all popups.

This is not a rendering bug in the compositor — the GL pipeline binds
depth-32 pixmaps with `GLX_TEXTURE_FORMAT_RGBA_EXT` and blends
premultiplied alpha (`GL_ONE, GL_ONE_MINUS_SRC_ALPHA`), which a direct
pixel test shows is exact to the last value. The windows simply were
never given an alpha channel.

## The fix — the full GTK CSD contract

The window manager now implements the same contract as mutter:

1. **Advertise the atom** — `_GTK_FRAME_EXTENTS` is interned and listed
   in `_NET_SUPPORTED` (`Window/ewmh.c`). GTK3 (and GTK4, whose X11
   backend uses the same atom) then switch their CSD windows and popup
   menus to 32-bit ARGB visuals with client-side shadows.
2. **Forced internal window decoration — NO CSD** *(supersedes the
   earlier "do not double-decorate" behavior)* — the shell keeps the
   atom advertised (popup menus need it for their ARGB corners), but a
   client's `_GTK_FRAME_EXTENTS` property is never honored as an
   undecoration request. Every non-dock toplevel is framed with the
   shell's own Material chrome (title strip, traffic-light controls,
   borders, rounded corner clip and compositor shadow) — exactly like
   plain server-side decorated windows. `_MOTIF_WM_HINTS`
   decorations=0 (set by every GTK client-decorated window at realize)
   was never honored, so the policy is non-overridable on every
   channel. An app that explicitly installs a `GtkHeaderBar` renders
   it as app content inside the shell frame; the session launcher
   (`Tools/galaxy-session`) additionally exports `GTK_CSD=0` so plain
   GTK windows never switch to client-side decoration even when the
   user's environment sets `GTK_CSD=1`.
3. **Keep the frame window clean** — every frame is a 32-bit ARGB
   glass window the shell paints itself, outside-in transparent, so
   nothing undefined can show behind the rounded corners
   (`Window/frames.c`).
4. **Popup menus are unaffected by framing** — GTK menus are
   override-redirect (never managed), so the forced-decoration policy
   never touches them; they keep their ARGB alpha corners.
5. **Publish the compositor twice** — besides owning the
   `_NET_WM_CM_S0` selection, the shell now also sets the
   `_NET_WM_CM_S0` root window property, as the freedesktop
   compositing-manager convention requires. GTK probes the selection,
   but Qt, Chromium/Electron, JavaFX and SDL probe the property and
   would otherwise render as if no compositor existed.
6. **Theme support, not workaround** — `Themes/gruvbox-theme-lite` used
   to zero every popup/decoration radius and paint popups opaquely to
   hide the missing alpha. The popups are now transparent with a
   12 px radius in composited sessions (`menu { border-radius: 12px }`
   simply works now), and `.ssd`/`.solid-csd` keep the square fallback
   for non-composited runs. A GTK4-only `border-spacing` declaration
   that aborted GTK3 stylesheet parsing mid-file (silently discarding
   every rule below it) was replaced by GTK3-valid margins.

Plain server-side-decorated windows (xterm, Tk, anything without the
GTK property) keep the shell's own Material frames, shadows and corner
radius exactly as before — and so do CSD-declaring windows now:
unified.

## Verification (Xvfb + software GLX, llvmpipe)

- `xprop -root _NET_WM_CM_S0` now reports the owner; `_NET_SUPPORTED`
  lists `_GTK_FRAME_EXTENTS`.
- An nm-applet-style `GtkMenu` with `border-radius: 14px` maps as a
  32-bit ARGB window; a pixel walk from the corner across the
  antialiased arc matches the backdrop exactly outside the arc and the
  menu color inside it (no black, no opaque square).
- A 32-bit test window filled with premultiplied 50 % white composites
  to `0.5·255 + 0.5·backdrop` at every sampled point — the GL
  premultiplied blend path is exact.
- A header-bar (CSD) application maps ARGB with
  `_GTK_FRAME_EXTENTS` present; its menus blend over the app body.
  Under the forced-decoration policy it is reparented into a full
  Material frame (see the follow-up section below).
- `Tests/smoke.sh` passes the same set of checks as before the change
  (the two pre-existing environment failures — no theme installed under
  `/usr/local/share`, and the pactl-state toast — fail identically on
  the pristine tree).

## Follow-up: hover highlight overflowing the rounded corner

### Symptom

With the corners finally transparent, hovering the FIRST item of a
rounded popup menu painted its hover background as a square that
reached into the corner region outside the 12 px arc: the highlight
color visibly poked out of the rounded corner (an opaque ~3 px tab at
the corner of an otherwise transparent corner).

### Root cause

GTK does **not** clip child rendering to the parent's `border-radius`.
`menu menuitem:hover { background-color: @bg2 }` paints the item
background as a plain rectangle: full window width, from the item's
top edge (4 px below the window top, at the menu's vertical padding)
down. The first item's top corners therefore cover the region left
transparent by the menu node's rounded background.

Upstream Adwaita has the exact same geometry — but at a 5 px menu
radius with 4 px padding the overlap is sub-pixel, so it is invisible
there. Our 12 px radius (matching the shell's 12 px frame radius)
makes it clearly visible.

### Fix (canonical upstream technique)

The same technique Adwaita itself applies to menu scroll arrows —
match the edge element's outer corner radius to the container's
radius, so the highlight's own rounded corner stays inside the popup's
rounded corner (`Themes/gruvbox-theme-lite/gtk-{3,4}.0/gtk{,-dark}.css`):

```css
.csd menu menuitem:first-child {
  border-top-left-radius: 12px;     /* == .csd menu border-radius */
  border-top-right-radius: 12px;
}
.csd menu menuitem:last-child {
  border-bottom-left-radius: 12px;
  border-bottom-right-radius: 12px;
}
```

Properties of this solution:

- The item's arc (same radius, offset by the menu's 4 px vertical
  padding) lies strictly inside the menu's arc, so the highlight
  cannot paint any pixel outside the popup's rounded shape.
- `radius(item) <= radius(menu)` keeps that guarantee even if a user
  override enlarges the menu radius (the item only gets *more*
  headroom).
- A separator above the first item already pushes the first hoverable
  item below the corner arc, and `:first-child` covers every other
  case (verified: the selector matches regardless of the menu's
  always-present `arrow.top`/`arrow.bottom` CSS subnodes).
- The menu scroll arrows (`menu > arrow.top/.bottom`, shown by menus
  taller than the screen, e.g. pasystray's device list) are the
  top/bottom-most painted element while visible. They now carry the
  popup's corner radius on their outer corners, an icon source
  (`-gtk-icon-theme("pan-up/down-symbolic")` — GTK3 requires the
  theme to provide it, otherwise the arrows render blank) and the
  upstream band margins, mirroring Adwaita's own rules.

GTK3 and GTK4 both lack child-clipping, so the same rules ship in the
`gtk-3.0` and `gtk-4.0` stylesheets.

### Verification (same Xvfb rig)

A GTK3 client reproducing the nm-applet/pasystray flow — tray-style
unattached menu popup, XTEST server pointer moved off the menu and
back onto the first item, so hover runs through GTK's real input
pipeline (crossing events, prelight state, `:hover` CSS):

- **Before the fix** (previous theme): hovering the first item paints
  the opaque highlight color (`@bg2`, #504945) into the corner pixels
  outside the 12 px arc — menu-relative (0,4), (1,4), (0,5), (0,6),
  (2,4) all flip to the hover color.
- **After the fix**: every pixel inside the menu's bounding box but
  outside the rounded rect is bit-identical between the unhovered and
  the hovered frame (full-region scan, all four corners); the corner
  arc still equals the desktop backdrop; the highlight is present,
  spans the full item width and follows the rounded corner.
- Same result for a click-triggered attached (combobox-style) menu
  popup on screen, and no pixel outside the visible shape changes on
  hover for a 60-item scrolling menu (square rendering of
  edge-clipped scrolling menus is pre-existing and identical on the
  previous theme — the hover stays inside it).

## Follow-up 2: forced internal window decoration (NO CSD)

### Requirement

The shell must force its own window decoration on every window —
non-overridable, because the desktop should look unified. NO CSD: the
shell never yields its decoration role to a client.

### Design

*Why this is the correct mechanism.* On X11 a toolkit cannot be *forbidden*
from drawing widgets inside its own window — a `GtkHeaderBar` is app
content. What a window manager owns is the decision whether to draw ITS
decoration, and that is what the shell now makes non-overridable:

- **WM policy** (`Window/wm.c`, `Window/frames.c`, `Compositor/compositor.c`):
  every non-dock toplevel gets the full Material frame — title strip,
  traffic-light controls, borders, rounded corner clip and compositor
  shadow. The client-side markers that previously suppressed the frame
  are ignored:
  - `_GTK_FRAME_EXTENTS` is no longer read as a *decoration* request at
    map time or on `PropertyNotify` (the flag, the runtime transition
    handler and the shadow suppression are gone from the code). It IS
    read as a *geometry* contract — see "CSD content geometry" below.
  - `_MOTIF_WM_HINTS` decorations=0 (set by every client-decorated GTK
    window at realize) was never honored and still is not.
  Override-redirect popups (GTK menus, tooltips) are never managed and
  are untouched by the policy — their ARGB alpha corners are what the
  atom advertisement above preserves.
- **Toolkit alignment** (`Tools/galaxy-session`): the session exports
  `GTK_CSD=0`. On X11 GTK3 only uses client-side decoration for windows
  that install a titlebar widget or when `GTK_CSD=1`; with the export,
  plain GTK windows stay server-side decorated even if the user's
  environment sets `GTK_CSD=1`. A headerbar app renders its bar as
  content inside the shell frame — exactly like GNOME's "traditional
  titlebars" request, but enforced by the WM instead of asked of apps.

### CSD content geometry (the app fills the frame)

A CSD client's window is not its content: it is *content + shadow
margins* (`_GTK_FRAME_EXTENTS`). A WM that frames the raw window shows a
surface-colored margin ring around the app — VS Code/Electron and
GTK-CSD windows look inset inside the shell chrome. The shell therefore
frames the **content**:

- the frame's interior is exactly the client's visible content:
  `(c->w - c->decw) x (c->h - c->dech)`;
- the client window is placed at `(offx - left, offy - top)` inside the
  frame and sized `interior + insets`, so its content fills the
  interior edge to edge;
- the overhanging shadow margins are clipped away with a
  `ShapeBounding` rectangle of exactly the interior — bounding, not
  clip, so the invisible margins neither paint over the shell chrome
  (a child composites into the frame's redirected pixmap with Src
  semantics) nor steal clicks from the title bar;
- the frame selects `SubstructureRedirectMask`, so a client resizing
  itself (VS Code, Chromium, GTK) produces a real `ConfigureRequest`
  the WM translates through the same inset model instead of the
  server applying it raw; refused requests get the ICCCM 4.1.6 reply;
- every geometry change the client cannot see (frame moved by the WM,
  request refused, window re-synced) gets the ICCCM 4.1.5 synthetic
  `ConfigureNotify` — a toolkit's menu/popover placement stays correct
  after the user drags the window;
- `WM_NORMAL_HINTS` is re-read whenever a client rewrites it (terminal
  grid hints), and all size constraints are applied in client-window
  units, translated through the insets;
- `_NET_FRAME_EXTENTS` is published per client (the shell's own
  decoration insets);
- clients that carry their own bounding shape, docks and fullscreen
  windows skip the insets (plain framing / full coverage).

### Verification (same Xvfb + XTEST rig)

A GTK3 headerbar application (the strongest CSD request GTK offers:
`_GTK_FRAME_EXTENTS` published **and** MWM decorations=0 set) maps under
the forced-decorating shell:

- the client is reparented into a shell frame exactly 2·8 px wider and
  30+8 px taller than the client window (the Material chrome insets);
- the frame paints the traffic-light controls (close/minimize/maximize
  sampled at their exact title-bar offsets);
- the app's own headerbar/body content renders unharmed inside;
- a plain (non-CSD) window on the same desktop carries the identical
  Material frame — the two window kinds are decorated uniformly;
- `_GTK_FRAME_EXTENTS` remains listed in `_NET_SUPPORTED` and every
  menu-radius scenario (12/20/6/5 px, foreign palette, tall
  60-item pasystray-style menu) still passes its full-region corner
  transparency and hover-containment checks on the same binary — the
  popup fixes survive the policy change unchanged.

## Fix 4: transparent window padding (the compositor-side Material backing)

### Symptom

A client window whose content carries transparent padding — the CSD
shadow margins Electron/Chromium and GTK-CSD windows keep around their
UI, seen in the wild as the VS Code window over the desktop — rendered
that padding **see-through**: the desktop wallpaper (and windows below
the frame) bled through the ring between the shell's frame chrome and
the window's content.

### Root cause

The shell's compositor paints each root child from its
`XCompositeNameWindowPixmap`.  For a reparenting WM that pixmap is the
*frame* window's, and the X server composites the redirected client
window **into it with Src semantics**: every pixel the client leaves
transparent (alpha 0 — CSD margins) *replaces* the frame's own surface
paint instead of blending over it.  Measured directly on the frame's
named pixmap: the border pixels are opaque surface `ff32302f`, while a
client-margin pixel reads `00000000` — the frame's Material surface is
erased exactly where the client is transparent.  The compositor then
draws that texture over the wallpaper, so the erased ring shows the
desktop.  `frame_draw()` painting the whole frame surface cannot help —
the server overwrites it when the child is composited in.

### Fix (canonical, no workarounds)

The compositor now paints an **opaque Material surface backing** under
every WM-framed window before blending its texture — the same surface
color `frame_draw()` paints and the frame's exact rounded outline, so:

- transparent client padding reads as the shell's Material surface, and
  the desktop can never bleed through a decorated window (the unified
  decoration the forced-SSD policy intends);
- corners stay transparent *outside* the frame's rounded arc — the
  backing is rounded, not a square fill, so no square-corner
  regression;
- the backing follows every animation path with the identical rect,
  pop scale, fade alpha and corner radius as the window texture:
  pop-in, layout animations, interactive move snapshots, closing
  ghosts (the ghost latches a `frame_backing` flag), and every genie
  warp band.

Shell-owned surfaces (panel, tray menus, OSD, launcher, popovers) and
override-redirect popups are not WM frames and are untouched.

### Verification (same Xvfb rig)

An ARGB Xlib client publishing `_GTK_FRAME_EXTENTS "15,15,9,15"` with a
card inset by 15/15/9/15 transparent margins — byte-identical in
structure to an Electron window — plus the screenshot chooser over a
magenta window, each at `corner_radius` 4/16/24:

| Scenario | Check | Result |
|---|---|---|
| margin client, radius 16 | all four margin rings 100% shell surface, 0% desktop | PASS |
| margin client, radius 24 | same | PASS |
| margin client, radius 4 | same + extreme corner pixels transparent | PASS |
| chooser over magenta | no magenta bleed through any decoration band | PASS |
| five-scenario theme-radius matrix (12/20/6/5 px + tall 60-item menu) | ARGB corners transparent, hover contained, on the fixed binary | PASS |
