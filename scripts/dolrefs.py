# Find lis+addi/ori references to addresses in a DOL; print r2/r13 setup. Analysis only.
import struct, sys
b=open(sys.argv[1],'rb').read()
off=struct.unpack_from('>18I',b,0);addr=struct.unpack_from('>18I',b,0x48);sz=struct.unpack_from('>18I',b,0x90)
def rd(a):
    for i in range(18):
        if sz[i] and addr[i]<=a<addr[i]+sz[i]: return struct.unpack_from('>I',b,off[i]+a-addr[i])[0]
targets={int(x,16) for x in sys.argv[2:]}
for i in range(7):
    if not sz[i]: continue
    base=addr[i]; lis={}
    for k in range(sz[i]//4):
        a=base+4*k; w=struct.unpack_from('>I',b,off[i]+4*k)[0]; op=w>>26
        rd_=(w>>21)&31; ra=(w>>16)&31; imm=w&0xffff; simm=imm-0x10000 if imm&0x8000 else imm
        if op==15 and ra==0: lis[rd_]=(imm<<16,a); continue
        if op in (14,24,32,34,36,38,40,44,48,50,52,54) and ra in lis and a-lis[ra][1]<64:
            v=(lis[ra][0]+(imm if op==24 else simm))&0xffffffff
            if v in targets: print(hex(a),'refs',hex(v))
        if op==18 and w&1: pass
ep=struct.unpack_from('>I',b,0xe0)[0]
print('entry',hex(ep)); a=ep
for k in range(12):
    w=rd(a+4*k); print(hex(a+4*k),hex(w))
