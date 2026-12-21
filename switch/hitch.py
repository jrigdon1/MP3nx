# hitch.py <exe> <samples> [min ms]: every long frame, with the functions its threads were in.
import subprocess,sys,bisect,collections,glob
nm=glob.glob(r'D:\mp3recomp\tools\llvm-mingw*\**\llvm-nm.exe',recursive=True)[0]
out=subprocess.run([nm,'-C','-n',sys.argv[1]],capture_output=True,text=True,errors='replace').stdout
A=[];N=[]
for l in out.splitlines():
    p=l.split(' ',2)
    if len(p)==3 and p[1] in 'tTwW' and p[0]: A.append(int(p[0],16)-0x140000000);N.append(p[2].split('(')[0][:70])
name=lambda o:'(system)' if not o else N[max(0,bisect.bisect(A,o)-1)]
lim=float(sys.argv[3]) if len(sys.argv)>3 else 0
th={};S=None
for l in open(sys.argv[2]):
    p=l.split()
    if p[0]=='T': th[p[1]]=' '.join(p[2:])
    elif p[0]=='B': b=p;S=collections.defaultdict(list)
    elif p[0]=='S': S[p[1]].append((int(p[2]),[int(x,16) for x in p[3:]]))
    elif p[0]=='E' and S is not None and float(p[1])>=lim:
        print('\n#### at %s s: %s ms, frame %s'%(b[1],p[1],p[2]))
        for t,s in S.items():
            cpu=s[-1][0]-s[0][0]
            if cpu<float(p[1])*(float(sys.argv[4]) if len(sys.argv)>4 else 0.1): continue
            print(' -- %s [%s] cpu %d ms, %d samples'%(t,th.get(t),cpu,len(s)))
            h=collections.Counter(name(x[0]) for _,x in s); c=collections.Counter()
            for _,x in s: c.update({name(a) for a in x[1:] if a}-{name(x[0])})
            for k,v in h.most_common(8): print('    self %3d%% %s'%(100*v//len(s),k))
            for k,v in c.most_common(22): print('    in   %3d%% %s'%(100*v//len(s),k))
