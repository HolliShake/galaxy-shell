#!/usr/bin/env bash
# spam-run3.sh — set up an Xvfb session for $GS, then run spam-fuzz3.py
# with the given seed. Usage: GS=<dir> ART=<dir> spam-run3.sh <seed>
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
ART="${ART:-/tmp/spamr3}"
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

# spam-fuzz3.py reads GALAXY_SHELL / GALAXY_PROBE from the environment
GALAXY_SHELL="$GS" GALAXY_PROBE="$PROBE" python3 "$PROBE/spam-fuzz3.py" "${1:-11}"
rc=$?
echo "--- error lines in $ART/galaxy.log ---"
grep -icE "failed to create drawable|rejected pixmap|GL error" "$ART/galaxy.log" || true
grep -iE "failed to create drawable|rejected pixmap|GL error" "$ART/galaxy.log" | sort | uniq -c | head -5
pkill -f "$GS/galaxy" 2>/dev/null
exit $rc
