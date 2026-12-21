# callers.sh: names the callers of the last [ABORT] or [CRASH] in the emulator's log (or in the log given).
cd /d/mp3recomp; L=${1:-tmp/eden/user/sdmc/switch/prime3/log.txt}; E=${2:-tmp/nxout/prime3.elf}
B=$(C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm $E | awk '$3=="_start"{print $1}')
for o in $(grep -a "^\[ABORT\]\|callers\|\[CRASH\] pc" $L | grep -o "+0x[0-9a-f]*" | tr -d +); do printf '0x%x\n' $((0x$B + o - 4)); done | xargs -r C:/devkitPro/devkitA64/bin/aarch64-none-elf-addr2line -Cfpe $E | cut -c1-230
