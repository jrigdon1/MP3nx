# make_icons.py: the Switch's button pictures for Prime 3, in place of the Wii's. Art: Kenney's "Input Prompts" (CC0), as native
# Prime 1 has it (src/textures/bindings). From the disc only the size, place and fingerprint of each picture are taken, never its pixels.
# Writes icons.bin (RGBA8, the disc's upside-down storage) and icons.inc (which picture stands for which texture in which layout).
import sys,pickle,struct
sys.path.insert(0,'D:/mptrilogy/tmp')
from btn_tex import dec
from btn_look import dds
O='D:/mptrilogy/switch/prompts/'
FE='fe' in sys.argv[1:] # the Trilogy's menu: icons_fe.*, its own buttons (classic in wiimote_emulated_host.cpp), textures from tmp/btnfe.pkl (btn_fe.py)
T=dict(pickle.load(open('D:/mptrilogy/tmp/btntex.pkl','rb'))); T.update({k:v[1] for k,v in pickle.load(open('D:/mptrilogy/tmp/btngui.pkl','rb')).items()})
if FE: T=pickle.load(open('D:/mptrilogy/tmp/btnfe.pkl','rb'))[0]
M=(1<<64)-1;P1,P2,P3,P4,P5=11400714785074694791,14029467366897019727,1609587929392839161,9650029242287828579,2870177450012600261
rl=lambda x,r:((x<<r)|(x>>(64-r)))&M
def xxh64(b):
    n=len(b);i=0;rd=lambda a,v:rl((a+v*P2)&M,31)*P1&M
    if n>=32:
        v=[(P1+P2)&M,P2,0,-P1&M]
        while i<=n-32:
            for k in range(4): v[k]=rd(v[k],int.from_bytes(b[i+8*k:i+8*k+8],'little'))
            i+=32
        h=(rl(v[0],1)+rl(v[1],7)+rl(v[2],12)+rl(v[3],18))&M
        for k in range(4): h=((h^rd(0,v[k]))*P1+P4)&M
    else: h=P5
    h=(h+n)&M
    while i+8<=n: h=(rl(h^rd(0,int.from_bytes(b[i:i+8],'little')),27)*P1+P4)&M;i+=8
    if i+4<=n: h=(rl(h^(int.from_bytes(b[i:i+4],'little')*P1&M),23)*P2+P3)&M;i+=4
    while i<n: h=rl(h^(b[i]*P5&M),11)*P1&M;i+=1
    h=(h^h>>33)*P2&M;h=(h^h>>29)*P3&M;return h^h>>32
