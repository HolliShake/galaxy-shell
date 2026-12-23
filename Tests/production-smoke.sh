#!/usr/bin/env bash
# production-smoke.sh — the baremetal / session-level smoke gate (Tests/).
#
# smoke.sh proves the compositor works headless as a developer run.
# This suite proves the things a PRODUCTION login depends on — the
# layer between the display manager and the compositor:
#
#   build      the shell + tools exist and every library resolves
#              (the "built fine but the loader cannot start it" class)
#   wayland    a DM-style login through Tools/galaxy-session: the
#              session script exports the right environment
#              (GALAXY_SESSION, native-Wayland, no greeter DISPLAY),
#              the compositor stays up (no auto-logout), the Control
#              IPC answers, the panel is painted, a real screenshot is
#              non-blank, and SIGTERM logs out cleanly (exit=0 — the
#              status a DM reads as a normal logout).
#   x11entry   the stale X11 session entry is refused: a login that
#              arrives as XDG_SESSION_TYPE=x11 exits 77 with a warning
#              instead of starting the Wayland compositor nested in
#              the greeter's X server.
#   x11nested  the nested-X11 path still works for development:
#              inside Xvfb the shell fills the host screen, paints a
#              non-blank scene, stays up with no crash or keymap
#              errors, and shuts down gracefully.
#   visfail    a real login whose seat never appears FAILS VISIBLY:
#              nonzero exit back to the greeter, and NO invisible
#              headless re-exec (the GALAXY_SESSION policy).
#   install    a DESTDIR install ships wayland-sessions/galaxyshell.desktop
#              and removes the stale xsessions entry.
#
# On real hardware the DRM backend is what runs; in CI/sandbox the
# wayland phase substitutes the headless backend (WLR_BACKENDS=headless)
# for the real one — every other step (session script, IPC, painting,
# logout) is the identical production path.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
ART="$HERE/artifacts-production"
RUN="$(mktemp -d /tmp/galaxy-prodsmoke.XXXXXX)"
mkdir -p "$ART" "$RUN"

FAILURES=0
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES+1)); }
pass() { echo "ok:   $1"; }

# Build/run-time paths: a dev prefix (this sandbox or /home/z/prefix)
# when present; an installed production machine needs neither.
for p in /home/z/my-project/prefix/usr/lib/x86_64-linux-gnu \
         /home/z/prefix/usr/lib/x86_64-linux-gnu; do
    if [ -d "$p" ]; then
        export LD_LIBRARY_PATH="$p${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
        pc="${p%/lib/x86_64-linux-gnu}/lib/x86_64-linux-gnu/pkgconfig"
        [ -d "$pc" ] && \
            export PKG_CONFIG_PATH="$pc${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
        pc="${p%/lib/x86_64-linux-gnu}/share/pkgconfig"
        [ -d "$pc" ] && \
            export PKG_CONFIG_PATH="$pc${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    fi
done
export PATH="$ROOT:$ROOT/Tools:$PATH"

# ----------------------------------------------------------- build
if [ -x "$ROOT/galaxy" ] && [ -x "$ROOT/Tools/galaxyctl" ]; then
    if ldd "$ROOT/galaxy" 2>/dev/null | grep -q 'not found'; then
        fail "galaxy binary has unresolved libraries"
    else
        pass "baremetal build present; every library resolves"
    fi
else
    fail "galaxy / galaxyctl not built (run make first)"
    echo "1 failure(s)"; exit 1
fi

# -------------------------------------------------------- x11entry
OUT="$(XDG_SESSION_TYPE=x11 timeout 30 "$ROOT/Tools/galaxy-session" 2>&1)"
RC=$?
if [ "$RC" -eq 77 ] && printf '%s' "$OUT" | grep -q 'Wayland only'; then
    pass "an x11-typed login is refused with exit 77"
else
    fail "x11 entry not refused (rc=$RC): $OUT"
fi

# phases that need a session bus run through the inner script
for PHASE in wayland visfail; do
    if ! dbus-run-session -- bash "$HERE/production-smoke-inner.sh" \
            "$PHASE" "$ROOT" "$ART" "$RUN"; then
        fail "phase $PHASE (see $RUN/$PHASE.log)"
    fi
done

# x11nested drives its own Xvfb + session bus
if ! dbus-run-session -- bash "$HERE/production-smoke-inner.sh" \
        x11nested "$ROOT" "$ART" "$RUN"; then
    fail "phase x11nested (see $RUN/x11nested.log)"
fi

# -------------------------------------------------------- install
DEST="$RUN/root"
if (cd "$ROOT" && make -s install DESTDIR="$DEST" >/dev/null 2>&1); then
    ok=1
    [ -f "$DEST/usr/local/share/wayland-sessions/galaxyshell.desktop" ] \
        || { ok=0; fail "install: wayland-sessions entry missing"; }
    [ -e "$DEST/usr/local/share/xsessions/galaxyshell.desktop" ] \
        && { ok=0; fail "install: stale xsessions entry still installed"; }
    grep -q '^Exec=galaxy-session$' \
        "$DEST/usr/local/share/wayland-sessions/galaxyshell.desktop" 2>/dev/null \
        || { ok=0; fail "install: Exec line is not galaxy-session"; }
    [ "$ok" = 1 ] && pass "install: wayland-sessions entry shipped, xsessions removed"
else
    fail "make install DESTDIR failed"
fi

if [ "$FAILURES" -eq 0 ]; then
    echo "production smoke test complete"
    rm -rf "$RUN"
    exit 0
fi
echo "$FAILURES failure(s); runtime kept at $RUN"
exit 1
