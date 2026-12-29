#!/bin/sh
# translate.sh GAME: data sections, game code and build shards of one Trilogy program (tmp/gen_GAME, tmp/shards_GAME)
. /d/mp3recomp/env.sh; export TMP='D:\mptrilogy\tmp' TEMP='D:\mptrilogy\tmp'; g=$1
T='D:/mp3recomp/kit/Prime3NX/tools/translator/Translator.Cli.dll'; cd /d/mptrilogy/wiicompiled; Y=projects/$g/recomp.yml; G=D:/mptrilogy/tmp/gen_$g
dotnet $T generate-data-init --project $Y > ../tmp/tr_data_$g.log 2>&1 || { echo "$g data FAILED"; tail -5 ../tmp/tr_data_$g.log; exit 1; }
dotnet $T translate-recursive $([ $g = prime3 ] && echo 0x80006320 || echo 0x800060A4) --project $Y --output-metadata $G/base_translation_output.json > ../tmp/tr_$g.log 2>&1 || { echo "$g code FAILED"; tail -12 ../tmp/tr_$g.log; exit 1; }
rm -rf ../tmp/shards_$g; dotnet $T emit-build-shards --project $Y --base-metadata $G/base_translation_output.json --base-functions-dir $G/functions --native-source-dir projects/$g/native --out D:/mptrilogy/tmp/shards_$g > ../tmp/tr_shards_$g.log 2>&1 || { echo "$g shards FAILED"; tail -12 ../tmp/tr_shards_$g.log; exit 1; }
echo "$g ok"; tail -4 ../tmp/tr_$g.log | cut -c1-400; tail -2 ../tmp/tr_shards_$g.log