assert xxh64(b'')==0xEF46DB3751D8E999 and xxh64(b'abc')==0x44BC2CF5AD770999
# what the Wii's button does in the port -> the button that does it: handheld, separate Joy-Cons with motion, controller (settings_overlay.cpp's lists)
A=('east',)*3;B=('south',)*3;Z=('lt',)*3;CB=('west',)*3;MISSILE=('rightshoulder',)*3;VISOR=('dpad_left','dpad_left','north');HYPER=('dpad_right','start','start')
MAP=('dpad_up',)*3;HINT=('dpad_down','leftstick','leftstick');SHAKE=('leftstick+rightstick',None,'leftstick+rightstick');SPRING=('north',None,'north')
st=lambda d:('stick_l'+d,)*3
if FE: VISOR=('dpad_left',)*3;HYPER=('dpad_right',)*3;MAP=('leftshoulder',)*3;HINT=('start',)*3
# texture: (action, look): '' plain, 'o' with the ring of the pulsing ones, '-' dimmed (the resting half of a blinking pair)
USE={'AB07101E7F8CF492':(A,''),'E5EFD69CE37A4114':(A,'o'),'E15BA218BC67C381':(A,''),'63F53BA4C0593E31':(A,''),'D3DD8DFE01CE7F64':(A,''),'A7305B7AF55FEABD':(A,''),'B77306E6E5F82047':(A,''),
 '5FC17B1F30BAA7AE':(B,''),'9A5C38F61C32950A':(B,''),'9FE6B499DEA8423B':(B,''),'A2A56525024614BD':(B,''),'24B5F6C9AECE3A43':(B,''),'C3DF8319464996A9':(B,''),'E9C3723FAD4FEC8E':(B,''),
 'E5A8DFED24B2F64B':(Z,''),'5FA0456E0433D828':(CB,''),
 '9C1864E4963C9195':(VISOR,''),'67E306E5055AD34F':(VISOR,''),'4C5A8D95481854CC':(VISOR,''),'5415ADA94E936D66':(VISOR,''),
 '2773B4F8A4344C9F':(HYPER,''),'CE6469FE7E203475':(HYPER,''),'86C75362426B6BF1':(HYPER,''),'31F4B662074F9A26':(HYPER,''),
 '8C8369B90A73AA2A':(MAP,''),'6D1D065D232A4865':(MAP,'o'),'9011BFF186CE04ED':(HINT,''),
 '1F1348CC4AB1F639':(MISSILE,'-'),'508E395D70AD8A3C':(MISSILE,''),
 'E2FA972549E5A08C':(st(''),''),'FC02572963E5C9D5':(st('_up'),''),'9AC06E2A6558139F':(st('_down'),''),'1B24D85F3E2C5759':(st('_left'),''),'DACF5ED82C5C4CC9':(st('_right'),''),
 '1562F365C77B34B3':(Z,'-'),'0CED48F7A78B5071':(Z,''),'AB5CD44647D26E30':(Z,'-'),'851333195E74A9EF':(Z,''),
 '661FBC3005BE8218':(CB,'-'),'33A1A2BF228E293A':(CB,''),'3FC6C1336CD0029A':(CB,'-'),'46ABB3A4E896D48A':(CB,''),
 '51C4940001A7D7CD':(SHAKE,'-'),'D8BC216277903B1E':(SHAKE,''),
 '414A28AFE28E4191':(SPRING,'-'),'C5D4250D1FD07894':(SPRING,''),'B0FF8F3C2F57D703':(SPRING,''),'3CA6BBEC10614FB6':(SPRING,'-'),'C3CBFE3F4B392FE2':(SPRING,''),'42580F4CDE41D440':(SPRING,'')}
if FE:
    UP=('dpad_up',)*3;USE.update({'1BBAADC0DFC5D6F4':(A,''),'A6DBCA0FAD3F73C5':(UP,''),'1F1348CC4AB1F639':(UP,'-')});USE={k:v for k,v in USE.items() if int(k,16) in T}
def art(n):
    w,h,im=dds('switch_'+n);ys=[y for y in range(h) if any(c[3]>8 for c in im[y])];xs=[x for x in range(w) if any(im[y][x][3]>8 for y in range(h))]
    return [r[xs[0]:xs[-1]+1] for r in im[ys[0]:ys[-1]+1]]
def scale(im,w,h): # area average with premultiplied colour, 4x4 samples a pixel
    H,W=len(im),len(im[0]);out=[]
    for y in range(h):
        row=[]
        for x in range(w):
            s=[0,0,0,0]
            for j in range(4):
                fy=(y+(j+.5)/4)*H/h-.5;y0=int(max(0,min(H-1,fy)));y1=min(H-1,y0+1);ty=max(0,min(1,fy-y0))
                for i in range(4):
                    fx=(x+(i+.5)/4)*W/w-.5;x0=int(max(0,min(W-1,fx)));x1=min(W-1,x0+1);tx=max(0,min(1,fx-x0))
                    for (yy,xx,k) in ((y0,x0,(1-ty)*(1-tx)),(y0,x1,(1-ty)*tx),(y1,x0,ty*(1-tx)),(y1,x1,ty*tx)):
                        c=im[yy][xx];a=c[3]*k/16
                        s[0]+=c[0]*a;s[1]+=c[1]*a;s[2]+=c[2]*a;s[3]+=a
            row.append((s[0]/s[3],s[1]/s[3],s[2]/s[3],s[3]) if s[3]>.5 else (0,0,0,0))
        out.append(row)
    return out
