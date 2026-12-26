# chains.py <log> <elf>: per recorder report, the share of the game thread's call chains under each function (inclusive).
import re,sys,subprocess,bisect,collections
S=sorted((int(l[:16],16),l[19:].strip()) for l in subprocess.run(['C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe','-nC',sys.argv[2]],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW] [^$]',l));A=[a for a,_ in S]
nm=lambda x:(lambda i:S[i][1][:60] if i>=0 else '?')(bisect.bisect_right(A,x)-1)
t=open(sys.argv[1],errors='replace').read()
G=[];cur=[];
for l in t.split('\n'):
    if l.startswith('[dp] begin'): cur=[];G.append(cur)
    elif l.startswith('[dc] ') and G: G[-1].append([nm(int(x,16)*4) for x in l[5:].split()])
for k,g in enumerate(G):
    if not g: continue
    wait=[d for d in g if d and d[0].startswith(('svcWait','svcSleep','svcArb'))]; b=[d for d in g if d and not d[0].startswith(('svcWait','svcSleep','svcArb'))]
    print('\n== report',k+1,'chains',len(g),'working',len(b),'average depth %.1f max %d'%(sum(map(len,b))/max(len(b),1),max(map(len,g))))
    if len(b)<300: continue
    a=[d for d in b if any('Audio' in f or 'Ai' in f and 'Tick' in f for f in d)]
    print(' under the sound tick: %.1f%% of working time'%(100*len(a)/len(b)))
    L=collections.Counter(d[0] for d in a); print('  own time inside it:',', '.join('%s %.1f'%(f[:28],100*n/len(b)) for f,n in L.most_common(9)))
    inc=collections.Counter()
    for d in b: inc.update(set(d))
    print('  biggest inclusive:'); print('\n'.join('   %5.1f%% %s'%(100*n/len(b),f) for f,n in inc.most_common(48)))
