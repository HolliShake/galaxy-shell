# GalaxyShell — freedesktop.org conformance audit

Audit of every freedesktop.org specification that applies to the shell,
which requirements GalaxyShell meets, and what was fixed where. The
assertions are automated: `make check-fdconf` (Tests/fdconf-test.sh +
Tests/fdconf-test.c) runs a live shell under Xvfb and fails on any
deviation; the suite is part of `make test`.

Specifications are cited by their canonical URLs; requirements below
are paraphrased (the spec pages themselves are the authoritative text).

Legend: **conforms** (implemented and asserted), **fixed** (a deviation
found by this audit and repaired), **partial** (implemented with a
documented simplification), **not supported** (out of scope for an X11
shell and not advertised in `_NET_SUPPORTED`).

---

## 1. EWMH — Extended Window Manager Hints
<https://specifications.freedesktop.org/wm-spec/latest.html>

### Root properties

| Requirement | Status |
| --- | --- |
| `_NET_SUPPORTED` lists every supported atom | **conforms** — the list matches what the dispatch really handles (asserted) |
| `_NET_SUPPORTING_WM_CHECK` window + `_NET_WM_NAME` | **conforms** — created at init, asserted by the suite |
| `_NET_NUMBER_OF_DESKTOPS` | **conforms** — published from the configured workspace count |
| `_NET_DESKTOP_NAMES`, NUL-separated UTF-8 | **conforms** — asserted |
| `_NET_CURRENT_DESKTOP` | **conforms** — republished on every switch, and switching via root ClientMessage asserted |
| `_NET_DESKTOP_VIEWPORT` | **fixed** — was not published at all; the spec says a WM without viewports publishes one (0,0) pair per desktop. Now published at init; per-desktop pairs of zeros asserted |
| `_NET_DESKTOP_GEOMETRY` | **fixed** — was not published; now tracks the screen and is refreshed on RandR size changes; asserted |
| `_NET_WORKAREA` | **fixed** — was a single quadruple; the spec format is 4 values **per desktop**. Now `4 × number_of_desktops` values, recomputed from the panel, the reserved dock band and external struts; asserted |
| `_NET_CLIENT_LIST` / `_NET_CLIENT_LIST_STACKING` | **conforms** — MRU order maintained on manage/unmanage (smoke suite asserts growth from 3 to 4 and shrink after close) |
| `_NET_ACTIVE_WINDOW` | **conforms** — republished on focus change |
| `_NET_VIRTUAL_ROOTS`, `_NET_SHOWING_DESKTOP` | **not supported** — not applicable (no virtual roots; "show desktop" is a future item) |

### Root ClientMessages

| Requirement | Status |
| --- | --- |
| `_NET_CURRENT_DESKTOP` (switch) | **conforms** — asserted |
| `_NET_ACTIVE_WINDOW` (activate) | **conforms** — always honored; the source indication is not used to refuse focus |
| `_NET_CLOSE_WINDOW` | **conforms** — routed to the WM_DELETE_WINDOW path |
| `_NET_RESTACK_WINDOW` | **fixed** — was not implemented; now handled (Above/Below, optional sibling) and asserted through the frame's stacking position |
| `_NET_WM_DESKTOP` (move to desktop) | **conforms** |
| `_NET_DESKTOP_VIEWPORT` / `_NET_DESKTOP_GEOMETRY` requests | **absorbed** — no viewports, desktops are not resized; the properties stay spec-correct |

### Per-client properties and messages