pool={};blob=bytearray();rows=[]
for rid,(act,look) in USE.items():
    d=T[int(rid,16)];fm,w,h,mips,im=dec(d);opaque=fm in(7,10)
    vis=[(x,y) for y in range(h) for x in range(w) if (max(im[y][x][:3])>40 if opaque else im[y][x][3]>40)]
    x0,x1=min(v[0] for v in vis),max(v[0] for v in vis)+1;y0,y1=min(v[1] for v in vis),max(v[1] for v in vis)+1
    base={0:w*h//2,1:w*h,2:w*h,3:w*h*2,7:w*h*2,8:w*h*2,9:w*h*4,10:w*h//2}[fm];gx={7:4,8:5,9:6,10:14}[fm]
    key=xxh64(bytes(d[12:12+base]));k=2 if max(w,h)<=64 else 1;at=[]
    for n in act:
        if n is None: at.append(-1);continue
        q=(n,look,w,h,x0,x1,y0,y1,opaque)
        if q not in pool:
            CW,CH=w*k,h*k;cv=[[(0,0,0,0)]*CW for _ in range(CH)];parts=n.split('+');bw,bh=(x1-x0)*k,(y1-y0)*k
            if w>=128: bw,bh=min(bw,int(bw*.8)),min(bh,int(bh*.72))
            cell=bw//len(parts)
            for i,p in enumerate(parts):
                src=art(p);H,W=len(src),len(src[0]);f=min(cell*(.8 if look=='o' else 1)/W,bh*(.8 if look=='o' else 1)/H);iw,ih=max(1,round(W*f)),max(1,round(H*f));s=scale(src,iw,ih)
                ox=x0*k+((x1-x0)*k-bw)//2+cell*i+(cell-iw)//2;oy=y0*k+((y1-y0)*k-ih)//2
                for y in range(ih):
                    for x in range(iw):
                        if 0<=ox+x<CW and 0<=oy+y<CH: cv[oy+y][ox+x]=s[y][x]
            if look=='o': # an orange ring
                cx,cy,r=(x0+x1)*k/2,(y0+y1)*k/2,min(bw,bh)/2
                for y in range(CH):
                    for x in range(CW):
                        e=((x+.5-cx)**2+(y+.5-cy)**2)**.5;a=max(0,min(1,1.9-abs(e-(r-2))))
                        if a>0: cv[y][x]=(240,125,20,255*a)
            if look=='-': cv=[[(*c[:3],c[3]*.45) for c in r] for r in cv]
            if opaque: cv=[[(c[0]*c[3]/255,c[1]*c[3]/255,c[2]*c[3]/255,255) for c in r] for r in cv]
            pool[q]=len(blob);blob+=b''.join(bytes(min(255,max(0,round(v))) for v in c) for r in cv for c in r)
        at.append(pool[q])
    rows.append(f'{{0x{key:016x}ull, {w}, {h}, {gx}, {w*k}, {h*k}, {{{at[0]}, {at[1]}, {at[2]}}}}}, // {rid}')
S='_fe' if FE else ''
open(O+f'icons{S}.bin','wb').write(blob);open(O+f'icons{S}.inc','w',newline='\n').write('// Written by make_icons.py: fingerprint, size and GX format of the disc\'s texture; size of ours; its place in icons.bin by layout (-1: the disc\'s)\n'+'\n'.join(rows)+'\n')
print(len(rows),'textures',len(pool),'pictures',len(blob)>>10,'KiB')
if __name__=='__main__':
    from btn_tex import png
    C=12;S=132;L=[(q,o) for q,o in pool.items()];R=(len(L)+C-1)//C;buf=[bytearray(b'\x50\x30\x60'*(C*S)) for _ in range(R*S)]
    for n,(q,o) in enumerate(L):
        w,h=q[2],q[3];k=2 if max(w,h)<=64 else 1;w*=k;h*=k
        for y in range(h):
            for x in range(w):
                c=blob[o+4*((h-1-y)*w+x):][:4];i=3*(n%C*S+x);Y=n//C*S+y
                for j in range(3): buf[Y][i+j]=(c[j]*c[3]+buf[Y][i+j]*(255-c[3]))//255
    png('D:/mptrilogy/tmp/icons.png',C*S,R*S,buf)
