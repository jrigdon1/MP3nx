# strglang.py: which languages the disc's string tables (STRG) hold, and how much of each is really translated.
import sys;sys.path.insert(0,'D:/mp3recomp/tmp/pix')
from mp3pak import unpack
import struct,glob,os,collections
strs=[]
for p in sorted(glob.glob('D:/mp3recomp/tmp/disc/files/*.pak')):
    b=os.path.basename(p)
    with open(p,'rb') as f:
        h=f.read(0x80); n=struct.unpack('>I',h[0x40:0x44])[0]; pos=0x80;off={}
        for i in range(n): k,s=h[0x44+8*i:0x48+8*i],struct.unpack('>I',h[0x48+8*i:0x4c+8*i])[0]; off[k]=(pos,s);pos+=s
        f.seek(off[b'RSHD'][0]);d=f.read(off[b'RSHD'][1]);c=struct.unpack('>I',d[:4])[0]
        for k in range(c):
            z,t,i,s,o=struct.unpack('>I4s8sII',d[4+24*k:28+24*k])
            if t==b'STRG': f.seek(off[b'DATA'][0]+o);x=f.read(s);strs.append((b,i.hex(),unpack(x) if z else x))
print(len(strs),'tables; first header',strs[0][2][:64].hex())
H=collections.Counter();done=set();same=collections.Counter();empty=collections.Counter();tot=0;ex=[];bad=0
def read(x):
    mg,ver,nl,ns=struct.unpack('>4I',x[:16])
    if ver==1: # 12 bytes a language: id, offset, size; then its offsets and UTF-16 texts
        q=16+12*nl; r={}
        for k in range(nl):
            l,o,_=struct.unpack('>4sII',x[16+12*k:28+12*k]); a=q+o; t=[]
            for j in range(ns):
                b=a+struct.unpack('>I',x[a+4*j:a+4*j+4])[0]; e=b
                while x[e:e+2]not in(b'\0\0',b''): e+=2
                t.append(x[b:e].decode('utf-16-be','replace'))
            r[l.decode()]=t
        return ver,r
    nc,nsz=struct.unpack('>II',x[16:24]); q=24+nsz; L=[x[q+4*k:q+4*k+4].decode() for k in range(nl)]; q+=4*nl; T={}
    for l in L: _,*T[l]=struct.unpack('>%dI'%(ns+1),x[q:q+4+4*ns]); q+=4+4*ns
    def s(a): n=struct.unpack('>I',x[a:a+4])[0]; return x[a+4:a+4+n].rstrip(b'\0').decode('utf-8','replace')
    return ver,{l:[s(q+o) for o in T[l]] for l in L}
for b,i,x in strs:
    if i in done: continue
    done.add(i)
    try: ver,r=read(x)
    except Exception as e: bad+=1; continue
    H[(ver,' '.join(sorted(r)))]+=1
    for k,e in enumerate(r['ENGL']):
        if len(e)<12: continue
        tot+=1
        for l in r:
            if l!='ENGL': same[l]+=r[l][k]==e; empty[l]+=r[l][k]==''
        if len(ex)<3 and 40<len(e)<110 and '&' not in e and r['SPAN'][k]!=e: ex.append({l:r[l][k] for l in r})
print('tables',len(done),'unreadable',bad); print(H.most_common(5)); print('texts of 12+ letters',tot)
for l in same: print(l,'same as English %.1f%%, empty %.1f%%'%(100*same[l]/tot,100*empty[l]/tot))
for v in ex: print(v)
chars=collections.Counter()
for b,i,x in strs[:]:
    try: _,r=read(x)
    except Exception: continue
    for l in ('FREN','GERM','SPAN','ITAL'):
        for t in r.get(l,[]): chars.update(c for c in t if ord(c)>126)
print('special letters:',''.join(c for c,_ in chars.most_common(60)).encode('ascii','backslashreplace').decode())
