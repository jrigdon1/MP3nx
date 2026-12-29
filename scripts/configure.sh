#!/bin/sh
# configure.sh GAME: CMake configure of the PC build in tmp/build_GAME, libraries from its _deps (nothing downloaded)
. /d/mp3recomp/env.sh; export TMP='D:\mptrilogy\tmp' TEMP='D:\mptrilogy\tmp'; g=$1; B=D:/mptrilogy/tmp/build_$g; T=D:/mp3recomp/tools/llvm-mingw/bin
mkdir -p /d/mptrilogy/tmp/inc_$g/generated; cp -u /d/mptrilogy/tmp/gen_$g/RuntimeConfig.h /d/mptrilogy/tmp/inc_$g/generated/
CM="/c/Program Files/CMake/bin/cmake.exe"
"$CM" -S D:/mptrilogy/wiicompiled/runtime -B $B -G Ninja -DCMAKE_MAKE_PROGRAM=D:/mp3recomp/tools/ninja/ninja.exe -DCMAKE_BUILD_TYPE=Release \
 -DCMAKE_C_COMPILER=$T/x86_64-w64-mingw32-clang.exe -DCMAKE_CXX_COMPILER=$T/x86_64-w64-mingw32-clang++.exe $(cat /d/mptrilogy/tmp/cmake_flags.txt) \
 -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DRECOMP_GAME=$g -DMKW_TRANSLATED_SHARD_MANIFEST=D:/mptrilogy/tmp/shards_$g/shards.cmake \
 -DMKW_BUILD_PLATFORM_TESTS=OFF -DMKW_X86_CPU_PROFILE=v3 -DMKW_TRANSLATED_PGO=OFF "-DMKW_CPPWINRT_INCLUDE_DIR=C:/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0/cppwinrt"
