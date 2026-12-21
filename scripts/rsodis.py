# rsodis.py FILE.rso START-END ... | callers OFF: disassembles a module with the names of what it calls
import sys,os,capstone
src=open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'rsoinfo.py')).read()
exec(src[:src.index('sel=parse(')].replace('D = sys.argv[1]','D=""'))
m=parse(sys.argv[1]);b=m['_b'];secs=m['secs'];name={}
for off,sym,ty,add in m['erel']: name[off&~3]=m['imports'][sym] if sym<len(m['imports']) else '?'
for off,sec,ty,add in m['irel']: name[off&~3]='-> %x'%(secs[sec][0]+add) if sec<len(secs) else '?'
md=capstone.Cs(capstone.CS_ARCH_PPC,capstone.CS_MODE_32|capstone.CS_MODE_BIG_ENDIAN)
if sys.argv[2]=='callers':
    for t in sys.argv[3:]:
        print(t,'<-',[hex(a) for a,n in sorted(name.items()) if n=='-> '+t])
else:
    for r in sys.argv[2:]:
        s,e=(int(x,16) for x in r.split('-')); print('---',r)
        for a in range(s,e,4):
            i=next(md.disasm(b[a:a+4],a),None)
            print('%x %s %s'%(a,(i.mnemonic+' '+i.op_str) if i else b[a:a+4].hex(),name.get(a,'')))
