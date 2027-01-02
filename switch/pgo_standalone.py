# tmp/pgo/mp3_fight.profdata (the Trilogy's Prime 3) -> tmp/pgo/prime3_fight.profdata: the same counts under the standalone's
# function addresses. Functions are matched by their instructions without addresses and distances; clang drops counts that do not fit.
import struct,re,difflib,subprocess,os
T='D:/mptrilogy/';P='D:/mp3recomp/tools/llvm-mingw/bin/llvm-profdata.exe'
class D:
    def __init__(s,p): s.d=open(p,'rb').read(); s.h=[tuple(struct.unpack_from('>I',s.d,b+4*i)[0] for b in(0,0x48,0x90)) for i in range(7)]
    def words(s,a,e):
        for o,v,n in s.h:
            if n and v<=a<v+n: e=min(e,v+n); return struct.unpack_from('>%dI'%((e-a)//4),s.d,o+a-v)
        return ()
def norm(w):
    o=w>>26
    if o==18: return o<<26|w&3
    return w&0xffff0000 if o in(14,15,16,24,*range(32,56)) else w
def load(dol,m):
    d=D(dol);a=sorted({int(l.split()[0],16) for l in open(m) if re.match('8[0-9A-Fa-f]{7}',l)});a=[x for x in a if x<0x80680000]
    return [(x,hash(tuple(map(norm,d.words(x,y)))),y-x) for x,y in zip(a,a[1:]+[a[-1]+4])]
A=load(T+'game/mp3/main.dol',T+'game/mp3/MAP.txt');B=load('D:/mp3recomp/game/main.dol','D:/mp3recomp/game/MAP.txt')
M={}
for i,j,n in difflib.SequenceMatcher(None,[x[1] for x in A],[x[1] for x in B],autojunk=False).get_matching_blocks():
    for k in range(n): M['%08X'%A[i+k][0]]='%08X'%B[j+k][0]
print(len(A),len(B),'matched',len(M))
W=T+'tmp/pgo_prime3/';os.makedirs(W,exist_ok=True)
subprocess.run([P,'merge','--text',T+'tmp/pgo/mp3_fight.profdata','-o',W+'mp3.proftext'],check=True)
out=[];k=u=0
for r in open(W+'mp3.proftext').read().split('\n\n'):
    m=re.search(r'^.*func_([0-9A-F]{8})',r,re.M)
    if m:
        if m[1] not in M: u+=1; continue
        r=re.sub(r'func_([0-9A-F]{8})',lambda x:'func_'+M.get(x[1],x[1]),r); k+=1
    out.append(r)
print('renamed',k,'dropped',u,'other',len(out)-k)
open(W+'own.proftext','w',newline='\n').write('\n\n'.join(out))
subprocess.run([P,'merge','--weighted-input=3,'+W+'own.proftext','--weighted-input=1,'+T+'tmp/pgo/prime3.profdata','-o',T+'tmp/pgo/prime3_fight.profdata'],check=True)
