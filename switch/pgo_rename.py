# tmp/pgo/pc.proftext (PC names) -> tmp/pgo/switch.proftext: the PC build names the translated bodies func_X_sysv, the
# Switch build func_X; and 64-bit integers mangle as y/x (long long) on Windows, m/l (long) on the Switch.
import re
W='D:/mp3recomp/tmp/pgo/'
n=m=0;out=[]
for r in re.split(r'\n\n',open(W+'pc.proftext').read()):
    l=r.split('\n');i=0
    while i<len(l) and (l[i].startswith('#') or l[i].startswith(':') or not l[i]): i+=1
    if i<len(l):
        a=l[i];b=re.sub(r'(func_[0-9A-F]{8})_sysv',r'\1',a)
        if b!=a: n+=1
        if '_ZN' in b: b=re.sub(r'(?<=[DEI])y(?=Li|E)|(?<=Ej)y$|(?<=Ev)y',lambda _:'m',b)
        l[i]=b
    out.append('\n'.join(l))
open(W+'switch.proftext','w',newline='\n').write('\n\n'.join(out));print(n,'renamed of',len(out))
