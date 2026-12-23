# GalaxyShell — display managers and the primary session

How GalaxyShell integrates with Greetd, SDDM, GDM, LightDM (and Ly), what
the session launcher does for each of them, and what is verified where.
This is the doc for the "works with Greetd/LightDM/SDDM/GDM" TODO item:
read it together with the README's *Sessions & login* section — the
design here is one session path, not one per manager.

## The one contract every manager follows

A display manager's whole job for us is:

1. register a logind session (or hand us one) on a seat — usually `seat0`,
2. start the session command in that session's environment,
3. hand the process a minimal environment (`XDG_RUNTIME_DIR`, `HOME`, `PATH`),
4. and, on logout, `SIGTERM` the session and read its exit status.

GalaxyShell's side of that contract is `Tools/galaxy-session`
(`/usr/bin/galaxy-session`), the `Exec=` of
`/usr/share/wayland-sessions/galaxyshell.desktop`:

| Step | What `galaxy-session` does |
|---|---|
| Guard | refuses an `XDG_SESSION_TYPE=x11` login with exit 77 + a warning (this build is Wayland-native; X11 apps go through the shell's own XWayland) |
| Seat | derives/exports `XDG_SESSION_ID` (via `loginctl` when the DM forgot), exports `XDG_SEAT=seat0` |
| Clean slate | `unset WAYLAND_DISPLAY` and `unset DISPLAY` — a greeter's leftover display (LightDM hands the greeter's X server as `:0`) must not turn the session into a nested X11 run |
| Env | `GALAXY_SESSION=1`, `GDK_BACKEND=wayland`, `GTK_CSD=0`, bundled GTK/icon/cursor themes, `XDG_SESSION_TYPE=wayland`, imports everything into D-Bus/systemd (`dbus-update-activation-environment`, else `systemctl --user import-environment`) |
| Binary | resolves the compositor (`script dir`, `../galaxy`, `/usr/local/bin`, `/usr/bin`, `PATH`) — a stripped DM `PATH` must not become an instant auto-logout; exits 77 with an `xmessage` if nothing resolves |
| Forensics | pipes the compositor's stdout/stderr into `~/.local/state/galaxyshell/session.log` with start/end lines and the real exit status (`galaxy-doctor` prints it) |
| Signals | traps `TERM`/`INT`/`HUP`, forwards them, and reports the compositor's REAL status (a graceful `SIGTERM` logout is exit 0, not 143) |

The compositor's own policy on top of `GALAXY_SESSION=1`:
`wl_connect()` retries seat/backend acquisition 25×100 ms (a slow logind
VT flip or a GPU still held by a just-crashed session), and a real login
whose seat never appears **fails visibly** back to the greeter — it never
silently re-execs into an invisible headless session (the same policy
covers a missing renderer/allocator). Direct/development runs keep the
degrade-to-headless behaviour; see the README's *Degraded starts*.

## Per-manager notes

### Greetd (recommended — the minimal one)

Greetd has no `.desktop` lookup; it runs the command you configure.

```toml
# /etc/greetd/config.toml
[default_session]
command = "galaxy-session"        # or a greeter: greetd hands it the session env
```

To make GalaxyShell the primary/default session with a greeter (agreety,
gtkgreet): the greeter logs in and starts `galaxy-session` as the user.
Nothing GalaxyShell-specific is needed beyond the command; greetd
registers the logind session before exec, which is exactly the contract
above. `XDG_SESSION_ID` is already set by greetd for the child.

### SDDM

- Ships with `wayland-sessions/` support: the installed
  `galaxyshell.desktop` appears in the session list as *GalaxyShell
  Session*.
- Make it the default: `sudo sddm --config-example`-style
  `/etc/sddm.conf`:

  ```ini
  [Autologin]
  User=youruser
  Session=galaxyshell
  ```

  or pick it once in the greeter (SDDM remembers the last session per
  user in `~/.config/sddm/state.conf` under `LastSession=galaxyshell`).
- Quirk handled: SDDM starts the session before logind finishes the VT
  flip — that is the case the 25×100 ms seat retry in `wl_connect()` and
  the `XDG_SESSION_ID`/`XDG_SEAT` exports exist for.
- Logout: SDDM TERMs the session; `galaxy-session` reports the
  compositor's real status. Verified in `Tests/production-smoke.sh`
  (the `wayland` phase is exactly this contract).

