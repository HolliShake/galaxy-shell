# galaxy-shell (`dev`): tray popup fix workflow

Target: `HolliShake/galaxy-shell`, branch `dev`, tested by the user on Ubuntu 26.04.
Problem: `nm-applet` / `pasystray` popups sometimes do not appear, and sometimes the
shell draws its own Cairo menu instead of the real GTK menu.

Rules for the agent:

- Work on `dev` (see `AGENTS.md`). After each change, update the matching entry in `TODO.md`.
- **Do not mock.** The existing tests use a mock NetworkManager, a stand-in SNI client and
  synthetic input under Xvfb. That is why "it works" is reported there. Every acceptance
  check below must use the REAL `nm-applet` / `pasystray`, and REAL input (`xdotool`, XTEST).
  `XSendEvent` is not real input: GTK3 (XI2) ignores synthetic core button events.
- Claims must be labelled **verified** (you ran it) or **unverified** (code reading only).

---

## 0. What is already known (reproduced on Ubuntu 24.04 + Xvfb, real applets)

| # | Finding | Evidence | Status |
|---|---------|----------|--------|
| F1 | **nm-applet's menu never appears via the helper.** `claim_menu_selection()` in `Tools/galaxy-sni-menu.c` calls raw Xlib `XSetSelectionOwner()` with the XID of the `GtkMenu`'s inner view window. On nm-applet's menu this gives `BadLength` and no popup. The `_GALAXY_SNI_MENU_S0` ownership is also never taken. | Helper vs nm-applet menu: **0/6 shown** in one loop and **0/3** in another (X `BadLength` each time). Removing the claim: 3/3 shown. With the claim done through GDK (`gdk_selection_owner_set_for_display` on the **toplevel**): **3/3 shown, ownership held while open, released on exit**. pasystray shows 3/3 either way. Under `GDK_SYNCHRONIZE=1` the original also works (timing-dependent). | **Fixed + verified**: see `galaxy-sni-menu-fix.patch` |
| F2 | DBusMenu `toggle-type` from libdbusmenu is `"checkmark"`, but the helper only matched `"check"`. nm-applet's "Enable Networking / Wi-Fi" rows therefore show no state. | Real `GetLayout` output from nm-applet shows `'toggle-type': <'checkmark'>`. Screenshot before/after. | **Fixed + verified** (same patch) |
| F3 | Labels use `_` mnemonics (`Enable _Networking`, `Default _Server`) but the helper used `*_new_with_label`, so raw underscores are shown. | Screenshot. | **Fixed + verified** (same patch) |
| F4 | **Press-and-hold breaks the popup.** The tray host selects `ButtonPress`, so the shell holds an automatic pointer grab until release. If the helper starts while the button is still down, GTK's grab fails: the menu appears but is **never dismissed by an outside click**, the helper lives up to 60 s, and the next tray click spawns a **second** menu. | xdotool `mousedown`, sleep 1.5 s, `mouseup`: stuck menu (menu window still mapped after an outside click), then 2 helpers. | **Reproduced, NOT fixed.** Experiment: `XUngrabPointer()` before fork + `button=0` fixed 400 ms presses, but a 1.5 s press still closes on release. Proper fix = open on **ButtonRelease** (task T3). |
| F5 | Shell-drawn fallback (`watch_fail()` in `Applets/sni_gtk.c`) triggers on: helper missing, helper exits before showing a menu (empty layout, `GetLayout` error), or **no readiness byte within 900 ms**. Any of these gives the "shell draws its popup" symptom. | Code reading. F1 is one real instance of "helper never shows a menu". | Partly verified |
| F6 | `tray_forward_to_plug()` (XEmbed path) uses `XSendEvent`. GTK3 ignores synthetic core button events, so XEmbed-only icons may never open their menu. | `MEMORY.md` admits real nm-applet "ignores synthetic input". On Ubuntu, nm-applet and pasystray registered over **SNI** (even when nm-applet was started before the shell), so this affects only XEmbed-only apps. | Unverified for the user's machine |

Not verified: Ubuntu 26.04, real GPU/GLX compositor, real NetworkManager (nm-applet reported
`Status=Passive` under the mock, so its tray icon was hidden and I drove its menu through the
helper directly, not by clicking the icon).

---

## 1. Setup

```bash
git clone -b dev https://github.com/HolliShake/galaxy-shell && cd galaxy-shell
git apply /path/to/galaxy-sni-menu-fix.patch      # F1-F3
make            # needs libgtk-3-dev so Tools/galaxy-sni-menu is built
```

The Makefile needs `-std=c23`: gcc 13 (Ubuntu 24.04) rejects it, so I built with `CC=gcc-14`. I did not check which gcc 26.04 ships; use gcc 14+.

## 2. Diagnose on the user's real session FIRST (decision tree)

Run the shell from a terminal / tty with `GALAXY_SNI_DEBUG=1 ./galaxy 2>&1 | tee /tmp/galaxy.log`.

1. `grep "SNI slot" /tmp/galaxy.log`: are `nm_applet` and `pasystray` registered?
   - **No SNI slot for nm-applet:** it is an XEmbed icon, so go to T4 (F6).
