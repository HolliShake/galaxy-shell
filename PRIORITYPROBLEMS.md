# GalaxyShell: fix login hang, dead keyboard and X11 session

Repo: `github.com/HolliShake/galaxy-shell`, branch `dev` (diagnosed at commit `ac6589a`).
Follow `AGENTS.md`: work on `dev`, and update `TODO.md` if a touched feature is listed there.

## Rules: this is a PRODUCTION machine

- Get the owner's approval before anything that uses `sudo`, stops a process or removes a file.
- Do not reboot, restart SDDM or log anyone out without approval. Restarting SDDM ends graphical sessions.
- **Do not run `sudo make install` here.** It also overwrites `/etc/xdg/galaxyshell/galaxy.conf` and reinstalls themes and icons. Use Step 7.
- Keep another desktop session available in SDDM, plus SSH or a text console, before any change.
- Never erase `session.log`; copy it if you need a clean view.
- Edit and build in a clone, as a normal user.

## Diagnosis

#
Symptom
Cause
Confidence

1
Wayland: no panel, dock or notifications, and no shell shortcuts
Deadlock in `galaxy_x11_fill_screens()`
**Reproduced**, fix verified headless; owner's 15:53 log stops at the same point

2
Apps get no keyboard input
`wlr_seat_set_keyboard()` is never called
**Verified**: 0 keymap events before, 1 after

3
Cannot escape with Ctrl+Alt+F3
No VT switch handling
Found in code; fix compiles, not tested on hardware

4
Stuck at SDDM
GPU busy, then headless fallback, then deadlock
Fallback **confirmed** in the 15:56 log; what held the GPU is not

5
Session not full screen
Old `galaxy-session` kept `DISPLAY`, so the shell ran nested in X
**Log shows** the nested X11 backend (14:21:42)

6
Compositor segfaults
Unknown
Seen in the 14:21 runs (older build); **open**

7
No window decorations; frames, panel, launcher, systray popover, session menu, GalaxySettings and other shell surfaces appear transparent or invisible, and keyboard and mouse input do not reach the app
Unknown
**Owner-reported**; not yet reproduced or diagnosed

8
X11 shell session automatically logs out and returns to the display manager login screen
Unknown
**Owner-reported**; not yet reproduced or diagnosed

### Owner's log, 2026-12-22 (UTC+8)

The last commit (`ac6589a`, 15:58) is newer than every run below, so these runs used older or
uncommitted builds. Always record which build is installed.

- **14:21:20**, real GPU: every keyboard rejected (`Device keymap does not match`), then SIGSEGV after about 3 s.
- **14:21:42**, nested X11 backend: many `crashed with signal 11` lines; ended 14:27 by SIGHUP.
- **15:53:58**, real GPU: no keymap errors; log stops after `Starting Xwayland on :1` with no end line.
- **15:56:08**: `/dev/dri/card2` is `Device or resource busy` 25 times, then headless fallback.
The likely holder is the hung 15:53 process. An Xorg server (X11 login) could also be it.

`Failed to bind socket @/tmp/.X11-unix/X0` is harmless here: XWayland moves on to `:1`.

**Cause 1 in detail.** `wl_connect()` starts XWayland and sets `DISPLAY` to it. It then calls
`galaxy_x11_fill_screens()`, which only checks that `DISPLAY` is set and calls `XOpenDisplay()`.
XWayland needs the compositor's event loop to answer, but the loop has not started. Both wait
forever. `panel_init()`, `taskbar_init()` and `notifications_init()` never run.

**Cause 4 in detail.** `main` is the X11 shell and installs `xsessions/galaxyshell.desktop`.
`dev` is Wayland only and installs `wayland-sessions/galaxyshell.desktop`. Installing `dev`
does not remove the old X11 entry, so it launches the Wayland `galaxy-session` inside an X login.

All line edits below are in `Backend/backend_wayland.c` unless stated.

---

