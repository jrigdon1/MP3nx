# levers.sh <from> <to> <folder> <save folder in tmp/saves> [env...]: a saved game on a PC copy with the lever trace;
# one picture a second into tmp/lv_<folder>, output tmp/lv_<folder>.out. PRIME_TILT_SCRIPT tilts a pretended console.
cd /d/mp3recomp/tmp/$3; cp ../saves/$4/*.bin UserData/NAND/title/00010004/524d3345/data/
env PRIME_STICK_LOOK=1 PRIME_LEVER_TRACE=1 PRIME_LOOK_TRACE=1 PRIME_PAD_SCRIPT_HAND=1 PRIME_AUTOPILOT="0,-0.28;0.6,-0.28;-0.5,-0.28" "${@:5}" ./WiiCompiled.exe > ../lv_$3.out 2>&1 & J=$!
sleep 1; /d/mp3recomp/tmp/flashes.exe $(cat /proc/$J/winpid) D:/mp3recomp/tmp/lv_$3 $(($1-1)) $(($2-1)); kill $J