| Requirement | Status |
| --- | --- |
| `_NET_WM_STATE` published and kept current | **conforms** — fullscreen, maximized VERT+HORZ pair, demands-attention, hidden, skip-taskbar |
| `_NET_WM_STATE_FULLSCREEN` honored when mapping with it set | **conforms** (pre-existing; smoke-asserted) |
| `_NET_WM_STATE` ADD/REMOVE/TOGGLE messages | **fixed** — only fullscreen/maximized were handled although `DEMANDS_ATTENTION` was already published; now demands-attention (urgency) and hidden (minimize/restore) are handled and asserted |
| `_NET_WM_STATE_HIDDEN` | **fixed** — was never published; now set while the window is minimized or on a non-visible desktop (external taskbars key on it), asserted across minimize and desktop switches |
| `_NET_WM_STATE_SKIP_TASKBAR` echoed | **fixed** — read at manage for windows that map with it, republished, and the shell's own dock skips such windows |
| `_NET_WM_ALLOWED_ACTIONS` | **conforms** — move/resize/close/fullscreen/maximize published per client, asserted |
| `_NET_FRAME_EXTENTS` | **conforms** — republished on every geometry-affecting change, asserted |
| `_NET_WM_WINDOW_TYPE` (dock/dialog/utility/splash/toolbar/menu/tooltip) | **conforms** — dock adoption, dialog/transient float handling |
| `_NET_WM_ICON`, `_NET_WM_ICON_GEOMETRY` | icon is read (dock, title bars); `ICON_GEOMETRY` (minimize target) is **not supported** — the genie warps into the dock button instead |
| `_NET_WM_WINDOW_OPACITY` | **conforms** — applied live (smoke-asserted) |
| `_NET_WM_STRUT` / `_NET_WM_STRUT_PARTIAL` | **fixed** — were ignored entirely; now read from dock-type clients (validated, edge widths only), combined into `_NET_WORKAREA` and into the tiling/snap/maximize region through `ewmh_workarea()`, live on map/unmap/property change; asserted (a dock reserving 96 px shrinks the work area, destroying it restores the area) |
| `_NET_WM_MOVERESIZE` | **conforms** — starts an interactive drag |
| `_NET_WM_STATE_MODAL`, `_ABOVE`/`_BELOW`, `_SHADED`, `_STICKY` | **not supported** — not advertised in `_NET_SUPPORTED` |

---

## 2. ICCCM — Inter-Client Communication Conventions Manual
<https://www.x.org/releases/X11R7.6/doc/xproto/x11protocol.html>
(ICCCM chapters 4, appendix A of the Xlib manual)

| Requirement | Status |
| --- | --- |
| `WM_STATE` NormalState/IconicState maintained | **conforms** — asserted through map / minimize / restore / desktop switch |
| `WM_CHANGE_STATE` IconicState (client-side iconify) | **fixed** — was not handled; now iconifies (and restores on NormalState), asserted |
| `WM_PROTOCOLS` / `WM_DELETE_WINDOW` / `WM_TAKE_FOCUS` | **conforms** — polite close + focus delivery (smoke-asserted) |
| `WM_NORMAL_HINTS` re-read on change | **conforms** (pre-existing) |
| `WM_HINTS` urgency flag | **conforms** — drives the urgent title bar + panel (pre-existing) |
| `WM_TRANSIENT_FOR` | **conforms** — dialogs float |
| `WM_NAME` / `_NET_WM_NAME` | **conforms** — title updates live |
| Withdraw-on-unmap, save set, reparent semantics | **fixed** — the **reparented-adoptee race**: a window that existed before the shell became the WM is mapped when `XReparentWindow` runs; the X server then generates real `UnmapNotify` events for it (one per event channel the WM listens on), which the dispatch mistook for a client withdrawal — the shell unmanaged the window seconds after adopting it, leaving pre-existing windows unmanaged forever. The dispatch now matches the events against the reparent request's serial and keeps the client. Asserted by the suite (windows mapped before WM startup survive and answer EWMH requests) |
| Synthetic `ConfigureNotify` after refused/translated requests (ICCCM 4.1.5) | **conforms** (pre-existing; covered by session-environment/smoke) |

---

## 3. System Tray (XEmbed)
<https://specifications.freedesktop.org/systemtray-spec/latest.html>

