import sys
sys.stdout.reconfigure(newline='\n')
"""Merge the runtime/series patches that did not apply as a whole: each change run on its own, with 3..0 lines of context.
Already-present changes are skipped. Leftovers are printed."""
import sys,re,glob,os
S='D:/mp3recomp/switch/stage/';P='D:/mp3recomp/tmp/nxpatches/bad/'
def find(L,b,near):
    if not b: return []
    n=len(b);k=[x.strip() for x in b];T=[x.strip() for x in L]
    return sorted((i for i in range(len(T)-n+1) if T[i]==k[0] and T[i:i+n]==k),key=lambda i:abs(i-near))
left=0
for p in sorted(glob.glob(P+'[01]*.patch')):
    t=open(p,encoding='utf8',newline='').read().split('\n')
    rel=next(l for l in t if l.startswith('+++ '))[6:].split('\t')[0];L=open(S+rel,encoding='utf8',newline='').read().split('\n')
    st=dict(applied=0,already=0,left=0);off=0;i=0;hunks=[]
    for l in t:
        m=re.match(r'@@ -(\d+)',l)
        if m: hunks.append((int(m[1]),[]))
        elif hunks and l[:1] in (' ','+','-'): hunks[-1][1].append(l)
        elif hunks and l=='' : hunks[-1][1].append(' ')
    for start,h in hunks:
        while h and h[-1]==' ': h.pop()
        i=0;pos=start-1
        while i<len(h):
            if h[i][0]==' ': i+=1;pos+=1;continue
            j=i
            while j<len(h) and h[j][0]!=' ': j+=1
            old=[x[1:] for x in h[i:j] if x[0]=='-'];new=[x[1:] for x in h[i:j] if x[0]=='+']
            done=False
            # context after a run may itself be changed later, so only true context lines count
            pre=[];a=i-1
            while a>=0 and h[a][0]==' ' and len(pre)<3: pre.insert(0,h[a][1:]);a-=1
            post=[];b=j
            while b<len(h) and h[b][0]==' ' and len(post)<3: post.append(h[b][1:]);b+=1
            for c1,c2 in((3,3),(2,2),(3,0),(0,3),(1,1),(2,0),(0,2)):
                A=pre[-c1:] if c1 else [];B=post[:c2]
                if (c1 and len(A)<min(c1,len(pre))) : continue
                if sum(1 for x in A+B if len(x.strip())>3)<(1 if len(old)+len(new)>2 else 2) and c1+c2<6: continue
                r=find(L,A+new+B,pos+off) if new else (find(L,A+B,pos+off) if A and B else [])
                q=find(L,A+old+B,pos+off) if (old or (A and B) or len(A+B)>=2) else []
                if r and (len(new)>0 or not q): st['already']+=1;done=True;break
                if q:
                    s=q[0]+len(A);L[s:s+len(old)]=new;off=s-pos+len(new)-len(old)+0;st['applied']+=1;done=True;break
            if not done and len(new)>2 and find(L,new,pos+off): st['already']+=1;done=True
            if not done and len(old)>=1 and len(find(L,old,pos+off))==1:
                s=find(L,old,pos+off)[0];L[s:s+len(old)]=new;st['applied']+=1;done=True
            if not done:
                st['left']+=1;left+=1;print(f'--- LEFT {rel} near {start+i}');print('\n'.join(h[max(0,i-2):min(j+2,i+40)]))
            pos+=len(old);i=j
    open(S+rel,'w',encoding='utf8',newline='').write('\n'.join(L));print(rel,st)
print('left',left)
