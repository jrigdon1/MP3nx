#!/bin/sh
# Builds and runs the pinned-RSO test natively (llvm-mingw from D:/mp3recomp/tools). Prints ALL OK.
. /d/mp3recomp/env.sh
W=/d/mp3recomp/wiicompiled; R=$W/runtime; T=$W/projects/prime3/tests; O=/d/mp3recomp/tmp/rso_pin_test; mkdir -p $O
x86_64-w64-mingw32-clang++ -std=c++20 -O1 -w -march=x86-64-v3 -DPRIME3_RSO_PIN_NO_NATIVES \
  -I$R/include -I$W/projects/prime3/native $T/rso_pin_test.cpp $W/projects/prime3/native/prime3_rso_pin.cpp \
  /d/mp3recomp/moduledemo/stubs.cpp $R/src/memory.cpp $R/src/guest_flat_memory.cpp -static -ldbghelp -o $O/rso_pin_test.exe && $O/rso_pin_test.exe
