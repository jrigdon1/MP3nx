# Unpacks the picture parts of the disc's opening.bnr (banner) as PNGs, for icon.ps1. Local use only.
import struct,sys,os,binascii
def _stored_zlib(raw):
    # zlib stream with stored (uncompressed) deflate blocks: the kit's Python has no zlib module
    out=bytearray(b'\x78\x01');i=0
    while True:
        blk=raw[i:i+65535];i+=len(blk);last=i>=len(raw)
        out+=bytes([1 if last else 0])+struct.pack('<HH',len(blk),len(blk)^0xFFFF)+blk
        if last: break
    a,b=1,0
    for k in range(0,len(raw),5552):
        for c in raw[k:k+5552]: a+=c;b+=a
        a%=65521;b%=65521
    return bytes(out)+struct.pack('>I',(b<<16)|a)
src,out=sys.argv[1],sys.argv[2];os.makedirs(out,exist_ok=True)
d=open(src,'rb').read()
i=d.find(b'IMET');print('IMET at',hex(i))
u=d.find(b'\x55\xAA\x38\x2D');print('U8 at',hex(u))
def u8(b):
    root=b.find(b'\x55\xAA\x38\x2D');b=b[root:]
    _,first,size,dataoff=struct.unpack('>IIII',b[:16])
    n=struct.unpack('>I',b[first+8:first+12])[0]
    strt=first+n*12;files={};stack=[(n,'')];path=['']*n
    ends=[]
    cur=''
    dirs=[(n,'')]
    for k in range(1,n):
        while dirs and k>=dirs[-1][0]: dirs.pop()
        t=b[first+k*12];no=int.from_bytes(b[first+k*12+1:first+k*12+4],'big')
        a,s=struct.unpack('>II',b[first+k*12+4:first+k*12+12])
        nm=b[strt+no:b.index(b'\0',strt+no)].decode()
        p=(dirs[-1][1] if dirs else '')+'/'+nm
        if t==1: dirs.append((s,p))
        else: files[p]=b[a:a+s]
    return files
def unlz(b):
    if b[:4]==b'IMD5': b=b[32:]
    if b[:4]==b'LZ77': b=b[4:]
    if b[0]!=0x10: return b
    size=int.from_bytes(b[1:4],'little');o=bytearray();p=4
    while len(o)<size:
        f=b[p];p+=1
        for bit in range(8):
            if len(o)>=size: break
            if f&(0x80>>bit):
                x=b[p]<<8|b[p+1];p+=2;l=(x>>12)+3;dist=(x&0xFFF)+1
                for _ in range(l): o.append(o[-dist])
            else: o.append(b[p]);p+=1
    return bytes(o)
