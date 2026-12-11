#!/usr/bin/env python3
"""spam-fuzz3.py — minimize/restore spam with per-round PAINT verification.
For every settled round, each mapped window's tile must actually show the
window's color; a mapped-but-unpainted window is the failure the user
reported ("does not bring the window back").
"""
import subprocess, time, re, random, sys, os

_here = os.path.dirname(os.path.abspath(__file__))
P = os.environ.get("GALAXY_PROBE", _here)
GS = os.environ.get("GALAXY_SHELL", "")
if not GS:
    _guess = os.path.abspath(os.path.join(_here, "..", ".."))
    GS = _guess if os.path.isfile(os.path.join(_guess, "Makefile")) \
        else "/home/z/my-project/work/galaxyshell"
ART = os.environ.get("ART", "/tmp/spamv3")
os.makedirs(ART, exist_ok=True)   # xshot fopen fails without it
random.seed(int(sys.argv[1]) if len(sys.argv) > 1 else 11)

COLORS = {"Alpha — Browser": (0x88, 0x44, 0x22),
          "Beta — Editor": (0x22, 0x88, 0x44),
          "Gamma — Player": (0x22, 0x44, 0x88)}

def run(*a):
    return subprocess.run(a, capture_output=True, text=True)

def state():
    out = run(f"{P}/wminfo", "--list").stdout
    res = {}
    for line in out.splitlines():
        m = re.match(r"client 0x\w+ frame 0x\w+ mapped=(\d) "
                     r"geom=(-?\d+),(-?\d+) (\d+)x(\d+) state=(\d) "
                     r"active=(\w+) title=\"(.*)\"", line)
        if m:
            res[m.group(8)] = dict(mapped=m.group(1) == "1",
                                   st=int(m.group(6)),
                                   active=m.group(7) == "YES",
                                   x=int(m.group(2)), y=int(m.group(3)),
                                   w=int(m.group(4)), h=int(m.group(5)))
    return res

def motion(x, y):
    run(f"{P}/wminfo", "--motion-dock", str(x), str(y))

def click(x, y=750):
    run(f"{P}/wminfo", "--click-dock", str(x), str(y), "fast")

def paint_bad(s):
    """screenshot + check every mapped window's tile shows its color"""
    run(f"{GS}/tools/xshot", f"{ART}/live.ppm")
    try:
        with open(f"{ART}/live.ppm", "rb") as f:
            d = f.read()
        p = d.split(b"\n", 3)
        W, H = int(p[1].split()[0]), int(p[1].split()[1])
        pix = p[3]
    except Exception:
        return ["screenshot-failed"]
    def near(c, t, tol=35):
        return all(abs(a - b) <= tol for a, b in zip(c, t))
    bad = []
    for t, c in s.items():
        if not c["mapped"]:
            continue
        hit = tot = 0
        for y in range(c["y"] + 30, min(H - 6, c["y"] + c["h"] - 8), 5):
            for x in range(c["x"] + 12, min(W - 6, c["x"] + c["w"] - 8), 5):
                tot += 1
                o = (y * W + x) * 3
                if near((pix[o], pix[o+1], pix[o+2]), COLORS[t]):
                    hit += 1
        if tot and hit / tot < 0.55:
            bad.append(t)
    return bad

BTN = {"Alpha — Browser": (576, 638), "Beta — Editor": (643, 698),
       "Gamma — Player": (708, 762)}

fails = 0
rounds = 30
titles = list(BTN)
for r in range(rounds):
    t = random.choice(titles)
    lo, hi = BTN[t]
    x = random.randint(lo + 4, hi - 4)
    n = random.randint(4, 12)
    for i in range(n):
        xx = min(max(x + random.randint(-3, 3), lo + 2), hi - 2)
        if random.random() < 0.5:
            motion(xx, 750 + random.randint(-3, 2))
        click(xx)
        time.sleep(random.choice(
            [0.01, 0.03, 0.05, 0.08, 0.11, 0.14, 0.18, 0.22, 0.27, 0.30, 0.42]))
    time.sleep(1.3)
    s = state()
    c = s.get(t)
    if not c:
        print(f"R{r}: {t} GONE  FAIL"); fails += 1; continue
    if not c["mapped"] or c["st"] != 1:
        click(x)
        time.sleep(1.0)
        s = state(); c = s.get(t)
        if not c or not c["mapped"] or c["st"] != 1:
            print(f"R{r}: {t} STUCK minimized  FAIL")
            run(f"{GS}/tools/xshot", f"{ART}/stuck-r{r}.ppm")
            fails += 1
            click(x); time.sleep(0.9); click(x); time.sleep(0.9)
    bad = paint_bad(state())
    if bad:
        print(f"R{r}: PAINT FAIL {bad}")
        run(f"{GS}/tools/xshot", f"{ART}/paint-r{r}.ppm")
        s2 = state()
        for t2, c2 in s2.items():
            print(f"    {t2}: mapped={c2['mapped']} st={c2['st']} "
                  f"active={c2['active']} geom={c2['x']},{c2['y']} "
                  f"{c2['w']}x{c2['h']}")
        out = run("python3", f"{P}/ppmstat.py", f"{ART}/paint-r{r}.ppm").stdout
        print("    screen colors:", " | ".join(out.split("\n")[:6]))
        fails += 1
    else:
        print(f"R{r}: ok")
print("RESULT:", "PASS" if fails == 0 else f"FAIL ({fails})")
