# self.py <log> <elf> <report> [n]: own time of the game thread by function; runtime functions with their callers.
import re,sys,subprocess,bisect,collections
S=sorted((int(l[:16],16),l[19:].strip()) for l in subprocess.run(['C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe','-nC',sys.argv[2]],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW] [^$]',l));A=[a for a,_ in S]
nm=lambda x:S[bisect.bisect_right(A,x)-1][1][:70] if x and x>=A[0] else '(system)'
r=re.findall(r'\[dp\] begin.*?\n(.*?)\[dp\] end',open(sys.argv[1],errors='replace').read(),re.S)[int(sys.argv[3])-1]
F=collections.Counter();C=collections.defaultdict(collections.Counter)
for l in r.split('\n'):
    m=re.match(r'\[dp\] 3 (.*)',l)
    if m:
        for q in m[1].split(): p,c,n=(int(x,16) for x in q.split(':'));f=nm(p*4);F[f]+=n;C[f][nm(c*4)]+=n
w=sum(n for f,n in F.items() if f.startswith(('svcWait','svcSleep','svcArb')));b=sum(F.values())-w
g=lambda f:'func_' in f
print('looks',sum(F.values()),'waiting',w,'| translated %.1f%%'%(100*sum(n for f,n in F.items() if g(f))/b))
k=int(sys.argv[4]) if len(sys.argv)>4 else 30
print('-- translated');print(', '.join('%s %.1f'%(f.replace('func_',''),100*n/b) for f,n in [x for x in F.most_common() if g(x[0])][:k]))
print('-- not translated')
for f,n in [x for x in F.most_common() if not g(x[0])][:k]: print('  %5.2f %s <- %s'%(100*n/b,f,', '.join('%s %d%%'%(c[:32],100*v/n) for c,v in C[f].most_common(3))))
