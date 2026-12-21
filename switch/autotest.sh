# usage: autotest.sh "<spots>" "<seconds for screenshots>"; runs the PC build in tmp/autotest with the autopilot
cd /d/mp3recomp/tmp/autotest; rm -f s_*.png
MKW_PERF_STATS=1 PRIME_AUTOPILOT="$1" PRIME_AUTOPILOT_DELAY=${3:-0} ./WiiCompiled.exe > ../autotest.out 2>&1 &
J=$!; s=0; for t in $2; do sleep $((t-s)); s=$t; W=$(cat /proc/$J/winpid); python ../../switch/shot.py s_$t.png $W; done
[ -n "$KEEP" ] || { kill $J; taskkill //PID $W //F >/dev/null 2>&1; }
