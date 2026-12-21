# where.py: names the +offsets of the [CRASH] lines in a log (default: the Eden copy's) from tmp/nxout/prime3.elf
import re,sys,bisect,subprocess
R='D:/mp3recomp/tmp/'
log=open(sys.argv[1] if len(sys.argv)>1 else R+'eden/user/sdmc/switch/prime3/log.txt',errors='replace').read()
S=[(int(l[:16],16),l[19:].strip()) for l in subprocess.run(['C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe','-nC',R+'nxout/prime3.elf'],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW]',l)]
A=[a for a,_ in S];last=None;k=0
for l in log.split('\n'):
    if '[CRASH]' not in l: continue
    for o in re.findall(r'\+(?:0x)?([0-9a-f]+)',l)[:60]:
        o=int(o,16);i=bisect.bisect_right(A,o)-1
        if i>=0: print('%8x %s +%x'%(o,S[i][1][:150],o-A[i]))
