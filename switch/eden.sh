# eden.sh [max seconds] [tail lines]: boots tmp/nxout/prime3.nro in the Eden test copy (tmp/eden).
# W=edenw_0 uses that copy instead (pictures edenw_0_N.png).
# SHOTS="20 40" also saves the window as tmp/eden_20.png and so on.
# Stops early when the emulator exits, reports an access to a bad address, or the log is quiet for 15 s.
W=${W:-eden}; cd /d/mp3recomp/tmp/$W; D=user/sdmc/switch/prime3; L=user/log/eden_log.txt
rm -f $D/prime3.nro $D/log.txt $L; cp ../nxout/prime3.nro $D/
./eden-cli.exe $D/prime3.nro > run.txt 2>&1 & P=$!
size=0; quiet=0; why="time limit"
for ((t=0; t<${1:-40}; t++)); do
  sleep 1
  kill -0 $P 2>/dev/null || { why="emulator exited"; break; }
  [[ " $SHOTS " == *" $t "* ]] && python /d/mp3recomp/switch/shot.py D:/mp3recomp/tmp/${W}_$t.png $(cat /proc/$P/winpid) 2>&1 | tail -1
  grep -q "ExceptionRaised\|Unmapped Read\|Unmapped Write\|Break reason" $L 2>/dev/null && { why="bad access"; sleep 1; break; }
  n=$(stat -c %s $D/log.txt 2>/dev/null || echo 0)
  if [ "$n" = "$size" ]; then quiet=$((quiet+1)); else quiet=0; size=$n; fi
  [ $quiet -ge 15 ] && { why="log quiet"; break; }
done
kill $P 2>/dev/null; wait $P 2>/dev/null
echo "stopped after ${t}s: $why"; wc $D/log.txt; tail -${2:-25} $D/log.txt
grep -A8 "ExceptionRaised\|Unmapped Read\|Unmapped Write\|Break reason" $L | cut -c1-200 | head -30
