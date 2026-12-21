# visor.sh [left|right|both]: the Norion save on two PC copies, scan visor (left) and the other visor (right) from 20 s on.
# Prints "game/gx" processor times per window of 240 frames and the texture checks; pictures in tmp/fl_autotest(2).
cd /d/mp3recomp/tmp
run(){ cp saves/${SAVE:-norion-173342}/*.bin $1/UserData/NAND/title/00010004/524d3345/data/; cp p3build/WiiCompiled.exe $1/; (cd $1; MKW_PERF_STATS=1 PRIME_STICK_LOOK=1 PRIME_PAD_SCRIPT=D:/mp3recomp/tmp/$2 PRIME_AUTOPILOT="0,-0.28;0.6,-0.28;-0.5,-0.28" ./WiiCompiled.exe > ../gx_$1.out 2>&1 & J=$!; sleep 1; timeout 80 /d/mp3recomp/tmp/flashes.exe $(cat /proc/$J/winpid) D:/mp3recomp/tmp/fl_$1 ${T:-62 64} >/dev/null; kill $J); }
run autotest pad_scanl.txt & run autotest2 pad_scanr.txt & wait
for a in autotest autotest2; do echo; echo $a; grep "cpu ms" gx_$a.out | awk '{printf "%s/%s ",$5,$7}'; grep "\[textures\]" gx_$a.out; done
