# Picture of the PC game's own window (PrintWindow), nothing else of the desktop. usage: shot.py out.png [pid]
import ctypes,sys,zlib
from ctypes import wintypes as w
u=ctypes.windll.user32;g=ctypes.windll.gdi32;u.SetProcessDPIAware();hit=[]
pid=int(sys.argv[2])
@ctypes.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
def cb(h,_):
    p=w.DWORD();u.GetWindowThreadProcessId(h,ctypes.byref(p))
    if p.value==pid and u.IsWindowVisible(h):
        r=w.RECT();u.GetClientRect(h,ctypes.byref(r))
        if r.right>300: hit.append((h,r.right,r.bottom))
    return True
u.EnumWindows(cb,0)
h,W,H=hit[0];u.GetDC.restype=w.HDC;g.CreateCompatibleDC.restype=w.HDC;g.CreateCompatibleBitmap.restype=w.HBITMAP
g.CreateCompatibleDC.argtypes=[w.HDC];g.CreateCompatibleBitmap.argtypes=[w.HDC,ctypes.c_int,ctypes.c_int];g.SelectObject.argtypes=[w.HDC,w.HGDIOBJ];u.PrintWindow.argtypes=[w.HWND,w.HDC,w.UINT]
g.GetDIBits.argtypes=[w.HDC,w.HBITMAP,w.UINT,w.UINT,ctypes.c_void_p,ctypes.c_void_p,w.UINT]
d=u.GetDC(h);m=g.CreateCompatibleDC(d);b=g.CreateCompatibleBitmap(d,W,H);g.SelectObject(m,b);u.PrintWindow(h,m,3)
import struct
bi=ctypes.create_string_buffer(struct.pack('<IiiHHIIiiII',40,W,-H,1,32,0,0,0,0,0,0)+b'\0'*16);buf=ctypes.create_string_buffer(W*H*4)
g.GetDIBits(m,b,0,H,buf,bi,0);raw=buf.raw
rows=b''.join(b'\0'+bytes(v for x in range(0,W*4,8) for v in (raw[y*W*4+x+2],raw[y*W*4+x+1],raw[y*W*4+x])) for y in range(0,H,2))
w2,h2=(W+1)//2,(H+1)//2;ck=lambda t,d:struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d))
open(sys.argv[1],'wb').write(b'\x89PNG\r\n\x1a\n'+ck(b'IHDR',struct.pack('>IIBBBBB',w2,h2,8,2,0,0,0))+ck(b'IDAT',zlib.compress(rows))+ck(b'IEND',b''));print(W,H)