### GDM

- Uses `wayland-sessions/*.desktop` too; `X-GDM-VmTemplate=Galaxy` in the
  shipped entry keeps GVM users mapped.
- Quirk handled: GDM may keep `WAYLAND_DISPLAY` from the greeter in the
  environment — `galaxy-session` unsets it (and `DISPLAY`) so the
  compositor takes over the seat instead of nesting.
- Default session: `~/.dmrc`-era mechanisms are gone; per-user default is
  the last session chosen (AccountsService), or set
  `/var/lib/AccountsService/users/<user>` `Session=galaxyshell`.

### LightDM

- Quirk handled (the big one): **LightDM hands the session the greeter's
  X server as `DISPLAY=:0`**. With it set, `wlr_backend_autocreate`
  prefers the nested X11 backend whenever the DRM seat is not instantly
  free — the user logs into a 1024×768 galaxy window inside the greeter's
  X server: not full screen, stale repaints, no frost. The session
  launcher therefore `unset DISPLAY` (XWayland gives legacy apps their
  own `:1` regardless; the shell re-exports `DISPLAY` for children once
  XWayland is up). This is a *session* rule — running `galaxy` by hand
  inside an X11 desktop (the nested path) is unaffected.
- LightDM reads `wayland-sessions/` when built with it (Debian's is);
  otherwise wrap it: `/etc/lightdm/Xsession`-independent
  `greeter-session=` plus a desktop file is enough on Debian/Ubuntu.
- Default session: `AccountServices` per-user `Session=galaxyshell`, or
  `autologin-session=galaxyshell` in `/etc/lightdm/lightdm.conf`.

### Ly (and other TUI managers)

Same as greetd conceptually: point its session/init command at
`galaxy-session`. Ly registers the logind session itself; nothing
GalaxyShell-specific beyond the one command.

## Making GalaxyShell the *primary* session

- **Session list entry**: `make install` ships
  `/usr/local/share/wayland-sessions/galaxyshell.desktop` (or
  `/usr/share/...` for a distro prefix) and *removes* any stale
  `xsessions/galaxyshell.desktop` from older X11 builds — the X11 entry
  was the "Galaxy-Session (x11)" that started the Wayland compositor
  nested inside the greeter's X server.
- **Default per user**: the manager-specific knobs above
  (SDDM `LastSession`/Autologin, AccountsService `Session=`,
  greetd/Ly `command =`).
- **X11 and Wayland both**: GalaxyShell is a Wayland-native session;
  X11-only apps run through its XWayland. An X11-typed login
  (`XDG_SESSION_TYPE=x11`) is refused with exit 77 so no manager can
  start the Wayland compositor as if it were an X11 session — the
  development path (running `galaxy` nested inside an existing X11
  desktop, or under Xvfb) is unchanged and covered by the smoke suite.

## What is verified where

| Behaviour | Verified by |
|---|---|
| Session boots via `galaxy-session`, no auto-logout, IPC alive, panel painted, clean `exit=0` logout | `Tests/production-smoke.sh` `wayland` phase (live, every run) |
| Greeter-leftover `DISPLAY`/`WAYLAND_DISPLAY` never cause a nested session | same, `x11entry` + the `unset`s in the script |
| Slow logind VT flip / GPU still busy: seat retry, then visible failure (no invisible headless session) | same, `visfail` phase |
| Nested-X11 development run fills the host screen, no crash/keymap errors, graceful shutdown | same, `x11nested` phase (Xvfb) |
| `wayland-sessions` entry shipped, stale `xsessions` entry removed on install | same, `install` phase (DESTDIR) |
| Headless compositor boot, workspaces, DND, launcher, screenshot, SIGTERM | `Tests/smoke.sh` (live, every run) |
| logind lock/suspend/battery integration end-to-end (mock login1 + UPower) | `Tests/session-test.sh` (Xvfb + mock system bus) |
| Real-hardware DRM login | needs the machine: follow README *Sessions & login*, then the `galaxy-doctor` report |

The `wayland`/`visfail` phases substitute the headless backend for the
DRM one (`WLR_BACKENDS=headless`) so they can run in CI; on real
hardware the DRM backend is what `wlr_backend_autocreate` picks — every
other step (session script, IPC, painting, logout) is the identical
production path.
