# drawprof.py <log> <elf> [functions]: the [dp] lines (perf.cfg draw_prof 1) by function, per drawing thread.
import sys,re,bisect,subprocess,collections
S=[(int(l[:16],16),l[19:].strip()) for l in subprocess.run(['C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe','-nC',sys.argv[2]],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW] [^$]',l)]
A=[a for a,_ in S];top=int(sys.argv[3]) if len(sys.argv)>3 else 45
def name(o):
    i=bisect.bisect_right(A,o)-1
    return S[i][1][:100] if o and i>=0 else '(system)'
C=[collections.Counter() for _ in range(4)];F=[collections.defaultdict(collections.Counter) for _ in range(4)]
for l in open(sys.argv[1],errors='replace'):
    m=re.match(r'\[dp\] ([0-3]) (.*)',l)
    if not m: continue
    k=int(m[1])
    for t in m[2].split():
        p,r,n=(int(x,16) for x in t.split(':'));f=name(p*4);C[k][f]+=n;F[k][f][name(r*4)]+=n
idle=('svcWait','svcSleep','svcArbitrate')
for k,t in enumerate(('gx-worker','fifo','render','game')):
    n=sum(C[k].values())
    if not n: continue
    w=sum(v for f,v in C[k].items() if f.startswith(idle));b=n-w
    print('\n== %s: %d looks, waiting %.0f%%, working %.0f%%'%(t,n,100*w/n,100*b/n))
    for f,v in C[k].most_common(top):
        if f.startswith(idle): continue
        print('%5.1f%%  %s'%(100*v/max(b,1),f),' <-',', '.join('%s %d%%'%(a[:45],100*c/v) for a,c in F[k][f].most_common(2)))
D=[l[5:].split() for l in open(sys.argv[1],errors='replace') if l.startswith('[dc] ')]
if D:
    inc=collections.Counter()
    for d in D: inc.update({name(int(x,16)*4) for x in d})
    print('\n== game: share of %d call chains that contain'%len(D))
    for f,v in inc.most_common(top*2): print('%5.1f%%  %s'%(100*v/len(D),f))
