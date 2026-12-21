# pcsample.py <exe> <samples>: the functions each sampled thread spent its time in.
import subprocess,sys,bisect,collections
nm=r'D:\mp3recomp\tools\llvm-mingw\bin\llvm-nm.exe'
import glob,os
if not os.path.exists(nm): nm=glob.glob(r'D:\mp3recomp\tools\llvm-mingw*\**\llvm-nm.exe',recursive=True)[0]
out=subprocess.run([nm,'-C','-n',sys.argv[1]],capture_output=True,text=True,errors='replace').stdout
A=[];N=[]
for l in out.splitlines():
    p=l.split(' ',2)
    if len(p)==3 and p[1] in 'tTwW' and p[0]: A.append(int(p[0],16)-0x140000000);N.append(p[2])
th={};h=collections.defaultdict(collections.Counter)
for l in open(sys.argv[2]):
    p=l.split(None,3)
    if p[0]=='T': th[p[1]]=l.strip()
    else:
        o=int(p[2],16); h[p[1]]['(system)' if not o else N[bisect.bisect(A,o)-1][:110]]+=1
for t,c in h.items():
    n=sum(c.values());print('\n',th[t],n,'samples')
    for k,v in c.most_common(28): print('%5.1f%% %s'%(100*v/n,k))