outer=u8(d[u:])
for k,v in outer.items(): print(k,len(v),v[:4])
def c5(v): return [ (v>>11&31)*255//31,(v>>5&63)*255//63,(v&31)*255//31 ]
def rgb5a3(v):
    if v&0x8000: return [(v>>10&31)*255//31,(v>>5&31)*255//31,(v&31)*255//31,255]
    return [(v>>8&15)*17,(v>>4&15)*17,(v&15)*17,(v>>12&7)*255//7]
def tpl(b):
    n,toff=struct.unpack('>II',b[4:12]);imgs=[]
    for k in range(n):
        io,po=struct.unpack('>II',b[toff+k*8:toff+k*8+8])
        h,w,fmt,do=struct.unpack('>HHII',b[io:io+12])
        px=[[0,0,0,255]]*(w*h);px=[None]*(w*h)
        if fmt==14:
            q=do
            for by in range(0,h,8):
                for bx in range(0,w,8):
                    for sb in range(4):
                        c0,c1=struct.unpack('>HH',b[q:q+4]);bits=int.from_bytes(b[q+4:q+8],'big');q+=8
                        a=c5(c0);bb=c5(c1)
                        if c0>c1: pal=[a+[255],bb+[255],[(2*a[i]+bb[i])//3 for i in range(3)]+[255],[(a[i]+2*bb[i])//3 for i in range(3)]+[255]]
                        else: pal=[a+[255],bb+[255],[(a[i]+bb[i])//2 for i in range(3)]+[255],[0,0,0,0]]
                        ox=bx+(sb&1)*4;oy=by+(sb>>1)*4
                        for yy in range(4):
                            for xx in range(4):
                                idx=bits>>(30-2*(yy*4+xx))&3
                                X,Y=ox+xx,oy+yy
                                if X<w and Y<h: px[Y*w+X]=pal[idx]
        elif fmt==5:
            q=do
            for by in range(0,h,4):
                for bx in range(0,w,4):
                    for yy in range(4):
                        for xx in range(4):
                            v=int.from_bytes(b[q:q+2],'big');q+=2
                            if bx+xx<w and by+yy<h: px[(by+yy)*w+bx+xx]=rgb5a3(v)
        elif fmt==6:
            q=do
            for by in range(0,h,4):
                for bx in range(0,w,4):
                    ar=b[q:q+32];gb=b[q+32:q+64];q+=64
                    for t in range(16):
                        X,Y=bx+t%4,by+t//4
                        if X<w and Y<h: px[Y*w+X]=[ar[2*t+1],gb[2*t],gb[2*t+1],ar[2*t]]
        elif fmt==4:
            q=do
            for by in range(0,h,4):
                for bx in range(0,w,4):
                    for t in range(16):
                        v=int.from_bytes(b[q:q+2],'big');q+=2;X,Y=bx+t%4,by+t//4
                        if X<w and Y<h: px[Y*w+X]=c5(v)+[255]
        elif fmt in (8,9):
            cnt,_,_,pf,pd=struct.unpack('>HBBII',b[po:po+12])
            pv=[int.from_bytes(b[pd+2*i:pd+2*i+2],'big') for i in range(cnt)]
            pal=[rgb5a3(v) if pf==2 else c5(v)+[255] if pf==1 else [v&255]*3+[v>>8] for v in pv]
            q=do;bw=8;bh=4 if fmt==9 else 8
            for by in range(0,h,bh):
                for bx in range(0,w,bw):
                    for t in range(bw*bh):
                        if fmt==9: ix=b[q];q+=1
                        else:
                            ix=(b[q+t//2]>>(4 if t%2==0 else 0))&15
                        X,Y=bx+t%bw,by+t//bw
                        if X<w and Y<h: px[Y*w+X]=pal[ix]
                    if fmt==8: q+=32
        elif fmt==3:
            q=do
            for by in range(0,h,4):
                for bx in range(0,w,4):
                    for t in range(16):
                        a,l=b[q],b[q+1];q+=2;X,Y=bx+t%4,by+t//4
                        if X<w and Y<h: px[Y*w+X]=[l,l,l,a]
        else:
            print('  fmt',fmt,'unsupported');continue
        imgs.append((w,h,fmt,px))
    return imgs
def png(path,w,h,px):
    raw=b''.join(b'\0'+bytes(c for p in px[y*w:(y+1)*w] for c in (p or [0,0,0,0])) for y in range(h))
    ch=lambda t,dd: struct.pack('>I',len(dd))+t+dd+struct.pack('>I',binascii.crc32(t+dd)&0xffffffff)
    open(path,'wb').write(b'\x89PNG\r\n\x1a\n'+ch(b'IHDR',struct.pack('>IIBBBBB',w,h,8,6,0,0,0))+ch(b'IDAT',_stored_zlib(raw))+ch(b'IEND',b''))
for k,v in outer.items():
    if not k.endswith('.bin') or 'sound' in k: continue
    inner=u8(unlz(v))
    for p,f in inner.items():
        if p.endswith('.tpl'):
            for j,(w,h,fmt,px) in enumerate(tpl(unlz(f))):
                nm=(k.strip('/').replace('/','_')+p.replace('/','_')).replace('.tpl','')+f'_{j}.png'
                png(os.path.join(out,nm),w,h,px);print(nm,w,h,fmt)
