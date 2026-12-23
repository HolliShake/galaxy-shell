#!/usr/bin/env bash
# production-smoke-inner.sh — runs INSIDE dbus-run-session.
# $1 = phase (wayland | visfail | x11nested), $2 = shell root,
# $3 = artifacts dir, $4 = shared runtime dir.
set -u
PHASE="$1"; ROOT="$2"; ART="$3"; RUN="$4"
cd "$ROOT"

FAILURES=0
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES+1)); }
pass() { echo "ok:   $1"; }
end() { [ "$FAILURES" -eq 0 ] || exit 1; exit 0; }

wait_for_socket() {  # $1 = runtime dir, $2 = tries
    for _ in $(seq 1 "${2:-50}"); do
        ls "$1"/wayland-* >/dev/null 2>&1 && return 0
        sleep 0.1
    done
    return 1
}

case "$PHASE" in

# =====================================================================
wayland)
    # A display-manager-style login: the greeter hands the session a
    # minimal environment.  Nothing here sets GALAXY_SESSION — the
    # session script must export it itself.
    W="$RUN/wayland"
    mkdir -p "$W/xdgr" "$W/home"
    export XDG_RUNTIME_DIR="$W/xdgr"
    export HOME="$W/home"
    unset DISPLAY WAYLAND_DISPLAY XDG_CURRENT_DESKTOP
    export XDG_SESSION_TYPE=wayland XDG_SEAT=seat0
    export XDG_SESSION_DESKTOP=galaxyshell DESKTOP_SESSION=galaxyshell
    export PATH="/usr/bin:/bin"
    # CI substitution for the real GPU (baremetal: the DRM backend)
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1

    "$ROOT/Tools/galaxy-session" >"$RUN/wayland/session-out.log" 2>&1 &
    SESS=$!
    if ! wait_for_socket "$XDG_RUNTIME_DIR" 80; then
        fail "the session never created its Wayland socket"
        kill -9 "$SESS" 2>/dev/null
        tail -20 "$RUN/wayland/session-out.log"
        end
    fi
    sleep 2
    kill -0 "$SESS" 2>/dev/null || {
        fail "the session died right after boot (the auto-logout)"
        tail -20 "$RUN/wayland/session-out.log"; end
    }
    pass "session up through galaxy-session (no auto-logout)"

    SLOG="$HOME/.local/state/galaxyshell/session.log"
    grep -q 'session start:' "$SLOG" 2>/dev/null \
        && pass "session.log carries the start line" \
        || fail "no start line in session.log"
    grep -q "GALAXY_SESSION" "$RUN/wayland/session-out.log" \
        && fail "GALAXY_SESSION leaked in from the outside" \
        || pass "GALAXY_SESSION is the session script's own (not inherited)"

    if OUT="$(Tools/galaxyctl state 2>&1)"; then
        pass "Control IPC answered inside the session"
    else
        fail "GetState failed inside the session: $OUT"
    fi

    SHOT="$ART/production-wayland-session.png"
    if Tools/galaxyctl screenshot "$SHOT" >/dev/null 2>&1 && [ -s "$SHOT" ] \
            && python3 Tests/png-check.py "$SHOT" --panel-band; then
        pass "live session screenshot painted (panel band over wallpaper)"
        cp -f "$SHOT" "$ART/wayland-desktop.png"
    else
        fail "session screenshot missing or blank"
    fi

    # a clean logout: the DM reads exit 0 as "user logged out normally"
    kill -TERM "$SESS" 2>/dev/null
    for _ in $(seq 1 60); do
        kill -0 "$SESS" 2>/dev/null || break
        sleep 0.1
    done
    wait "$SESS"; RC=$?
    [ "$RC" -eq 0 ] && pass "clean logout (session exit 0)" \
        || fail "session exited $RC on logout"
    grep -q 'session end: exit=0' "$SLOG" 2>/dev/null \
        && pass "session.log records the clean end" \
        || fail "session.log has no clean end line"
    if grep -qiE 'signal 11|segfault|crashed' "$SLOG" 2>/dev/null; then
        fail "crash lines in the session log"
    fi
    end
    ;;

