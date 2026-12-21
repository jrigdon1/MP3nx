# ppccallers.py ADDR ...: which functions of main.dol branch to ADDR (bl/b), by scanning its code
import sys,struct,os,bisect
from ppcdis import rd,S
fs=sorted(int(f[5:13],16) for f in os.listdir('D:/mp3recomp/tmp/p3gen/functions') if f[:7]=='func_80' and len(f)==17)
code=rd(0x80006EA0,0x56f000); W=struct.unpack('>%dI'%(len(code)//4),code)
T={int(a,16) for a in sys.argv[1:]}
for i,w in enumerate(W):
    if w>>26==18:
        o=w&0x3fffffc; o-=(o&0x2000000)<<1; pc=0x80006EA0+i*4
        if (pc+o)&0xffffffff in T:
            f=fs[bisect.bisect_right(fs,pc)-1]; print('%08X <- %08X in %08X %s'%((pc+o)&0xffffffff,pc,f,S.get(f,'')))
