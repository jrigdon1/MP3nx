#!/bin/bash
# Rebuilds switch/stage = WiiCompiled 1912292c + KartPadNX's patches (LF everywhere, no git: git add takes 0.5 s a file
# here). switch/stage-kartpad is the same tree left untouched, to diff our own changes against. Both must be new.
set -u
R=D:/mp3recomp; S=$R/switch/stage; P=$R/tmp/nxpatches
[ -e $S -o -e $S-kartpad ] && { echo "$S exists"; exit 1; }
rm -rf $P; mkdir -p $S; cp -r $R/KartPadNX/switch/patches $P
git -C $R/wiicompiled -c core.autocrlf=false archive 1912292c aurora-main projects runtime translator LICENSE > $R/tmp/pin.tar
tar x -C $(cygpath $S) -f $(cygpath $R/tmp/pin.tar)
python $R/switch/lf.py $P; python $R/switch/lf.py $S
python $R/switch/apply_series.py
python $R/switch/merge_hunks.py > $R/tmp/merge.log; tail -1 $R/tmp/merge.log
python $R/switch/merge_hand.py
python $R/KartPadNX/builder/inject-dvd-directory-index.py $S/runtime
cp -r $S $S-kartpad
