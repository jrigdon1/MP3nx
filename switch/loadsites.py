# loadsites.py <log> <elf> <report>: how concentrated the samples on game-memory loads are, and the code around the top ones.
import re,sys,subprocess,collections,bisect
T='C:/devkitPro/devkitA64/bin/aarch64-none-elf-'
t=open(sys.argv[1],errors='replace').read(); r=re.findall(r'\[dp\] begin.*?\n(.*?)\[dp\] end',t,re.S)[int(sys.argv[3])-1]
S=sorted((int(l[:16],16),l[19:].strip()) for l in subprocess.run([T+'nm.exe','-n',sys.argv[2]],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW] [^$]',l)); A=[a for a,_ in S]
P=collections.Counter()
for l in r.split('\n'):
    m=re.match(r'\[dp\] 3 (.*)',l)
    if m:
        for q in m[1].split(): p,_,n=(int(x,16) for x in q.split(':')); P[p*4]+=n
F=collections.Counter()
f=lambda p:S[bisect.bisect_right(A,p)-1]
P={p:n for p,n in P.items() if 'func_' in f(p)[1]}; tot=sum(P.values())
lo=min(P)&~0xfff; hi=max(P)+4096
D=[];ix={}
for l in subprocess.Popen([T+'objdump.exe','-d','--no-show-raw-insn','--start-address=%d'%lo,'--stop-address=%d'%hi,sys.argv[2]],stdout=subprocess.PIPE,text=True,errors='replace').stdout:
    m=re.match(r'\s*([0-9a-f]+):\s+(\S+)\s*(.*)',l)
    if m: ix[int(m[1],16)]=len(D); D.append((int(m[1],16),m[2],m[3].split('//')[0].strip()))
L=[(n,p) for p,n in P.items() if p in ix and D[ix[p]][1].startswith('ld') and '[sp' not in D[ix[p]][2] and '[x19' not in D[ix[p]][2] and '[x0' not in D[ix[p]][2]]
L.sort(reverse=True); s=0; tl=sum(n for n,_ in L)
print('translated samples',tot,'game loads',tl,'sites',len(L))
for i,(n,p) in enumerate(L):
    s+=n
    if i+1 in (10,30,100,300,1000): print('top',i+1,'sites: %.1f%% of translated time'%(100*s/tot))
for n,p in L[:14]:
    a,nm=f(p); print('--- %.2f%% %s+%x'%(100*n/tot,nm[:40],p-a))
    for k in range(ix[p]-7,ix[p]+3): x=D[k]; print('   ','>' if x[0]==p else ' ',P.get(x[0],0),x[1],x[2][:60])
