# go.sh [seconds] [lines]: build, link, run in the emulator. SHOTS as in eden.sh.
cd /d/mp3recomp; bash switch/build_runtime.sh 2>&1 | tail -1; grep "error:" tmp/nxrt.log | head -30
grep -q "^FAILED" tmp/nxrt.log && exit 1
python switch/link.py 2>&1 | tail -3
rm -f tmp/eden_*.png; bash switch/eden.sh ${1:-40} ${2:-40}; ls tmp/eden_*.png 2>/dev/null
