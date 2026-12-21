#!/bin/sh
# Compile (no link) all generated Prime 3 C++ into tmp/p3obj; errors to tmp/p3_compile_errors.txt
. /d/mp3recomp/env.sh
R=/d/mp3recomp/wiicompiled/runtime; G=/d/mp3recomp/tmp/p3gen; O=/d/mp3recomp/tmp/p3obj
cd $G
cc1() { f=$1; x86_64-w64-mingw32-clang++ -std=c++20 -O1 -w -march=x86-64-v3 -fno-fast-math -ffp-contract=off -DRECOMP_GAME_PRIME3 -I$R/include -I$G -c "$f" -o "$O/$(basename "$f" | sed 's/\.[^.]*$/.o/')" 2>>"$O/err_$(basename $f).txt" || echo "$f" >> $O/failed.list; }
export -f cc1 2>/dev/null; export R G O
rm -f $O/failed.list $O/err_*
start=$(date +%s)
{ ls functions/*.cpp; echo data_sections_init.cpp; echo data_sections_init_blobs.S; echo guest_symbol_table.cpp; } | xargs -P 30 -I{} sh -c 'f={}; x86_64-w64-mingw32-clang++ -std=c++20 -O1 -w -march=x86-64-v3 -fno-fast-math -ffp-contract=off -DRECOMP_GAME_PRIME3 -I$R/include -I$G -c "$f" -o "$O/$(basename "$f").o" 2>"$O/err_$(basename "$f").txt" || echo "$f" >> $O/failed.list'
echo "seconds: $(( $(date +%s) - start ))"
find $O -name 'err_*' -size 0 -delete
cat $O/err_* > /d/mp3recomp/tmp/p3_compile_errors.txt 2>/dev/null
echo "failed: $(cat $O/failed.list 2>/dev/null | wc -l)  objects: $(ls $O/*.o | wc -l)  object bytes: $(du -cb $O/*.o | tail -1)"
