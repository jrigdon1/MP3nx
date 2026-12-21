# sheet.py out.png in1.png in2.png ...: pictures from shot.py, three across
import zlib,struct,sys
def rd(f):
    b=open(f,'rb').read();w,h=struct.unpack('>II',b[16:24]);i=b.index(b'IDAT');n=struct.unpack('>I',b[i-4:i])[0];r=zlib.decompress(b[i+4:i+4+n]);return w,h,[r[y*(w*3+1)+1:(y+1)*(w*3+1)] for y in range(h)]
p=[rd(f) for f in sys.argv[2:]];w,h=p[0][:2];rows=b''
while len(p)%3: p.append((w,h,[b'\0'*w*3]*h))
for k in range(0,len(p),3):
    for y in range(h): rows+=b'\0'+b''.join(q[2][y] for q in p[k:k+3])
H=h*len(p)//3;ck=lambda t,d:struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d))
open(sys.argv[1],'wb').write(b'\x89PNG\r\n\x1a\n'+ck(b'IHDR',struct.pack('>IIBBBBB',w*3,H,8,2,0,0,0))+ck(b'IDAT',zlib.compress(rows))+ck(b'IEND',b''))