2. Click the icon. In another terminal:
   `pgrep -af galaxy-sni-menu` and `xwininfo -root -tree | grep galaxy-sni-menu`
   - **No helper process, and the shell log says "no galaxy-sni-menu helper found":**
     helper not built or not found. Check `ls Tools/galaxy-sni-menu` and the `libgtk-3-dev` install.
   - **Log says "helper exited before showing the menu" or "did not show a menu in time":**
     helper failure. Run it by hand to see stderr (the shell sends it to /dev/null):
     `DISPLAY=:0 ./Tools/galaxy-sni-menu <busname> <menu path> 600 40 0 0`
     Look for `BadLength` (F1), `GetLayout failed`, `empty menu`.
   - **Helper process exists and its window is mapped, but nothing is visible:**
     compositor/stacking problem (override-redirect menu not drawn above the panel).
     Check `GL compositor active` in the log, then test `[compositor]` software mode in `galaxy.conf`.
   - **Helper alive, no window, and later clicks do nothing:** F4 or a stale ownership lock.
     Use the ownership check below.
3. Ownership check (the lock that swallows clicks):
   ```c
   // own.c : gcc own.c -lX11 -o own ; ./own   -> 0 means free
   #include <X11/Xlib.h>
   #include <stdio.h>
   int main(){Display*d=XOpenDisplay(0);
     printf("%lx\n",XGetSelectionOwner(d,XInternAtom(d,"_GALAXY_SNI_MENU_S0",False)));}
   ```
   Non-zero while no menu is visible = stale lock.

## 3. Tasks (in order)

**T1. Apply and verify F1-F3.** Done in the patch. Re-verify on the user's machine with the real
applets: open both menus, confirm the Enable Networking checkmark, confirm no `BadLength` on stderr.

**T2. Make helper failures visible.** The shell sends the helper's stderr to `/dev/null`.
Route it to a log (for example `$XDG_RUNTIME_DIR/galaxy-sni-menu.log`) or surface the first
stderr line in `watch_fail()`'s OSD message. Without this the "shell draws instead of GTK" case
cannot be diagnosed on real hardware.

**T3. Fix press-and-hold (F4): open on release.**
- In `Applets/tray.c` `tray_dispatch()` / `Applets/sni.c` `sni_button()`: on `ButtonPress` in the
  SNI zone remember `{slot, button}`; on the matching `ButtonRelease` (select `ButtonReleaseMask`
  on the host) call `sni_open_menu()`. Pass the release time. All buttons are up by then, so the
  shell's implicit grab is gone and GTK's grab succeeds.
- Keep the ownership guard (`menu_owned()`).
- Also make the helper verify its grab: after `gtk_menu_popup`, if `gtk_grab_get_current()` is not
  the menu or the pointer grab failed, exit **without** the readiness byte so the shell falls back
  instead of leaving a stuck menu.
- Acceptance: `mousedown`, sleep 1.5, `mouseup` opens ONE menu; an outside click dismisses it;
  no helper remains; a second click opens a fresh one.

**T4. XEmbed path (F6), only if the user's icons are XEmbed.** Replace `XSendEvent` forwarding.
Options: let the plug receive input natively (do not put a ButtonPress-selecting window over the
XEmbed zone; shape the host or select input only on the SNI zone), or replay with XTEST
(`XTestFakeButtonEvent`) after `XUngrabPointer`. Verify with a real GtkStatusIcon client.

**T5. Readiness window.** `HELPER_READY_TIMEOUT_MS` is 900 ms. Keep the fallback, but only after
the helper has actually failed. Prefer: fall back on EOF/exit immediately, and wait longer (for
example 2.5 s) for a helper that is still alive and starting. This reduces "shell menu instead of GTK" on slow cold starts.

**T6. Replace deprecated `gtk_menu_popup`** with `gtk_menu_popup_at_rect` / `_at_pointer`
(GTK 3.22+) or an explicit `gdk_seat_grab`, so grab failure is detectable (supports T3).

## 4. Acceptance harness (real applets, real input)

Reuse this skeleton (Xvfb + mock **system** bus only to satisfy nm-applet; popups themselves are
real). Replace with a real session on the user's machine whenever possible.

```bash
Xvfb :92 -screen 0 1280x800x24 -nolisten tcp &
export DISPLAY=:92 GDK_BACKEND=x11 GALAXY_SNI_DEBUG=1 GALAXY_ALLOW_SOFTWARE_GL=1
dbus-run-session -- bash -c '
  ./galaxy & sleep 10                       # the shell supervises nm-applet + pasystray
  xdotool mousemove 1030 18; sleep .3; xdotool click 1; sleep 2   # tray icon, REAL click
  xwininfo -root -tree | grep -c galaxy-sni-menu                  # > 0 : GTK menu mapped
  xdotool mousemove 300 400; xdotool click 1; sleep 1.5            # outside click dismisses
  pgrep -f galaxy-sni-menu                                         # must be empty'
```

Required scenarios (each must pass with BOTH nm-applet and pasystray; report pass counts):

1. Normal click opens, outside click dismisses, helper gone, selection owner `0`.
2. Re-click after dismiss reopens.
3. Click the icon while the menu is open: closes, does not spawn a second.
4. Press held 400 ms and 1.5 s: exactly one menu, dismissible.
5. Right click.
6. nm-applet: checkmark row shows its state; no raw `_` in labels; no `BadLength` on helper stderr.
7. Kill the helper mid-popup: the next click works (no stale ownership lock).
8. Helper binary removed: the shell falls back to its drawn menu AND says why (OSD + stderr).

## 5. Reporting

For each task state: change made, command run, observed result (counts, not "works"), and
anything not run. Do not mark a `TODO.md` item complete unless the check was run against the real
applets with real input.