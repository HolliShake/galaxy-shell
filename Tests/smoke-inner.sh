#!/usr/bin/env bash
# smoke-inner.sh — runs inside dbus-run-session; called by smoke.sh.
# $1 = shell root, $2 = artifacts dir, $3 = runtime dir (XDG_RUNTIME_DIR)
set -u
ROOT="$1"; ART="$2"; RUN="$3"
cd "$ROOT"

# Development sandboxes run the shell against an unpacked wlroots under
# /home/z/prefix; a normal installation has the libs on the default
# loader path and needs nothing of this.
if [ -d /home/z/prefix/usr/lib/x86_64-linux-gnu ]; then
    export LD_LIBRARY_PATH="/home/z/prefix/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
FAILURES=0
fail() { echo "FAIL: $1"; FAILURES=$((FAILURES+1)); }
pass() { echo "ok:   $1"; }

wait_for_socket() {
    for _ in $(seq 1 50); do
        ls "$RUN"/wayland-* >/dev/null 2>&1 && return 0
        sleep 0.1
    done
    return 1
}

# --- boot ---------------------------------------------------------------
./galaxy >"$RUN/galaxy.log" 2>&1 &
SHELL_PID=$!
if ! wait_for_socket; then
    fail "the compositor never created its Wayland socket"
    kill -9 "$SHELL_PID" 2>/dev/null
    exit 1
fi
sleep 1.5                       # let the panel/dock/wallpaper settle
if ! kill -0 "$SHELL_PID" 2>/dev/null; then
    fail "the compositor exited right after boot"
    exit 1
fi
pass "compositor boots headless (pid $SHELL_PID)"

# --- state --------------------------------------------------------------
if OUT="$(./Tools/galaxyctl state 2>&1)"; then
    pass "GetState answered over IPC"
    printf '%s\n' "$OUT" | head -1 >/dev/null   # state text logged above
else
    fail "GetState failed: $OUT"
fi

# --- workspaces ---------------------------------------------------------
if ./Tools/galaxyctl ws 2 >/dev/null 2>&1; then pass "SwitchWorkspace 2"; else fail "SwitchWorkspace 2"; fi
if ./Tools/galaxyctl ws 1 >/dev/null 2>&1; then pass "SwitchWorkspace 1"; else fail "SwitchWorkspace 1"; fi

# --- dnd ----------------------------------------------------------------
if ./Tools/galaxyctl dnd on  >/dev/null 2>&1; then pass "SetDnd on";  else fail "SetDnd on";  fi
if ./Tools/galaxyctl dnd off >/dev/null 2>&1; then pass "SetDnd off"; else fail "SetDnd off"; fi

# --- launcher -----------------------------------------------------------
if ./Tools/galaxyctl launcher >/dev/null 2>&1; then pass "OpenLauncher"; else fail "OpenLauncher"; fi
sleep 0.6
if ./Tools/galaxyctl launcher >/dev/null 2>&1; then pass "OpenLauncher (toggle close)"; else fail "OpenLauncher toggle"; fi
sleep 0.3

# --- screenshot ---------------------------------------------------------
SHOT="$ART/wayland-desktop.png"
if ./Tools/galaxyctl screenshot "$SHOT" >/dev/null 2>&1 && [ -s "$SHOT" ]; then
    pass "Screenshot wrote $SHOT ($(stat -c%s "$SHOT") bytes)"
    python3 - "$SHOT" <<'PYEOF' || fail "the screenshot is blank or unpainted"
import sys, struct, zlib

path = sys.argv[1]
data = open(path, 'rb').read()
assert data[:8] == b'\x89PNG\r\n\x1a\n', 'not a PNG'
pos, ihdr, idat = 8, None, []
while pos < len(data):
    length, typ = struct.unpack('>I4s', data[pos:pos+8])
    chunk = data[pos+8:pos+8+length]
    if typ == b'IHDR':
        ihdr = struct.unpack('>IIBBBBB', chunk)
    elif typ == b'IDAT':
        idat.append(chunk)
    pos += 12 + length
w, h, depth, ctype = ihdr[0], ihdr[1], ihdr[2], ihdr[3]
assert depth == 8 and ctype in (2, 6), 'not RGB/RGBA8'
bpp = 3 if ctype == 2 else 4
raw = zlib.decompress(b''.join(idat))
stride = w * bpp
# un-filter scanlines
px = bytearray(w * h * bpp)
prev = bytearray(stride)
for y in range(h):
    off = y * (stride + 1)
    ft = raw[off]
    line = bytearray(raw[off+1:off+1+stride])
    for x in range(stride):
        a = line[x-bpp] if x >= bpp else 0
        b = prev[x]
        c = prev[x-bpp] if x >= bpp else 0
        if ft == 1: line[x] = (line[x] + a) & 0xff
        elif ft == 2: line[x] = (line[x] + b) & 0xff
        elif ft == 3: line[x] = (line[x] + (a + b)//2) & 0xff
        elif ft == 4:
            p = a + b - c
            pa, pb, pc = abs(p-a), abs(p-b), abs(p-c)
            pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
            line[x] = (line[x] + pr) & 0xff
    px[y*stride:(y+1)*stride] = line
    prev = line
colors = set()
for i in range(0, len(px), bpp):
    colors.add(bytes(px[i:i+bpp]))
    if len(colors) > 4096:
        break
assert len(colors) > 128, f'image nearly blank ({len(colors)} colors)'
# the panel is a differently-colored band at the top of the scene
def rowcolors(y):
    s = set()
    for x in range(0, w, max(1, w//256)):
        s.add(bytes(px[y*stride + x*bpp : y*stride + x*bpp + bpp]))
    return s
top, mid = rowcolors(8), rowcolors(h//2)
assert top and mid and top != mid, 'top band (panel) does not differ from the wallpaper'
print(f'screenshot OK: {w}x{h}, {min(len(colors),4096)}+ colors, panel band painted')
PYEOF
else
    fail "Screenshot failed"
fi

# --- shutdown -----------------------------------------------------------
if kill -TERM "$SHELL_PID" 2>/dev/null; then
    for _ in $(seq 1 30); do
        kill -0 "$SHELL_PID" 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 "$SHELL_PID" 2>/dev/null; then
        fail "SIGTERM did not stop the shell"
        kill -9 "$SHELL_PID" 2>/dev/null
    else
        pass "SIGTERM shuts the compositor down gracefully"
    fi
else
    fail "the shell was already gone before shutdown"
fi

wait 2>/dev/null
[ "$FAILURES" -eq 0 ] || exit 1
exit 0
