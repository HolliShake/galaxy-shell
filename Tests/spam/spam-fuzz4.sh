#!/usr/bin/env bash
# spam-fuzz4.sh — ultra-aggressive taskbar minimize/restore spam.
# 3 windows, 100 rounds, click intervals down to 5 ms, mixed single- and
# multi-button bursts; per-round paint verification + galaxy.log error scan
# ("failed to create drawable", "rejected pixmap", GL errors).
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
ART="${ART:-/tmp/spamv4}"
mkdir -p "$ART"
export DISPLAY="$D"

SEED="${1:-77}"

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

export GALAXY_PROBE="$PROBE" GALAXY_SHELL="$GS" ART="$ART"
python3 - "$SEED" <<'EOF'
import subprocess, time, re, random, sys, os
P=os.environ.get("GALAXY_PROBE", "/home/z/my-project/scripts")
GS=os.environ.get("GALAXY_SHELL", "/home/z/my-project/work/galaxyshell")
ART=os.environ.get("ART", "/tmp/spamv4")
random.seed(int(sys.argv[1]))
def run(*a):
    return subprocess.run(a, capture_output=True, text=True)
def state():
    out = run(f"{P}/wminfo","--list").stdout
    res={}
    for line in out.splitlines():
        m = re.match(r"client 0x\w+ frame 0x\w+ mapped=(\d) "
                     r"geom=(-?\d+),(-?\d+) (\d+)x(\d+) state=(\d) "
                     r"active=(\w+) title=\"(.*)\"", line)
        if m:
            res[m.group(8)] = dict(mapped=m.group(1)=="1",
                                   st=int(m.group(6)),
                                   active=m.group(7)=="YES",
                                   x=int(m.group(2)),y=int(m.group(3)),
                                   w=int(m.group(4)),h=int(m.group(5)))
    return res
def click(x):
    run(f"{P}/wminfo","--click-dock",str(x),"750","fast")
def paint_bad(s):
    """screenshot + every mapped window's tile must show its color"""
    run(f"{GS}/tools/xshot",f"{ART}/live.ppm")
    try:
        with open(f"{ART}/live.ppm","rb") as f:
            d=f.read()
        p=d.split(b"\n",3)
        W,H=int(p[1].split()[0]),int(p[1].split()[1])
        pix=p[3]
        stride=W*3
    except Exception:
        return ["screenshot unreadable"]
    COLORS={"Alpha — Browser":(0x88,0x44,0x22),
            "Beta — Editor":(0x22,0x88,0x44),
            "Gamma — Player":(0x22,0x44,0x88)}
    bad=[]
    for t,c in s.items():
        if not c["mapped"] or c["st"]!=1:
            continue
        rgb=COLORS[t]
        cx=c["x"]+c["w"]//2; cy=c["y"]+c["h"]//2
        if not (0<=cx<W and 0<=cy<H):
            continue
        o=cy*stride+cx*3
        got=(pix[o],pix[o+1],pix[o+2])
        dmax=max(abs(got[i]-rgb[i]) for i in range(3))
        if dmax>40:
            bad.append(f"{t} tile shows rgb{got} want {rgb}")
    return bad

BTN={"Alpha — Browser":607, "Beta — Editor":670, "Gamma — Player":735}
TITLES=list(BTN)
fails=0; rounds=100
print(f"=== ultra spam fuzz seed={sys.argv[1]} ({rounds} rounds) ===")
for r in range(rounds):
    mode=random.random()
    if mode<0.55:      # single-button burst
        title=random.choice(TITLES); x=BTN[title]
        n=random.randint(4,14)
        for i in range(n):
            click(x)
            time.sleep(random.choice([0.005,0.008,0.012,0.02,0.03,0.05,0.08]))
    elif mode<0.85:    # cross-button burst (switch apps mid-spam)
        for i in range(random.randint(4,10)):
            t=random.choice(TITLES); click(BTN[t])
            time.sleep(random.choice([0.005,0.01,0.02,0.04]))
    else:              # very slow deliberate toggles
        t=random.choice(TITLES); click(BTN[t]); time.sleep(0.35)
        click(BTN[t]); time.sleep(0.35)
    time.sleep(1.1)     # let animations settle
    s=state()
    if not s:
        print(f"  R{r}: client list EMPTY — FAIL"); fails+=1; continue
    for t in TITLES:
        c=s.get(t)
        if not c:
            print(f"  R{r}: {t} GONE — FAIL"); fails+=1; continue
        if not c["mapped"] or c["st"]!=1:
            # a burst can legitimately end minimized; one click must restore
            click(BTN[t]); time.sleep(1.0)
            s=state(); c=s.get(t)
            if not c or not c["mapped"] or c["st"]!=1:
                print(f"  R{r}: {t} STUCK minimized (mapped={c and c['mapped']} "
                      f"state={c and c['st']}) — FAIL"); fails+=1
                run(f"{GS}/tools/xshot",f"{ART}/stuck-r{r}.ppm")
                click(BTN[t]); time.sleep(0.9); click(BTN[t]); time.sleep(0.9)
                continue
    # settle, then verify paint of every mapped window
    time.sleep(0.4)
    s=state()
    bad=paint_bad(s)
    for b in bad:
        print(f"  R{r}: PAINT FAIL: {b}"); fails+=1

# final state: everything must be reachable, mapped and painted
s=state()
for t in TITLES:
    c=s.get(t)
    if c and (not c["mapped"] or c["st"]!=1):
        click(BTN[t]); time.sleep(1.0)
s=state()
ok=all(s.get(t) and s[t]["mapped"] and s[t]["st"]==1 for t in TITLES)
print("  all restored:", "OK" if ok else "FAIL")
fails += 0 if ok else 1
bad=paint_bad(s)
for b in bad:
    print(f"  FINAL PAINT FAIL: {b}"); fails+=1
print("RESULT:", "PASS" if fails==0 else f"FAIL ({fails})")
EOF
rc=$?
echo "--- error lines in galaxy.log ---"
grep -icE "failed to create drawable|rejected pixmap|GL error" "$ART/galaxy.log" || true
grep -iE "failed to create drawable|rejected pixmap|GL error" "$ART/galaxy.log" | sort | uniq -c | head -5
exit $rc
