# Append RSO module function starts to the map, at the load addresses in recomp.yml: header functions,
# ADDR32 relocations that point into a code section (vtables, callbacks), exported symbols in a code section
# (found only by name at run time, e.g. HBMSize in RSO_rhbm), and prologues after a return.
# Also main.dol's own code exports from selfile.sel: modules import them by name (vtables in a module point at
# main-code methods, e.g. 0x802E2A9C), and nothing in main.dol itself may name them.
import struct, sys, re, os
yml, mapf = sys.argv[1:3]
mods=re.findall(r'path: (\S+\.rso), format: rso, load_address: (0x[0-9A-Fa-f]+)', open(yml).read())
starts=set(); cnt={'hdr':0,'ptr':0,'export':0,'after_ret':0,'sel':0}
sel=re.search(r'rso_static:\s*\n\s*path: (\S+)',open(yml).read()).group(1); b=open(sel,'rb').read()
selbase={1:0x80004000,2:0x80006EA0}  # .init, .text (recomp.yml rso_static section_addresses)
exs,exssz=struct.unpack_from('>II',b,0x40)
for i in range(exssz//16):
    no,val,sec,hsh=struct.unpack_from('>4I',b,exs+16*i)
    if sec in selbase: starts.add(selbase[sec]+val); cnt['sel']+=1
for path,addr in mods:
    base=int(addr,16); b=open(path,'rb').read()
    nsec,secoff=struct.unpack_from('>II',b,8); secs=[struct.unpack_from('>II',b,secoff+8*i) for i in range(nsec)]
    code={b[0x20],b[0x21],b[0x22]}-{0}
    for k,s in zip((0x24,0x28,0x2c),(b[0x20],b[0x21],b[0x22])):
        if s: starts.add(base+secs[s][0]+struct.unpack_from('>I',b,k)[0]); cnt['hdr']+=1
    irel,irelsz=struct.unpack_from('>II',b,0x30)
    for i in range(irelsz//12):
        o,info,add=struct.unpack_from('>3I',b,irel+12*i)
        if info&0xff==1 and (info>>8) in code: starts.add(base+secs[info>>8][0]+add); cnt['ptr']+=1
    exs,exssz=struct.unpack_from('>II',b,0x40)
    for i in range(exssz//16):
        no,val,sec,hsh=struct.unpack_from('>4I',b,exs+16*i)
        if sec in code: starts.add(base+secs[sec][0]+val); cnt['export']+=1
    for s in code:
        so,ss=secs[s]
        for k in range(1,ss//4):
            x=struct.unpack_from('>I',b,so+4*k)[0]; p=struct.unpack_from('>I',b,so+4*k-4)[0]
            if ((x>>16)==0x9421 or x==0x7c0802a6) and (p in (0x4e800020,0) or (p>>26==18 and p&3==0)):
                starts.add(base+so+4*k); cnt['after_ret']+=1
lines=[l for l in open(mapf) if not l.startswith('# rso') and not (l[:8]>='81800000' and l[0]!='#')]
have={int(l.split()[0],16) for l in lines if l[0]!='#'}
with open(mapf,'w') as f:
    f.writelines(lines); f.write('# rso module functions (placement-specific), scripts/mkmap_rso.py\n')
    for a in sorted(starts-have): f.write('%08x 0x%08x\n'%(a,a))
print(len(mods),'modules',len(starts),'starts',cnt)
