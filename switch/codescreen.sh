# codescreen.sh <from> <to> <folder> [env...]: fresh game on a PC copy, one picture a second into tmp/cs_<folder>
cd /d/mp3recomp/tmp/$3; rm -f UserData/NAND/title/00010004/524d3345/data/save.bin
env PRIME_LOOK_TRACE=1 PRIME_AUTOPILOT="0,-0.28;0.6,-0.28;-0.5,-0.28" "${@:4}" ./WiiCompiled.exe > ../cs_$3.out 2>&1 & J=$!
sleep 1; /d/mp3recomp/tmp/flashes.exe $(cat /proc/$J/winpid) D:/mp3recomp/tmp/cs_$3 $(($1-1)) $(($2-1)); kill $J
