#!/usr/bin/env bash
# spam-soak.sh — long minimize/restore soak with resource-leak monitoring.
# Watches Xvfb RSS (server-side pixmaps leak here) and galaxy RSS while a
# spam loop runs. Any steady growth = leak; exhaustion shows as
# "failed to create drawable" spam in the log.
set -u
# relocatable: probes live next to this script; the shell tree defaults to
# two levels up (tarball layout tests/spam/) or the sandbox work tree.
SD="$(cd "$(dirname "$0")" && pwd)"
PROBE="${PROBE:-$SD}"
GS="${GS:-}"
if [ -z "$GS" ]; then
    GS="$SD/../.."
    [ -f "$GS/Makefile" ] || GS=/home/z/my-project/work/galaxyshell
fi
for t in wminfo mkwin2; do          # probe binaries may not be prebuilt
    [ -x "$PROBE/$t" ] || cc -std=c2x -O1 -o "$PROBE/$t" "$PROBE/$t.c" -lX11 2>/dev/null
done
D=":88"
ART="${ART:-/tmp/spamsoak}"
ROUNDS="${1:-300}"
mkdir -p "$ART"
export DISPLAY="$D"

pkill -f "Xvfb $D" 2>/dev/null; sleep 0.2
pkill -f "$GS/galaxy" 2>/dev/null; sleep 0.3
rm -rf "$ART/xdg"
Xvfb "$D" -screen 0 1280x800x24 -nolisten tcp >"$ART/xvfb.log" 2>&1 &
sleep 0.8
XDG_CONFIG_HOME="$ART/xdg" env XDG_CONFIG_HOME="$ART/xdg" \
    GALAXY_ALLOW_SOFTWARE_GL=1 "$GS/galaxy" >"$ART/galaxy.log" 2>&1 &
sleep 1.8
"$PROBE/mkwin2" Alpha "Alpha — Browser" 0x884422 100 100 500 400 >/dev/null 2>&1 &
sleep 0.3
"$PROBE/mkwin2" Beta  "Beta — Editor"  0x228844 300 200 500 400 >/dev/null 2>&1 &
sleep 0.3
"$PROBE/mkwin2" Gamma "Gamma — Player" 0x224488 500 300 500 400 >/dev/null 2>&1 &
sleep 1.5
"$PROBE/wminfo" --warp 640 795 >/dev/null; sleep 0.8

rss() { awk '/VmRSS/{print $2}' /proc/$1/status 2>/dev/null; }
XPID=$(pgrep -f "Xvfb $D" | head -1)
GPID=$(pgrep -f "$GS/galaxy" | head -1)
echo "xvfb_pid=$XPID galaxy_pid=$GPID"

export GALAXY_PROBE="$PROBE"
python3 - "$ROUNDS" "$XPID" "$GPID" <<'EOF'
import subprocess, time, random, sys, re, os
P=os.environ.get("GALAXY_PROBE", "/home/z/my-project/scripts")
ROUNDS=int(sys.argv[1]); XPID=int(sys.argv[2]); GPID=int(sys.argv[3])
random.seed(4242)
def run(*a):
    return subprocess.run(a, capture_output=True, text=True)
def click(x):
    run(f"{P}/wminfo","--click-dock",str(x),"750","fast")
def rss(pid):
    try:
        with open(f"/proc/{pid}/status") as f:
            m=re.search(r"VmRSS:\s+(\d+)",f.read())
            return int(m.group(1)) if m else -1
    except Exception:
        return -1
BTN={"Alpha — Browser":607, "Beta — Editor":670, "Gamma — Player":735}
TITLES=list(BTN)
x0,y0=rss(XPID),rss(GPID)
print(f"baseline: xvfb={x0}kB galaxy={y0}kB")
samples=[(x0,y0)]
for r in range(ROUNDS):
    t=random.choice(TITLES); x=BTN[t]
    for i in range(random.randint(5,12)):
        click(x)
        time.sleep(random.choice([0.01,0.02,0.03,0.05,0.08]))
    time.sleep(0.9)
    if r % 25 == 24:
        s=(rss(XPID),rss(GPID)); samples.append(s)
        print(f"round {r+1}: xvfb={s[0]}kB galaxy={s[1]}kB")
print("growth: xvfb %+dkB  galaxy %+dkB" %
      (samples[-1][0]-samples[0][0], samples[-1][1]-samples[0][1]))
EOF
echo "--- error lines in galaxy.log ---"
grep -icE "failed to create drawable|rejected pixmap|GL error" "$ART/galaxy.log" || true
grep -iE "failed to create drawable|rejected pixmap|GL error" "$ART/galaxy.log" | head -5
