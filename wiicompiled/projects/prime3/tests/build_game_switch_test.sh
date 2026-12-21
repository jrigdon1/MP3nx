#!/bin/sh
# Builds the game-switch test twice: as Mario Kart (unchanged behaviour) and as Prime 3. Prints ALL OK twice.
. /d/mp3recomp/env.sh
W=/d/mp3recomp/wiicompiled; R=$W/runtime; T=$W/projects/prime3/tests; O=/d/mp3recomp/tmp/game_switch_test; mkdir -p $O
for mode in mkw prime3; do
  def=""; [ $mode = prime3 ] && def=-DRECOMP_GAME_PRIME3
  x86_64-w64-mingw32-clang++ -std=c++20 -O1 -w -march=x86-64-v3 $def -DMKW_TRANSLATED_GUEST_REGION=0 -I$R/include -I$R/src \
    $T/game_switch_test.cpp $T/game_switch_mkw_side.cpp $R/src/abi_bridge.cpp $R/src/memory.cpp $R/src/guest_flat_memory.cpp \
    $R/src/guest_region.cpp /d/mp3recomp/moduledemo/stubs.cpp -static -ldbghelp -o $O/test_$mode.exe 2>$O/build_$mode.txt \
    && printf '%s: ' $mode && $O/test_$mode.exe || { echo "$mode: build failed"; grep -m5 -E 'error' $O/build_$mode.txt; }
done