| Requirement | Status |
| --- | --- |
| Own `_NET_SYSTEM_TRAY_S<n>` selection, a `SYSTEM_TRAY_REQUEST_DOCK` opcode target | **conforms** |
| `_XEMBED` protocol, `XEMBED_EMBEDDED_NOTIFY` acknowledge | **conforms** |
| `_XEMBED_INFO` mapped flag respected | **conforms** |
| `_NET_SYSTEM_TRAY_OPCODE` / `_NET_SYSTEM_TRAY_MESSAGE` balloons | opcodes handled; balloon **messages not displayed** (tray icons show; balloon text is out of scope) |
| `_NET_SYSTEM_TRAY_ORIENTATION`, `_NET_SYSTEM_TRAY_VISUAL` published | **conforms** (ARGB visual published) |

## 4. StatusNotifierItem (appindicator/KDE, spec hosted on freedesktop)
<https://www.freedesktop.org/wiki/Specifications/StatusNotifierItem/>

Watcher, item tracking, property reads, signal subscription, click /
secondary / scroll routing, DBusMenu delegation — **conforms**
(smoke suite, section 1 of TODO.md).

## 5. Desktop Notifications
<https://specifications.freedesktop.org/notification-spec/latest.html/>

Notify / CloseNotification / NotificationClosed / ActionInvoked,
capabilities reported accurately, urgency, replace-id, markup subset,
introspection — **conforms** (smoke suite asserts each).

## 6. Desktop Entry Specification
<https://specifications.freedesktop.org/desktop-entry-spec/latest.html>

Type=Application entries, `NoDisplay`/`Hidden` masking, duplicate
replacement by priority, `Actions=`, `Terminal=true` — **conforms**
(launcher suite). `Type=Link`/`Directory` entries are skipped.

## 7. Icon Theme Specification
<https://specifications.freedesktop.org/icon-theme-spec/latest.html>

Theme inheritance, hicolor fallback, PNG/XPM/SVG, MinSize/MaxSize
scaling — **conforms** (`Tests/icon-test.c`, smoke theme flip).

## 8. XDG Base Directory Specification
<https://specifications.freedesktop.org/basedir-spec/latest.html>

Config from `/etc/xdg/galaxyshell` then `~/.config/galaxyshell`, data
dirs for pins/theme state — **conforms**.

## 9. XSETTINGS
<https://specifications.freedesktop.org/xsettings-spec/latest.html>

Manager selection claimed after config load, serial-incremented
republish on config change, GTK theme/icon theme/cursor theme keys —
**conforms** (smoke: XSETTINGS follows config).

## 10. D-Bus specification (standard interfaces)
<https://dbus.freedesktop.org/doc/dbus-specification.html>

| Requirement | Status |
| --- | --- |
| `org.freedesktop.DBus.Introspectable.Introspect` | **fixed** — `org.galaxyshell.Control` now returns its interface XML (methods + signals); Notifications and the SNI watcher already had introspection. Asserted by the stabilization suite |
| `org.freedesktop.DBus.Properties` | **conforms** where properties are exposed (SNI items are read as a client; the shell's own services expose methods/signals only) |
| Method-call reply/error discipline (deferred replies for the polkit agent) | **conforms** (polkit-test) |

## 11. Startup Notification
<https://standards.freedesktop.org/startup-notification-spec/startup-notification-latest.html>

**Not supported** — the dock/launcher do not consume `_NET_STARTUP_ID`
or implement the launch feedback protocol. Not advertised.

## 12. Menu / Shared MIME-info / Trash
<https://specifications.freedesktop.org/menu-spec/latest.html>

**Not supported** — the launcher scans application directories directly
(also honoring `XDG_DATA_DIRS`), rather than parsing `applications.menu`.

---

## Automation

`Tests/fdconf-test.sh` (+ `Tests/fdconf-test.c`, run by
`make check-fdconf` and included in `make test`) drives a live shell
under Xvfb and asserts, among others: the `_NET_SUPPORTED` contents,
viewport/geometry formats, the per-desktop work area, WM_STATE
transitions, WM_CHANGE_STATE, the state message semantics, restack
stacking, struts reserve/release and skip-taskbar echo — 18 checks,
all of which must pass (100%) for `make test` to succeed.
