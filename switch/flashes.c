// flashes.exe <pid> <out folder> <from s> <to s>: records the window of a running game (320x180), then lists frames unlike
// both the frame before and the one after a flash while those two are alike. Saves the strongest, with their neighbours, as
// f_<second>.bmp, plus one picture a second as s_<second>.bmp.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#define PW 320
#define PH 180
static DWORD pid; static HWND hit; static RECT rc;
static int tell;
static BOOL CALLBACK cb(HWND h, LPARAM l){DWORD p;GetWindowThreadProcessId(h,&p);if(p!=pid||hit)return TRUE;RECT r;GetClientRect(h,&r);
 if(tell)printf("window %p visible %d minimised %d size %ldx%ld\n",(void*)h,IsWindowVisible(h),IsIconic(h),r.right,r.bottom);
 if(IsIconic(h)){ShowWindowAsync(h,SW_SHOWNOACTIVATE);SetWindowPos(h,HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_ASYNCWINDOWPOS);}
 else if(IsWindowVisible(h)&&r.right>300){hit=h;rc=r;}return TRUE;}
static double now(void){LARGE_INTEGER c,f;QueryPerformanceCounter(&c);QueryPerformanceFrequency(&f);return (double)c.QuadPart/f.QuadPart;}
static unsigned char **fr; static double *ts; static int n;
static double D(int a,int b){long s=0;int c=0;for(int y=12;y<PH-2;y+=3)for(int x=0;x<PW;x+=3){unsigned char*p=fr[a]+(y*PW+x)*4,*q=fr[b]+(y*PW+x)*4;for(int k=0;k<3;k++)s+=abs(p[k]-q[k]);c+=3;}return (double)s/c;}
static void save(const char*dir,const char*pre,int i){char p[300];sprintf(p,"%s/%s_%06.2f.bmp",dir,pre,ts[i]);FILE*f=fopen(p,"wb");BITMAPFILEHEADER h={0x4D42,54+PW*PH*4,0,0,54};BITMAPINFOHEADER b={40,PW,-PH,1,32,0,0,0,0,0,0};fwrite(&h,14,1,f);fwrite(&b,40,1,f);fwrite(fr[i],PW*PH*4,1,f);fclose(f);}
typedef struct{double s;int i,n;}Hit; static int cmp(const void*a,const void*b){double d=((Hit*)b)->s-((Hit*)a)->s;return d>0?1:d<0?-1:0;}
int main(int c,char**v){
 SetProcessDPIAware();pid=atoi(v[1]);double t0=atof(v[3]),t1=atof(v[4]),st=now();char cmd[300];CreateDirectoryA(v[2],0);
 sprintf(cmd,"%s/*.bmp",v[2]);WIN32_FIND_DATAA fd;HANDLE fh=FindFirstFileA(cmd,&fd);if(fh!=INVALID_HANDLE_VALUE){do{sprintf(cmd,"%s/%s",v[2],fd.cFileName);DeleteFileA(cmd);}while(FindNextFileA(fh,&fd));FindClose(fh);}
 Sleep((DWORD)(t0*1000));for(int i=0;i<250&&!hit;i++){tell=i==0||i==249;EnumWindows(cb,0);if(!hit)Sleep(100);}if(!hit){printf("no window\n");return 1;}
 HDC d=GetDC(hit),m=CreateCompatibleDC(d),sm=CreateCompatibleDC(d);HBITMAP B=CreateCompatibleBitmap(d,rc.right,rc.bottom);SelectObject(m,B);
 BITMAPINFO bi={{40,PW,-PH,1,32,0}};void*bits;HBITMAP S=CreateDIBSection(d,&bi,0,&bits,0,0);SelectObject(sm,S);SetStretchBltMode(sm,COLORONCOLOR);
 int cap=(int)((t1-t0)*62)+10;fr=malloc(cap*sizeof*fr);ts=malloc(cap*sizeof*ts);
 while(now()-st<t1&&n<cap&&IsWindow(hit)){if(!PrintWindow(hit,m,3))break;StretchBlt(sm,0,0,PW,PH,m,0,0,rc.right,rc.bottom,SRCCOPY);GdiFlush();
  if(n&&!memcmp((char*)bits+PW*48,fr[n-1]+PW*48,PW*(PH-12)*4)){Sleep(3);continue;}fr[n]=malloc(PW*PH*4);memcpy(fr[n],bits,PW*PH*4);ts[n++]=now()-st;}
 printf("%s: %d different pictures in %.0f s\n",v[2],n,t1-t0);
 Hit*h=malloc(sizeof(Hit)*(n+1));int k=0;
 for(int i=2;i<n-4;i++)for(int l=1;l<4;l++){double near_=D(i-1,i+l),a=D(i-1,i),b=D(i+l-1,i+l),f=a<b?a:b;if(f>2.5&&f>2.2*near_+1){h[k].s=f-near_;h[k].i=i;h[k++].n=l;break;}}
 qsort(h,k,sizeof*h,cmp);printf("  %d flashes\n",k);
 for(int j=0;j<k&&j<24;j++){printf("  at %.2f s, %d picture(s), strength %.1f\n",ts[h[j].i],h[j].n,h[j].s);if(j<10)for(int q=-1;q<2;q++)save(v[2],"f",h[j].i+q);}
 double s=0;for(int i=0;i<n;i++)if(ts[i]>=s){save(v[2],"s",i);s=ts[i]+1;}
 return 0;}