## Step 0: collect evidence from the real machine (before changing anything)

Ask the owner to enable SSH first, so a hung session can be recovered.

First clear any hung compositor. It ignores SIGTERM because its main loop is blocked.

```
pgrep -a -x galaxy                 # note the PIDs
sudo fuser -v /dev/dri/card2       # who holds the GPU
sudo kill -9 <PID>                 # only a PID the owner confirms is hung
```

Then collect:

```
ls -l /usr/share/xsessions /usr/local/share/xsessions \
      /usr/share/wayland-sessions /usr/local/share/wayland-sessions 2>/dev/null | grep -i galaxy
type -a galaxy galaxy-session
ls -l /usr/bin/galaxy* /usr/local/bin/galaxy* 2>/dev/null
tail -n 100 ~/.local/state/galaxyshell/session.log
journalctl -b -u sddm --no-pager | tail -n 100
```

Record: which `.desktop` files exist, their `Exec=` lines, and whether binaries exist in
both `/usr` and `/usr/local`. If they do, the machine has a mixed install.

## Step 1: fix the deadlock

In `galaxy_x11_fill_screens()`, replace

```
    if (!getenv("DISPLAY"))
        return;                     /* nothing nested anywhere      */
```

with

```
    /* DISPLAY may be our OWN XWayland, which cannot answer until the
     * event loop runs. Only touch X when an output really is nested. */
    bool nested_x11 = false;
    GalaxyOutputNode *probe;
    wl_list_for_each(probe, &S.outputs, link)
        if (wlr_output_is_x11(probe->output))
            nested_x11 = true;
    if (!nested_x11)
        return;
```

## Step 2: give the seat its keyboard

In `wl_connect()`, just before `S.on.kbds_key.notify = kbds_key_notify;`, add:

```
    wlr_keyboard_set_repeat_info(&S.kbds->keyboard, 25, 600);
    wlr_seat_set_keyboard(S.seat, &S.kbds->keyboard);
```

## Step 3: allow VT switching

1. Next to the other wlroots includes:

```
#include <wlr/backend/session.h>
```
2. Above `kbds_key_notify()`:

```
static struct wlr_session *s_session;
```
3. Inside `kbds_key_notify()`, before the existing
`if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {` block:

```
if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED &&
        sym >= XKB_KEY_XF86Switch_VT_1 &&
        sym <= XKB_KEY_XF86Switch_VT_12) {
    if (s_session)
        wlr_session_change_vt(s_session,
                              sym - XKB_KEY_XF86Switch_VT_1 + 1);
    consumed_add(event->keycode);
    return;
}
```
4. In `wl_connect()`, just before `S.renderer = wlr_renderer_autocreate(S.backend);`:

```
s_session = session;
```

## Step 4: fail visibly instead of running headless on a real login

A headless fallback draws nothing on screen, so the user just sees SDDM frozen.
`galaxy-session` already exports `GALAXY_SESSION=1`; use it.

1. In `reexec_headless()`, extend the early return:

```
if (getenv("GALAXY_NO_REEXEC") || getenv("GALAXY_FORCE_HEADLESS") ||
        getenv("GALAXY_SESSION"))
    return;
```
2. In `wl_connect()`, after the 25-attempt retry loop and before the
`if (!S.backend)` "last resort" block:

```
if (!S.backend && getenv("GALAXY_SESSION"))
    return false;   /* real login: fail back to the greeter */
```

Update the README paragraph that describes "degraded starts" to match.

## Step 5: remove and block the stale X11 entry

1. `Makefile`, in the `install` target after the `wayland-sessions` lines (indent with a tab):

```
	rm -f $(DESTDIR)$(DATADIR)/xsessions/galaxyshell.desktop
```
2. `Tools/galaxy-session`, right after the `warn()` function:

```
if [[ "${XDG_SESSION_TYPE:-}" == x11 ]]; then
    warn "this GalaxyShell build is Wayland only; pick the Wayland session in your display manager"
    exit 77
fi
```
3. On the production machine, using the Step 0 results, list for the owner any leftover GalaxyShell
files (other prefix, `xsessions` entries with other names) and after approval move them
into the Step 7 backup folder instead of deleting them.

**Do not try to restore X11 support as part of this fix.** `Backend/backend_x11.c` is still in
the tree but is not built. Restoring it is a separate porting job. If the owner needs X11 now,
the `main` branch is the X11 version; installing it overwrites the `dev` binaries, so do not
mix the two under one prefix.

## Step 6: diagnose the segfault (after Steps 1-5)

It may already be fixed. Check `session.log` after a fresh login with the new build. If
`crashed with signal 11` still appears, get a backtrace before changing any code:

```
sudo apt install systemd-coredump gdb   # ask first
coredumpctl list galaxy
coredumpctl gdb galaxy             # then: bt full
```

For readable symbols, add `-g` to `CFLAGS` in the `Makefile` for this investigation and
redeploy with Step 7 before reproducing. Fix only what the backtrace points to.

## Step 7: build, trial, deploy

### 7a. Build and test (changes nothing on the system)

```
make clean && make galaxy tools
HOME=$(mktemp -d) make test        # passed on a scratch copy with Steps 1-4
```

`Tests/session-test.sh` was not run during diagnosis. Read it before running it here.

### 7b. Trial on the real GPU without installing

The owner switches to a free text console (Ctrl+Alt+F3), logs in, goes to the clone and runs:

```
GALAXY_SESSION=1 timeout --foreground -s KILL 60 ./galaxy 2>&1 | tee /tmp/galaxy-trial.log
```

It is killed after 60 seconds, even if it hangs. During that time check that the panel and
dock appear, `Super+Space` opens the launcher and you can type in it, and the screen is
full size. If the console does not come back, recover over SSH. **Stop here if anything fails.**

### 7c. Back up, then replace only three files

```
B=/var/backups/galaxyshell-$(date +%Y%m%d-%H%M%S)
sudo mkdir -p "$B"
sudo cp -a /usr/bin/galaxy /usr/bin/galaxy-session "$B"/
sudo cp -a /usr/share/galaxyshell/default_config_value.h "$B"/
echo "Backup: $B"

sudo install -m 755 galaxy /usr/bin/galaxy
sudo install -m 755 Tools/galaxy-session /usr/bin/galaxy-session
sudo install -m 644 Include/galaxy/default_config_value.h /usr/share/galaxyshell/
```

If a `cp` fails, stop: do not install without a complete backup. If Step 0 showed a different
install prefix, adjust the paths.

### 7d. Verify with a real SDDM login (Wayland entry)

- [ ] Panel and dock appear, and `notify-send test hello` shows a notification.
- [ ] `Super+Space` opens the launcher.
- [ ] Typing and key repeat work in a Wayland app and an XWayland app.
- [ ] `Ctrl+Alt+F3` switches away and back.
- [ ] Every monitor is full size.
- [ ] No new `signal 11` in `session.log`.
- [ ] Logout returns to SDDM.

### Rollback

Run from a text console or SSH, using the backup folder printed in 7c:

```
sudo cp -a "$B"/galaxy "$B"/galaxy-session /usr/bin/
sudo cp -a "$B"/default_config_value.h /usr/share/galaxyshell/
```

This restores the previous build, including its bugs. Use another desktop session meanwhile.

## If something still fails

- **Hang:** over SSH, run `sudo gdb -batch -p "$(pgrep -xn galaxy)" -ex bt` and check where it is blocked.
- **Still no typing:** run `sudo libinput debug-events` to see whether the kernel delivers keys,
and search `session.log` for keyboard or keymap errors.
- **Not full screen:** run `grep -iE "x11 backend|nested|mode" ~/.local/state/galaxyshell/session.log`
and confirm the installed `galaxy-session` contains `unset DISPLAY`.