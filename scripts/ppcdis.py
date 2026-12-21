# dis.py ADDR[-END] ...: PowerPC disassembly of game/main.dol, calls named from tmp/p3sel_abs.txt
import sys,struct
from capstone import *
d=open('D:/mp3recomp/game/main.dol','rb').read()
sec=[struct.unpack('>I',d[o+i*4:o+i*4+4])[0] for o in(0,0x48,0x90) for i in range(18)]
def rd(a,n):
    for i in range(18):
        if sec[18+i]<=a<sec[18+i]+sec[36+i]: o=sec[i]+a-sec[18+i]; return d[o:o+n]
S={}
for l in open('D:/mp3recomp/tmp/p3sel_abs.txt'):
    p=l.split()
    try:S[int(p[0],16)]=p[1]
    except:pass
md=Cs(CS_ARCH_PPC,CS_MODE_32|CS_MODE_BIG_ENDIAN);md.skipdata=True
R2,R13=0x806869C0,0x806801C0
if __name__=='__main__':
  for a in sys.argv[1:]:
    b,_,e=a.partition('-');b=int(b,16);e=int(e,16) if e else b+64
    print('---',a)
    for i in range(b,e,4):
        w=rd(i,4);t=next(md.disasm(w,i));x=t.op_str;c=''
        v=struct.unpack('>I',w)[0]
        if t.mnemonic in('bl','b'):
            try:c=S.get(int(x.split(',')[-1].strip(),16),'')
            except:pass
        op=v>>26;ra=v>>16&31;im=v&0xffff;im-=(im&0x8000)<<1
        if op>=32 and ra in(2,13):
            q=(R2 if ra==2 else R13)+im;c='%08x'%q
            if op in(48,50) and rd(q,8): c+=' = %g'%(struct.unpack('>f',rd(q,4))[0] if op==48 else struct.unpack('>d',rd(q,8))[0])
        print('%08x %08x %-8s %-28s %s'%(i,v,t.mnemonic,x,c))
