# Parse Nintendo RSO modules + selfile.sel (Prime 3). Analysis only; prints no game bytes.
import struct, sys, os, collections, json
D = sys.argv[1]
def u32(b,o): return struct.unpack_from('>I',b,o)[0]
def cstr(b,o): return b[o:b.index(b'\0',o)].decode('latin1')
def parse(path):
    b = open(path,'rb').read()
    h = struct.unpack_from('>3I I I I I I 4B 3I 10I', b, 0)
    (nxt,prv,nsec,secoff,nameoff,namesz,ver,bss,prs,eps,urs,bsss,prolog,epilog,unres,
     irel,irelsz,erel,erelsz,exs,exssz,exn,ims,imssz,imn) = h
    secs=[struct.unpack_from('>II',b,secoff+8*i) for i in range(nsec)]
    m=dict(path=os.path.basename(path),size=len(b),nsec=nsec,ver=ver,bss=bss,
           name=b[nameoff:nameoff+namesz].decode('latin1') if namesz else '',
           prolog=(prs,prolog),epilog=(eps,epilog),unres=(urs,unres),bss_sec=bsss,secs=secs)
    m['exports']=[]
    for i in range(exssz//16):
        no,val,sec,hsh=struct.unpack_from('>4I',b,exs+16*i)
        m['exports'].append((cstr(b,exn+no),val,sec))
    m['imports']=[]
    for i in range(imssz//12):
        no,val,ro=struct.unpack_from('>3I',b,ims+12*i)
        m['imports'].append(cstr(b,imn+no))
    def rels(o,sz):
        return [ (u32(b,o+12*i), u32(b,o+12*i+4)>>8, u32(b,o+12*i+4)&0xff, u32(b,o+12*i+8)) for i in range(sz//12)]
    m['irel']=rels(irel,irelsz); m['erel']=rels(erel,erelsz)
    m['_b']=b
    return m
sel=parse(os.path.join(D,'selfile.sel'))
mods=[parse(os.path.join(D,f)) for f in sorted(os.listdir(D)) if f.endswith('.rso')]
selnames={n:(v,s) for n,v,s in sel['exports']}
print('selfile: nsec',sel['nsec'],'exports',len(sel['exports']),'sections used by exports',collections.Counter(s for _,_,s in sel['exports']))
print('selfile export value range %x..%x'%(min(v for _,v,_ in sel['exports']),max(v for _,v,_ in sel['exports'])))
allexp=collections.defaultdict(list)
for m in mods:
    for n,v,s in m['exports']: allexp[n].append(m['path'])
dup=[n for n,l in allexp.items() if len(l)>1]
tot=collections.Counter(); itot=collections.Counter(); etot=collections.Counter()
unres_all=collections.Counter(); fromrso=collections.Counter()
rows=[]
for m in mods:
    nz=[(i,o,s) for i,(o,s) in enumerate(m['secs']) if s]
    it=collections.Counter(t for _,_,t,_ in m["irel"]); et=collections.Counter(t for _,_,t,_ in m["erel"])
    itot+=it; etot+=et
    ur=[n for n in m['imports'] if n not in selnames]
    for n in ur:
        if n in allexp: fromrso[(m['path'],n)]+=1
        else: unres_all[n]+=1
    # internal reloc offset sanity: offsets inside a nonzero section?
    def insec(o): return any(so<=o<so+ss for _,so,ss in nz if so)
    bad=sum(1 for o,_,_,_ in m['irel']+m['erel'] if not insec(o))
    rows.append((m['path'],m['size'],m['name'],[(i,hex(o),hex(s)) for i,o,s in nz],hex(m['bss']),m['bss_sec'],m['prolog'],len(m['exports']),len(m['imports']),len(ur),dict(it),dict(et),bad))
for r in rows: print(*r, sep=' | ')
print('internal reloc types',dict(itot)); print('external reloc types',dict(etot))
print('exports defined in >1 RSO:',len(dup), dup[:10])
print('imports resolved from another RSO:',len(fromrso), list(fromrso)[:20])
print('imports resolved nowhere:',len(unres_all), list(unres_all)[:20])
