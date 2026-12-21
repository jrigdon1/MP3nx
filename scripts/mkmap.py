# Build a function map (hexaddr name) for main.dol from: selfile export names, bl targets,
# pointers in data that land on a function prologue, prologues following blr, and (in the main text section)
# leaf functions right after a return that a data pointer or a lis/addi pair names. Output stays local.
import struct, sys, os, collections
dol, sel, out = sys.argv[1:4]
b=open(dol,'rb').read()
off=struct.unpack_from('>18I',b,0);addr=struct.unpack_from('>18I',b,0x48);sz=struct.unpack_from('>18I',b,0x90)
text=[(addr[i],sz[i],off[i]) for i in range(7) if sz[i]]
data=[(addr[i],sz[i],off[i]) for i in range(7,18) if sz[i]]
def intext(a): return any(s<=a<s+n for s,n,_ in text)
def w(a):
    for s,n,o in text+data:
        if s<=a<s+n: return struct.unpack_from('>I',b,o+a-s)[0]
def prologue(x): return x is not None and ((x>>16)==0x9421 or x==0x7c0802a6)
src=collections.defaultdict(set); names={}
s=open(sel,'rb').read()
exs,exssz,exn=struct.unpack_from('>3I',s,0x40)
for i in range(exssz//16):
    no,val,sec,_=struct.unpack_from('>4I',s,exs+16*i)
    nm=s[exn+no:s.index(b'\0',exn+no)].decode('latin1')
    if intext(val) and val%4==0: src[val].add('sel'); names[val]=nm
for st,n,o in text:
    for k in range(n//4):
        a=st+4*k; x=struct.unpack_from('>I',b,o+4*k)[0]
        if x>>26==18 and (x&3)==1:
            li=x&0x03fffffc
            if li&0x02000000: li-=0x04000000
            t=(a+li)&0xffffffff
            if intext(t): src[t].add('bl')
        if prologue(x) and k>0:
            p=struct.unpack_from('>I',b,o+4*k-4)[0]
            if p in (0x4e800020,0,0x4e800420) or p>>26==18 and (p&3)==0: src[a].add('after_ret')
for st,n,o in data:
    for k in range(n//4):
        v=struct.unpack_from('>I',b,o+4*k)[0]
        if v%4==0 and intext(v) and prologue(w(v)): src[v].add('dataptr')
# Leaf functions (no prologue, e.g. "li r3,1; blr" in a vtable) right after a return. Only in the main text
# section (_init holds tables), and not data words in a jump table (a neighbour pointing near it, not at a start).
main=max(text,key=lambda t:t[1]); inmain=lambda a: main[0]<=a<main[0]+main[1]
TERM=(0x4e800020,0x4e800420,0)
def after_term(a): return inmain(a) and w(a-4) in TERM
def after_branch(a): x=w(a-4); return inmain(a) and x is not None and x>>26==18 and (x&3)==0
# Switch jump tables (lis/addi base, then lwzx + mtctr + bctr): their words point at case labels, which can
# follow a return or a branch like a function start does, so they never count as starts.
jt=set(); dset={st+4*k for st,n,o in data for k in range(n//4)}
for st,n,o in text:
    ws=struct.unpack_from('>%dI'%(n//4),b,o)
    for k,x in enumerate(ws):
        if x!=0x4e800420: continue
        regs={}; base=None; count=None
        for y in ws[max(0,k-16):k]:
            op=y>>26; rd=(y>>21)&31; ra=(y>>16)&31
            if op==10: count=(y&0xffff)+1   # cmplwi rX,N before the jump: N+1 cases
            if op==15 and ra==0: regs[rd]=(y&0xffff)<<16
            elif op==14 and ra in regs: lo=y&0xffff; regs[rd]=(regs[ra]+(lo-0x10000 if lo&0x8000 else lo))&0xffffffff
            elif op==31 and (y>>1)&0x3ff==23:
                for r in (ra,(y>>11)&31):
                    if r in regs and regs[r] in dset: base=regs[r]
        if base is None or count is None: continue
        # Case labels lie near the jump; a table of functions tail-called through bctr points elsewhere.
        here=st+4*k; words=[t for t in range(base,base+4*count,4) if t in dset and intext(w(t))]
        if words and all(abs(w(t)-here)<0x1000 for t in words): jt.update(words)
dwords=[(st+4*k,struct.unpack_from('>I',b,o+4*k)[0]) for st,n,o in data for k in range(n//4)]
for i,(a,v) in enumerate(dwords):
    if v%4 or v in src or a in jt or not (after_term(v) or after_branch(v)): continue
    nb=[dwords[j][1] for j in (i-1,i+1) if 0<=j<len(dwords)]
    if any(intext(x) and abs(x-v)<0x800 and not (after_term(x) or after_branch(x)) and x not in src for x in nb): continue
    src[v].add('leaf_dataptr' if after_term(v) else 'thunk_dataptr')
print('jump-table words',len(jt))
# Function tables (_ctors/_dtors): a data section whose words are all text pointers or 0. Every entry is a start.
for st,n,o in data:
    ws=struct.unpack_from('>%dI'%(n//4),b,o)
    if ws and all(v==0 or intext(v) for v in ws):
        for v in ws:
            if v: src[v].add('ctor_table')
lis={}
for st,n,o in text:
    for k in range(n//4):
        x=struct.unpack_from('>I',b,o+4*k)[0]; op=x>>26
        if op==15 and (x>>16)&31==0: lis[(x>>21)&31]=(x&0xffff)<<16; continue
        if op in (14,24) and (x>>16)&31 in lis:
            lo=x&0xffff; t=(lis[(x>>16)&31]+(lo-0x10000 if op==14 and lo&0x8000 else lo))&0xffffffff
            if t%4==0 and inmain(t) and t not in src and (after_term(t) or prologue(w(t))): src[t].add('codeptr')
        if x==0x4e800020: lis.clear()
with open(out,'w') as f:
    f.write('# Prime 3 main.dol function starts, generated by scripts/mkmap.py (local game data)\n')
    for a in sorted(src): f.write('%08x %s\n'%(a,names.get(a,'0x%08x'%a)))
c=collections.Counter(); [c.update(v) for v in src.values()]
print('functions',len(src),'by source',dict(c),'named',len(names))
