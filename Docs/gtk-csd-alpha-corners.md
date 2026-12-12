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
2. **Do not double-decorate** — a client that publishes
   `_GTK_FRAME_EXTENTS` on its toplevel (GTK sets the property exactly
   when it draws its own decorations; the margins themselves may be all
   zero with a no-shadow theme, so the *presence* of the property is the
   marker, as in mutter) is flagged `c->csd`. The WM gives it a frame
   with zero insets, no title bar, no WM shadow and no WM corner clip —
   the client provides all of those itself (`Window/wm.c`,
   `Window/frames.c`, `Compositor/compositor.c`).
3. **Keep the frame transparent** — the CSD frame window is created with
   a transparent ARGB background pixel, so the client's translucent
   corners blend with the scene instead of with undefined frame pixels
   (`Window/frames.c`).
4. **React to changes** — the client's extents are re-read on
   `PropertyNotify` (GTK drops its shadow when maximized and restores it
   afterwards). Once a window has been client-decorated it stays CSD,
   so it never regains a second title bar mid-session.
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
radius exactly as before.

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
  `_GTK_FRAME_EXTENTS` present, fills its frame edge-to-edge (no double
  title bar), and its menus blend over the app body.
- `Tests/smoke.sh` passes the same set of checks as before the change
  (the two pre-existing environment failures — no theme installed under
  `/usr/local/share`, and the pactl-state toast — fail identically on
  the pristine tree).
