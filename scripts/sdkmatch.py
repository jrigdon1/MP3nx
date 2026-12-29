# Carries known Prime 3 disc addresses (SDK functions, globals) over to another DOL built from nearly the same SDK.
# Functions match on their instructions with addresses and branch targets masked; what a matched pair refers to
# (calls, r13/r2 data, lis+lo data) votes for further pairs. Functions changed between SDK builds are aligned
# between matched neighbours. Usage: sdkmatch.py SRC.dol SRC_MAP DST.dol DST_MAP addresses.txt out.tsv
import struct,sys,re,collections,difflib,bisect
class Dol:
    def __init__(s,p,m):
        b=s.b=open(p,'rb').read(); s.o=struct.unpack_from('>18I',b,0);s.a=struct.unpack_from('>18I',b,0x48);s.z=struct.unpack_from('>18I',b,0x90)
        s.bss,s.bssn=struct.unpack_from('>2I',b,0xd8)
        s.w={}
        for i in range(7):
            for k in range(s.z[i]//4): s.w[s.a[i]+4*k]=struct.unpack_from('>I',b,s.o[i]+4*k)[0]
        s.sda={}
        for a in sorted(s.w):
            if a>0x80007000: break
            x,y=s.w[a],s.w.get(a+4,0)
            for r in (2,13):
                if x>>16==0x3C00|r<<5 and y>>16==0x6000|r<<5|r and r not in s.sda: s.sda[r]=(x&0xffff)<<16|y&0xffff
        s.starts=sorted({int(l[:8],16) for l in open(m) if re.match(r'^[0-9a-fA-F]{8}\s',l) and int(l[:8],16) in s.w})
        s.f={}
        for i,a in enumerate(s.starts):
            e=s.starts[i+1] if i+1<len(s.starts) else a+4
            s.f[a]=s.norm(a,e)
    def istext(s,a): return a in s.w
    def norm(s,a,e):
        t=[];refs=[];hi={}
        x=a
        while x<e and x in s.w:
            w=s.w[x];op=w>>26;rt=w>>21&31;ra=w>>16&31;im=w&0xffff;sm=im-(im>>15<<16);n=len(t)
            if op==18:
                li=w&0x3fffffc; li-=(li&0x2000000)<<1; d=(x+li)&0xffffffff
                if w&1 or not a<=d<e: t.append((op,w&3)); refs.append((n,'c',d))
                else: t.append(w)
                if w&1:
                    for r in [r for r in hi if r<13]: del hi[r]
            elif op==15 and ra==0 and im>=0x8000 and im<0x8180: hi[rt]=im<<16; t.append((op,rt))
            elif op in(14,32,33,34,35,36,37,38,39,40,41,42,43,44,45,48,49,50,51,52,53,54,55) and (ra in(2,13) or ra in hi):
                v=((s.sda[ra] if ra in(2,13) else hi[ra])+sm)&0xffffffff; t.append((op,rt,ra)); refs.append((n,'d',v))
                if op in(14,32,34,40,42) and rt in hi and ra not in (2,13): del hi[rt]
            elif op==24 and rt in hi: t.append((op,rt,ra)); refs.append((n,'d',hi[rt]|im))
            else: t.append(w)
            x+=4
        while t and t[-1]==0: t.pop()
        return tuple(t),refs
def main():
    S=Dol(*sys.argv[1:3]); D=Dol(*sys.argv[3:5]); want=[int(x,16) for x in open(sys.argv[5]).read().split()]
    hs=collections.defaultdict(list);hd=collections.defaultdict(list)
    for a,(t,_) in S.f.items(): hs[t].append(a)
    for a,(t,_) in D.f.items(): hd[t].append(a)
    M={};how={}
    for t,l in hs.items():
        if len(l)==1 and len(hd.get(t,()))==1 and len(t)>=6: M[l[0]]=hd[t][0];how[l[0]]='exact'
    V=collections.defaultdict(collections.Counter)
    done=set()
    def vote(a):
        if a in done: return
        done.add(a); st,sr=S.f[a]; dt,dr=D.f[M[a]]
        if st==dt: pairs=zip(sr,dr)
        else:
            sm=difflib.SequenceMatcher(None,st,dt,False); mp={}
            for i,j,n in sm.get_matching_blocks():
                for k in range(n): mp[i+k]=j+k
            dd={n:(n,k,v) for n,k,v in dr}; pairs=[(r,dd[mp[r[0]]]) for r in sr if mp.get(r[0]) in dd]
        for (n,k,v),(m,k2,v2) in pairs:
            if k==k2: V[v][v2]+=1
    for rnd in range(12):
        n0=len(M)
        for a in list(M): vote(a)
        used=set(M.values())
        for v,c in list(V.items()):      # calls: accept a clear winner that looks alike
            if v in S.f and v not in M:
                (b,n),*r=c.most_common(2)
                if b in D.f and b not in used and (not r or n>2*r[0][1]):
                    st,dt=S.f[v][0],D.f[b][0]; q=1.0 if st==dt else difflib.SequenceMatcher(None,st,dt,False).ratio()
                    if q>=.55 or n>=3 and q>=.4: M[v]=b;used.add(b);how[v]='call%.2f'%q
        ks=sorted(M)                      # neighbours: identical shape within the gap between two matches
        sidx={a:i for i,a in enumerate(S.starts)};didx={a:i for i,a in enumerate(D.starts)}
        for x,y in zip(ks,ks[1:]):
            i,j=sidx[x],sidx[y]
            if not 1<j-i<=40: continue
            p,q=didx[M[x]],didx[M[y]]
            if not 1<q-p<=60: continue
            A=S.starts[i+1:j];B=[b for b in D.starts[p+1:q] if b not in used]
            for ii,jj,n in difflib.SequenceMatcher(None,[S.f[a][0] for a in A],[D.f[b][0] for b in B],False).get_matching_blocks():
                for k in range(n):
                    if A[ii+k] not in M: M[A[ii+k]]=B[jj+k];used.add(B[jj+k]);how[A[ii+k]]='order'
            A2=[a for a in A if a not in M];B2=[b for b in B if b not in used]
            if len(A2)==len(B2)<=6 :
                for a,b in zip(A2,B2):
                    q_=difflib.SequenceMatcher(None,S.f[a][0],D.f[b][0],False).ratio()
                    if q_>=.6: M[a]=b;used.add(b);how[a]='gap%.2f'%q_
        if len(M)==n0: break
    out=open(sys.argv[6],'w');c=collections.Counter()
    for a in want:
        if a in M: r=(M[a],how[a])
        elif a in V:
            top=V[a].most_common(2); r=(top[0][0],'data%d/%d'%(top[0][1],sum(V[a].values())))
        elif S.istext(a) and S.starts[bisect.bisect(S.starts,a)-1] in M:   # a place inside a matched function
            f=S.starts[bisect.bisect(S.starts,a)-1]; st,dt=S.f[f][0],D.f[M[f]][0]; i=(a-f)//4
            mp={x+k:y+k for x,y,n in difflib.SequenceMatcher(None,st,dt,False).get_matching_blocks() for k in range(n)}
            r=(M[f]+4*mp[i],'inside%s of %08X'%('' if st==dt else '~',M[f])) if i in mp else (0,'NONE')
        else: r=(0,'NONE')
        kind=re.sub(r'[\d./]+','',r[1]) if r[1]!='NONE' else 'NONE'; 
        if a in V and a not in M and top[0][1]*3<sum(V[a].values())*2: kind='WEAK';r=(r[0],'WEAK '+r[1])
        c[kind]+=1; out.write('%08X %08X %s\n'%(a,r[0],r[1]))
    print(sys.argv[3],'matched functions',len(M),'of',len(S.f),'| wanted',len(want),dict(c))
if __name__=='__main__': main()
