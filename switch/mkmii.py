# mkmii.py <out>: a Wii RFL_DB.dat with made-up Miis, to test the game's Mii screen. Layout read from 0x8054BAA0.
import struct,sys,random
def bits(*f):
    v=n=0
    for val,w in f: v=(v<<w)|(val&((1<<w)-1)); n+=w
    return v.to_bytes(n//8,'big')
def mii(name,girl,color,face,skin,feat,hair,hcol,brow,eye,ecol,nose,lip,glass,must,beard,i):
    nm=lambda s:s.encode('utf-16-be').ljust(20,b'\0')[:20]
    return (bits((0,1),(girl,1),(0,4),(0,5),(color,4),(1,1))+nm(name)+bytes([64,64])+struct.pack('>I',0x80000000|(i+1)*1000)+bytes([0xec,0xff,0x82,0xd2])
     +bits((face,3),(skin,3),(feat,4),(0,3),(0,1),(0,1),(0,1))+bits((hair,7),(hcol,3),(0,1),(0,5))
     +bits((brow,5),(0,1),(6,4),(0,6),(hcol,3),(4,4),(10,5),(2,4))+bits((eye,6),(0,2),(4,3),(12,5),(ecol,3),(0,1),(4,3),(2,4),(0,5))
     +bits((nose,4),(4,4),(9,5),(0,3))+bits((lip,5),(0,2),(4,4),(13,5))+bits((glass,4),(0,3),(0,1),(4,3),(10,5))+bits((must,2),(beard,2),(hcol,3),(4,4),(10,5))+bits((0,1),(4,4),(20,5),(2,5),(0,1))+nm('test'))
def crc(d):
    c=0
    for b in d:
        c^=b<<8
        for _ in range(8): c=((c<<1)^0x1021 if c&0x8000 else c<<1)&0xffff
    return c
M=[mii('Anna',1,1,0,0,0,12,1,0,4,1,1,23,0,0,0,0),mii('Ben',0,5,3,2,0,33,0,6,2,0,4,23,1,0,0,1),mii('Carl',0,0,5,1,5,67,7,10,8,3,8,10,0,2,1,2),mii('Dora',1,7,1,4,1,24,4,0,30,2,0,16,0,0,0,3)]
assert all(len(m)==0x4a for m in M)
d=bytearray(0x1F1E0); d[0:4]=b'RNOD'
for i,m in enumerate(M): d[4+0x4a*i:4+0x4a*(i+1)]=m
struct.pack_into('>I',d,0x1cec,0x80000000); d[0x1d00:0x1d08]=b'RNHD\xff\xff\xff\xff'
for i in range(10000): struct.pack_into('>HH',d,0x1d08+12*i+8,0x7fff,0x7fff)
struct.pack_into('>H',d,0x1F1DE,crc(d[:0x1F1DE])); open(sys.argv[1],'wb').write(d); print(len(d),'bytes, crc %04x'%crc(d))
