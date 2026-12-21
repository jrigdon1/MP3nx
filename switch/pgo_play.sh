# plays the four copies in tmp/pgo/run1..4 with the recording build at once; leaves tmp/pgo/runN.profraw
cd /d/mp3recomp
for i in 1 2 3 4; do d=/d/mp3recomp/tmp/pgo/run$i; cp tmp/pgo/WiiCompiled.exe $d/
( cd $d; MKW_PERF_STATS=1 LLVM_PROFILE_FILE="D:/mp3recomp/tmp/pgo/run$i.profraw" PRIME_AUTOPILOT="0,-0.28;0.6,-0.28;-0.5,-0.28" ./WiiCompiled.exe > out.txt 2>&1 & J=$!; sleep ${1:-110}; W=$(cat /proc/$J/winpid); python /d/mp3recomp/switch/shot.py b.png $W; taskkill //PID $W //F >/dev/null 2>&1 ) & done; wait
for i in 1 2 3 4; do grep "cpu ms" tmp/pgo/run$i/out.txt | tail -1; done
