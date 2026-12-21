# warm_split.sh [copies] [skip]: compiles the recorded shaders in several emulator copies at once, each with its own part
# of the list (without the first [skip], done already). Results: tmp/edenw_N/.../Cache/deko/dksh_local.bin, joined by seed_cache.py.
cd /d/mp3recomp/tmp; N=${1:-6}; SKIP=${2:-0}; S=user/sdmc/switch/prime3; PIDS=""
for ((i=0; i<N; i++)); do
  W=edenw_$i; mkdir -p $W/$S
  [ -f $W/eden-cli.exe ] || {
    (cd eden; tar cf - --exclude=$S/disc --exclude=$S/Cache --exclude=user/log --exclude=run.txt .) | tar xf - -C $W
    cp -al eden/$S/disc $W/$S/disc; }
  mkdir -p $W/user/log $W/$S/Cache/deko; rm -f $W/$S/Cache/deko/dksh_local.bin $W/$S/log.txt; cp nxout/prime3.nro $W/$S/
  python ../switch/warm_part.py $i $N $SKIP
done
for ((i=0; i<N; i++)); do (cd edenw_$i; exec ./eden-cli.exe $S/prime3.nro > run.txt 2>&1) & PIDS="$PIDS $!"; done
last=x; same=0
for ((t=0; t<${3:-170}; t+=3)); do
  sleep 3; now=$(stat -c %s edenw_*/$S/Cache/deko/dksh_local.bin 2>/dev/null | tr '\n' ' ')
  if [ "$now" = "$last" ]; then same=$((same+1)); else same=0; last=$now; fi
  [ $t -gt 30 ] && [ $same -ge 4 ] && break
done
for p in $PIDS; do kill $p 2>/dev/null; done; wait 2>/dev/null
echo "stopped after ${t}s; sizes $last"; for ((i=0; i<N; i++)); do grep "shader misses" edenw_$i/$S/log.txt | tail -1; done
