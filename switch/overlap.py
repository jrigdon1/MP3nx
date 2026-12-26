# overlap.py <overlap.txt> <exe>: what drawing (A) and everything else until the next drawing (B) share, by function pairs and by memory area.
import sys,re,subprocess,bisect,collections
A=[];N=[]
for l in subprocess.run(['D:/mp3recomp/tools/llvm-mingw/bin/llvm-nm.exe','-C','-n',sys.argv[2]],capture_output=True,text=True,errors='replace').stdout.splitlines():
    p=l.split(' ',2)
    if len(p)==3 and p[1] in 'tTwW' and p[0]: A.append(int(p[0],16)-0x140000000);N.append(p[2])
def nm(o): return N[bisect.bisect_right(A,o)-1].split('(')[0].replace('_sysv','').replace('func_','')[:34]
L=open(sys.argv[1]).read().split('\n'); print('\n'.join(l for l in L if l[:1]=='#')); P=int(re.search(r'pictures (\d+)',L[0])[1])
rows=[]
for l in L:
    if not l or l[0]=='#': continue
    k,ph,a,b,w,pi,lo,hi,ex=l.split(); rows.append((k,int(ph),nm(int(a,16)),nm(int(b,16)),int(w),int(pi),int(lo,16),int(hi,16),int(ex,16)))
def area(x): return 'fixed data' if 0x80000000<=x<0x8069C3C0 else 'MEM1 heap' if x<0x90000000 else 'MEM2 heap'
for k,t in (('R','drawing reads, the rest CHANGES'),('W','drawing changes, the rest READS'),('X','both write, nothing read across')):
    R=[r for r in rows if r[0]==k]; T=sum(r[4] for r in R)
    print('\n== %s: %.0f words per picture, %d instruction pairs'%(t,T/P,len(R)))
    if not R: continue
    for nme,f in (('part of the rest',lambda r:{2:'game step',3:'around it'}.get(r[1],r[1])),('memory',lambda r:area(r[8]))):
        c=collections.Counter()
        for r in R: c[f(r)]+=r[4]
        print('  by %s:'%nme,', '.join('%s %.0f'%(x,n/P) for x,n in c.most_common()))
    A1=collections.defaultdict(set);B1=collections.defaultdict(set)
    for r in R: A1[r[2]].add(r[3]);B1[r[3]].add(r[2])
    print('  functions involved: drawing %d, the rest %d, pairs %d'%(len(A1),len(B1),len({(r[2],r[3]) for r in R})))
    c=collections.defaultdict(lambda:[0,0,2**32,0])
    for r in R: x=c[(r[2],r[3])]; x[0]+=r[4];x[1]=max(x[1],r[5]);x[2]=min(x[2],r[6]);x[3]=max(x[3],r[7])
    for (a,b),x in sorted(c.items(),key=lambda i:-i[1][0])[:int(sys.argv[3]) if len(sys.argv)>3 else 28]: print('   %7.1f/pic in %3d%% of pics  A %-34s B %-34s %x..%x'%(x[0]/P,100*x[1]/P,a,b,x[2],x[3]))
