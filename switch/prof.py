# prof.py log.txt [elf] [level|other|fast]: where the game thread's time goes, from the [prof] part of a log of the speed test.
import sys,re,bisect,subprocess,collections
log=open(sys.argv[1],errors='replace').read().split('\n')
elf=sys.argv[2] if len(sys.argv)>2 else 'D:/mp3recomp/tmp/nxout/prime3.elf'
phase='p0' if 'other' in sys.argv[3:] else 'p2' if 'fast' in sys.argv[3:] else 'p1'
b=[i for i,l in enumerate(log) if l.startswith('[prof] begin')];e=[i for i,l in enumerate(log) if l.startswith('[prof] end')]
pairs=[(x,y) for x in b for y in e if y>x and not any(x<z<y for z in b)]
if not pairs: sys.exit('no finished result in this log')
part=log[pairs[-1][0]:pairs[-1][1]]
for l in part: 
    if l.startswith('[prof] '): print(l)
C='C:/devkitPro/devkitA64/bin/aarch64-none-elf-'
S=[(int(l[:16],16),l[19:].strip()) for l in subprocess.run([C+'nm.exe','-nC',elf],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW] [^$]',l)]
A=[a for a,_ in S]
def sym(o):
    i=bisect.bisect_right(A,o)-1
    return S[i][1] if i>=0 and o<0x4800000 else 'system call / outside'
f=collections.Counter();at=collections.Counter();by=collections.defaultdict(collections.Counter);tot=0
for l in part:
    if l.startswith('['+phase+'] '):
        for t in l[5:].split():
            m=re.fullmatch('([0-9a-f]+):([0-9a-f]+):([0-9a-f]+)',t)
            if not m: continue
            p,r,n=(int(x,16) for x in m.groups());p*=4;r*=4
            s=sym(p);f[s]+=n;at[p]+=n;by[s][sym(r)]+=n;tot+=n
print('samples kept',tot,'| functions',len(f))
acc=0
for s,n in f.most_common(60):
    acc+=n
    print('%5.1f%% %5.1f%%  %s'%(100*n/tot,100*acc/tot,s[:110]),' <-',', '.join('%s %d%%'%(k[:40],100*v/n) for k,v in by[s].most_common(3)) if not s.startswith('func_') else '')
print('\nhottest instructions')
for p,n in at.most_common(25): print('%5.2f%%  +%x  %s'%(100*n/tot,p,sym(p)[:90]))
inc=collections.Counter();N=0
for l in part:
    if l.startswith('[pc] '):
        N+=1;inc.update({sym(int(x,16)*4) for x in l[5:].split()})
if N:
    print('\nshare of',N,'stacks that contain (rough)')
    for s,n in inc.most_common(40): print('%5.1f%%  %s'%(100*n/N,s[:110]))
