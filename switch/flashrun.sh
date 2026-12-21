# flashrun.sh <from> <to> [eden|pc|both]: fresh game (test saves), recorded with flashes.exe. PC copies: autotest overlapped, autotest2 not.
cd /d/mp3recomp/tmp; S=UserData/NAND/title/00010004/524d3345/data/save.bin
pc() { [ $1 = autotest ] && export PRIME_GX_SLOW=${SLOW:-0};  cd $1; rm -f $S; MKW_PERF_STATS=1 PRIME_GX_OVERLAP=$2 PRIME_AUTOPILOT="0,-0.28;0.6,-0.28;-0.5,-0.28" PRIME_AUTOPILOT_DELAY=0 ./WiiCompiled.exe > ../$1.out 2>&1 & J=$!
  sleep 1; /d/mp3recomp/tmp/flashes.exe $(cat /proc/$J/winpid) D:/mp3recomp/tmp/fl_$1 $((F-1)) $((T-1)); kill $J; }
eden() { cd eden; D=user/sdmc/switch/prime3; rm -f $D/log.txt $D/$S user/log/eden_log.txt; cp ${NRO:-../nxout/prime3.nro} $D/; ./eden-cli.exe $D/prime3.nro > run.txt 2>&1 & J=$!
  sleep 1; /d/mp3recomp/tmp/flashes.exe $(cat /proc/$J/winpid) D:/mp3recomp/tmp/fl_eden $((F+EO-1)) $((T+EO-1)); kill $J; }
F=$1; T=$2; EO=${EO:-4}; W=${3:-both}
[ $W != eden ] && { (pc autotest 1) & (pc autotest2 ${O2:-0}) & }; [ $W != pc ] && (eden) & wait
