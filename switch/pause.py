# pause.py <log> <elf> [min ms]: the [pause] parts of a Switch log by function name.
import sys,re,bisect,subprocess,collections
S=[(int(l[:16],16),l[19:].strip()) for l in subprocess.run(['C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe','-nC',sys.argv[2]],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW] [^$]',l)]
A=[a for a,_ in S];lim=float(sys.argv[3]) if len(sys.argv)>3 else 0
def name(o):
    i=bisect.bisect_right(A,o)-1
    return S[i][1].split('(')[0][-70:] if o and i>=0 else '(system)'
P=[];T=None
for l in open(sys.argv[1],errors='replace'):
    m=re.search(r'\[pause\] at ([\d.]+) s: (\d+) ms, frame (\d+), (\d+) looks',l)
    if m: T=collections.defaultdict(list);P.append((m.groups(),T));continue
    m=re.match(r'\[pause\] ([\w-]+)\|(\d+)((?: [0-9a-f]+)*)',l)
    if m and T is not None:T[m[1]].append((int(m[2]),[name(int(x,16)*4) for x in m[3].split()]))
for (at,ms,fr,looks),T in P:
    if float(ms)<lim: continue
    print('\n#### at %s s: %s ms, frame %s'%(at,ms,fr))
    for t,s in T.items():
        n=sum(c for c,_ in s);h=collections.Counter();i=collections.Counter()
        for c,x in s:
            if not x: continue
            h[x[0]]+=c
            for k in set(x[1:]): i[k]+=c
        print(' --',t,n,'looks');print('    at:',', '.join('%s %d%%'%(k,100*v/n) for k,v in h.most_common(7)))
        print('    in:',', '.join('%s %d%%'%(k,100*v/n) for k,v in i.most_common(16)))