# =====================================================================
visfail)
    # A real login whose seat never appears.  WLR_BACKENDS=drm forces
    # the production backend; in this sandbox it cannot open a DRM
    # device, which is exactly the "GPU busy / seat not registered yet"
    # state a just-crashed session or a slow logind VT flip produces.
    W="$RUN/visfail"
    mkdir -p "$W/xdgr" "$W/home"
    export XDG_RUNTIME_DIR="$W/xdgr"
    export HOME="$W/home"
    unset DISPLAY WAYLAND_DISPLAY
    export XDG_SESSION_TYPE=wayland XDG_SEAT=seat0
    export PATH="/usr/bin:/bin"
    export WLR_BACKENDS=drm
    unset WLR_RENDERER

    timeout -s KILL 90 "$ROOT/Tools/galaxy-session" \
        >"$RUN/visfail/session-out.log" 2>&1
    RC=$?
    SLOG="$HOME/.local/state/galaxyshell/session.log"
    if [ "$RC" -eq 0 ]; then
        fail "an unavailable seat still produced exit 0"
    else
        pass "real login with no seat fails visibly (exit $RC)"
    fi
    if grep -q 're-execing headless' "$SLOG" "$RUN/visfail/session-out.log" 2>/dev/null; then
        fail "the session silently re-exec'd headless (invisible session)"
    else
        pass "no invisible headless re-exec in a real login"
    fi
    if ls "$XDG_RUNTIME_DIR"/wayland-* >/dev/null 2>&1; then
        fail "a wayland socket lingers after the failed login"
    else
        pass "no socket left behind (greeter stays in charge)"
    fi
    end
    ;;

# =====================================================================
x11nested)
    # The development path: `galaxy` started by hand inside an existing
    # X11 desktop.  Xvfb stands in for that desktop.
    W="$RUN/x11nested"
    mkdir -p "$W/xdgr" "$W/home"
    export XDG_RUNTIME_DIR="$W/xdgr"
    export HOME="$W/home"
    Xvfb :97 -screen 0 1920x1080x24 -nolisten tcp \
        >"$W/xvfb.log" 2>&1 &
    XVFB=$!
    sleep 1.5
    export DISPLAY=:97
    unset WAYLAND_DISPLAY
    export WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
    unset WLR_BACKENDS

    "$ROOT/galaxy" >"$W/galaxy.log" 2>&1 &
    GAL=$!
    if ! wait_for_socket "$XDG_RUNTIME_DIR" 80; then
        fail "the nested shell never created its socket"
        kill -9 "$GAL" "$XVFB" 2>/dev/null; tail -20 "$W/galaxy.log"; end
    fi
    sleep 4                       # let fill_screens commit the host mode
    kill -0 "$GAL" 2>/dev/null || {
        fail "the nested shell died"; tail -20 "$W/galaxy.log"; end
    }
    if grep -qiE 'signal 11|segfault|crashed with' "$W/galaxy.log"; then
        fail "crash lines in the nested run"
    else
        pass "nested X11 run: no crash lines"
    fi
    if grep -q 'keymap does not match' "$W/galaxy.log"; then
        fail "keyboard keymap errors in the nested run"
    else
        pass "nested X11 run: no keymap errors"
    fi

    SHOT="$ART/production-x11-nested.png"
    if Tools/galaxyctl screenshot "$SHOT" >/dev/null 2>&1 && [ -s "$SHOT" ] \
            && python3 Tests/png-check.py "$SHOT" --panel-band; then
        pass "nested X11 screenshot painted at host-screen size"
    else
        fail "nested X11 screenshot missing or blank"
    fi

    kill -TERM "$GAL" 2>/dev/null
    for _ in $(seq 1 40); do
        kill -0 "$GAL" 2>/dev/null || break
        sleep 0.1
    done
    kill -0 "$GAL" 2>/dev/null && fail "nested shell ignored SIGTERM" \
        || pass "nested X11 run shuts down gracefully"
    wait "$GAL" 2>/dev/null
    kill -TERM "$XVFB" 2>/dev/null; wait "$XVFB" 2>/dev/null
    end
    ;;

*) echo "unknown phase $PHASE" >&2; exit 2 ;;
esac
