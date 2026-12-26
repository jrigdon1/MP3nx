# instkind.py <log with [dp] lines> <elf> [report no., from 1]: what the game thread's translated code spends its samples on.
import re,sys,subprocess,collections,bisect
T='C:/devkitPro/devkitA64/bin/aarch64-none-elf-'
t=open(sys.argv[1],errors='replace').read(); R=re.findall(r'\[dp\] begin.*?\n(.*?)\[dp\] end',t,re.S)
if len(sys.argv)>3: R=[R[int(sys.argv[3])-1]]
S=sorted((int(l[:16],16),l[19:].strip()) for l in subprocess.run([T+'nm.exe','-n',sys.argv[2]],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW] [^$]',l))
A=[a for a,_ in S]
P=collections.Counter()
for r in R:
    for l in r.split('\n'):
        m=re.match(r'\[dp\] 3 (.*)',l)
        if m:
            for q in m[1].split(): p,_,n=(int(x,16) for x in q.split(':')); P[p*4]+=n
F=collections.defaultdict(list)
for p in P:
    i=bisect.bisect_right(A,p)-1
    if i>=0 and 'func_' in S[i][1]: F[i].append(p)
want=sorted(F,key=lambda i:-sum(P[p] for p in F[i])); tot=sum(P[p] for i in F for p in F[i])
lo=min(A[i] for i in F); hi=max(A[i+1] for i in F)
K=collections.Counter(); E=collections.Counter(); seen=0
D={}
proc=subprocess.Popen([T+'objdump.exe','-d','--no-show-raw-insn','--start-address=%d'%lo,'--stop-address=%d'%hi,sys.argv[2]],stdout=subprocess.PIPE,text=True,errors='replace')
need=set(p for i in F for p in F[i]); cur=[]; ctx=None; fn=None
def flush():
    global seen
    if not cur or fn is None: return
    n=len(cur)
    # the context register: x0 at entry, or where it is moved to
    c='x0'
    for a,o,x in cur[:40]:
        m=re.match(r'(x\d+), x0$',x)
        if o=='mov' and m: c=m[1]; break
    first=next((k for k,(a,o,x) in enumerate(cur) if o in('cbz','cbnz','tbz','tbnz','bl','blr') or o.startswith('b.')),n)
    for k,(a,o,x) in enumerate(cur):
        if a not in need: continue
        v=P[a]; seen+=v
        mem=re.search(r'\[(\w+)',x); ld=o.startswith('ld'); st=o.startswith('st')
        if ld or st:
            b=mem[1] if mem else '?'
            kind='host stack' if b=='sp' else ('register table' if b in(c,'x0') else 'game memory')
            kind+=' load' if ld else ' store'
        elif o.startswith('rev'): kind='byte swap'
        elif o in('ret','bl','blr','br'): kind='call/return'
        elif o.startswith(('b','cb','tb')) and not o.startswith(('bf','bic')): kind='branch'
        elif re.match(r'(f[a-z]|scvtf|ucvtf)',o) or re.search(r'\bv\d+\.|\b[sdq]\d+\b',x): kind='float'
        else: kind='integer'
        K[kind]+=v
        if k<first: E['before the first branch or call']+=v
    
for l in proc.stdout:
    m=re.match(r'[0-9a-f]+ <(.*)>:',l)
    if m: flush(); cur=[]; fn=m[1] if 'func_' in m[1] else None; continue
    if fn is None: continue
    m=re.match(r'\s*([0-9a-f]+):\s+(\S+)\s*(.*)',l)
    if m: cur.append((int(m[1],16),m[2],m[3].split('//')[0].strip()))
flush()
print('samples in translated code',tot,'classified',seen)
for k,v in K.most_common(): print('%5.1f%% %s'%(100*v/seen,k))
for k,v in E.items(): print('%5.1f%% %s'%(100*v/seen,k))
# the loads themselves
top=[(P[a],i,a) for i in F for a in F[i]]
