# newgame_pc.sh <from> <to> <step>: two PC copies start a fresh game at the same time, autotest with the overlapped
# graphics worker as on the Switch, autotest2 without; pictures n_<second>.png in each folder.
cd /d/mp3recomp/tmp
one() { cd $1; rm -f n_*.png UserData/NAND/title/00010004/524d3345/data/save.bin
  MKW_PERF_STATS=1 PRIME_GX_OVERLAP=$2 PRIME_AUTOPILOT="${SPOTS:-0,-0.28;0.6,-0.28;-0.5,-0.28}" PRIME_AUTOPILOT_DELAY=0 ./WiiCompiled.exe > ../$1.out 2>&1 & 
  J=$!; s0=$SECONDS; W=
  for ((t=$3;t<=$4;t+=$5)); do while [ $((SECONDS-s0)) -lt $t ]; do sleep 0.2; done; W=$(cat /proc/$J/winpid); python ../../switch/shot.py n_$(printf %03d $t).png $W >/dev/null; done
  kill $J; }
one autotest 1 $1 $2 $3 & one autotest2 0 $1 $2 $3 & wait
