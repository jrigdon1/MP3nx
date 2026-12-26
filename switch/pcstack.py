# pcstack.py <exe> <stacks> [percent] [depth]: the working part of the stacks from pcstack.exe as a tree of game functions.
import subprocess,sys,bisect,collections,glob
nm=glob.glob(r'D:\mp3recomp\tools\llvm-mingw*\**\llvm-nm.exe',recursive=True)[0]
A=[];N=[]
for l in subprocess.run([nm,'-C','-n',sys.argv[1]],capture_output=True,text=True,errors='replace').stdout.splitlines():
    p=l.split(' ',2)
    if len(p)==3 and p[1] in 'tTwW' and p[0]: A.append(int(p[0],16)-0x140000000);N.append(p[2])
cache={}
def name(o):
    if o not in cache: cache[o]=N[bisect.bisect(A,o)-1] if o else '(system)'
    return cache[o]
lim=float(sys.argv[3]) if len(sys.argv)>3 else 3; deep=int(sys.argv[4]) if len(sys.argv)>4 else 14
W=[];idle=0
for l in open(sys.argv[2]):
    if l[0]=='#': print(l.strip()); continue
    c=[name(int(x,16)) for x in l.split()]
    if not c: continue
    if c[0]=='(system)' and any('FrameEnd' in f or 'sleep' in f.lower() for f in c): idle+=1; continue
    g=[]
    for f in reversed(c):
        f=f.split('(')[0].replace('_sysv','').replace('void ','')[:44]
        if any(k in f for k in('InvokeDirectCpu','InvokeFpr','AbiRaw','AbiTramp','TryInvoke')): continue
        if not g or g[-1]!=f: g.append(f)
    W.append(g)
print(len(W),'working,',idle,'waiting'); T=len(W)
def tree(D,ind,d):
    c=collections.defaultdict(list)
    for g in D:
        if g: c[g[0]].append(g[1:])
    for f,v in sorted(c.items(),key=lambda x:-len(x[1])):
        if len(v)*100>=lim*T:
            print('%5.1f%% %s%s'%(100*len(v)/T,' '*ind,f))
            if d: tree(v,ind+1,d-1)
tree(W,0,deep)
