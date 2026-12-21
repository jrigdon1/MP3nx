// hitch <pid> <seconds> <out> <rva of the frame counter> <ms>: waits for frames that take longer than <ms> and samples the
// busiest threads, with the return addresses on their stacks, until the next frame. Read by hitch.py.
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <algorithm>
struct T{DWORD id;HANDLE h;ULONGLONG t0,d;};
static ULONGLONG cpu(HANDLE h){FILETIME a,b,k,u;GetThreadTimes(h,&a,&b,&k,&u);return ((ULONGLONG(k.dwHighDateTime)<<32)+k.dwLowDateTime)+((ULONGLONG(u.dwHighDateTime)<<32)+u.dwLowDateTime);}
static double now(){LARGE_INTEGER a,f;QueryPerformanceCounter(&a);QueryPerformanceFrequency(&f);return 1000.0*a.QuadPart/f.QuadPart;}
int main(int c,char**v){DWORD pid=atoi(v[1]);double sec=atof(v[2]);FILE*f=fopen(v[3],"w");ULONGLONG rva=strtoull(v[4],0,16);double lim=atof(v[5]);
 HANDLE p=OpenProcess(PROCESS_ALL_ACCESS,0,pid);HMODULE m;DWORD n;if(!p||!EnumProcessModules(p,&m,sizeof m,&n))return 1;MODULEINFO mi;GetModuleInformation(p,m,&mi,sizeof mi);
 ULONGLONG base=(ULONGLONG)mi.lpBaseOfDll;std::vector<T> ts;int known=0;timeBeginPeriod(1);
 int last=-1;double t0=now(),at=t0,lastScan=0;int k=0;bool in=false;
 auto scan=[&]{for(auto&t:ts)CloseHandle(t.h);ts.clear();HANDLE s=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);THREADENTRY32 e{sizeof e};
  for(BOOL ok=Thread32First(s,&e);ok;ok=Thread32Next(s,&e))if(e.th32OwnerProcessID==pid){HANDLE h=OpenThread(THREAD_ALL_ACCESS,0,e.th32ThreadID);if(h)ts.push_back({e.th32ThreadID,h,cpu(h),0});}
  CloseHandle(s);Sleep(300);for(auto&t:ts)t.d=cpu(t.h)-t.t0;std::sort(ts.begin(),ts.end(),[](auto&a,auto&b){return a.d>b.d;});while(ts.size()>6){CloseHandle(ts.back().h);ts.pop_back();}
  for(auto&t:ts){PWSTR w=0;GetThreadDescription(t.h,&w);fprintf(f,"T %lu %.1f %ls\n",t.id,t.d/1e4,w?w:L"");}};
 static ULONGLONG st[512];
 while(now()-t0<sec*1000){
  int cnt;SIZE_T got;if(!ReadProcessMemory(p,(void*)(base+rva),&cnt,4,&got))break;
  if(cnt!=last){double x=now();if(in){fprintf(f,"E %.1f %d\n",x-at,cnt);fflush(f);in=false;}last=cnt;at=x;if(x-lastScan>15000){lastScan=x;scan();SIZE_T g;ReadProcessMemory(p,(void*)(base+rva),&last,4,&g);at=now();}}
  else if(now()-at>lim&&!ts.empty()){if(!in){in=true;fprintf(f,"B %.1f %d\n",(at-t0)/1000,cnt);}
   for(auto&t:ts){CONTEXT x;x.ContextFlags=CONTEXT_CONTROL;SuspendThread(t.h);SIZE_T g=0;bool ok=GetThreadContext(t.h,&x);if(ok)for(int b=4096;b>=512&&!g;b/=2)if(!ReadProcessMemory(p,(void*)x.Rsp,st,b,&g))g=0;ULONGLONG c0=cpu(t.h);ResumeThread(t.h);if(!ok)continue;
    ULONGLONG o=x.Rip-base;fprintf(f,"S %lu %llu %llx",t.id,c0/10000,o<mi.SizeOfImage?o:0ull);int q=0;for(size_t i=0;i<g/8&&q<24;i++){ULONGLONG a=st[i]-base;if(a<mi.SizeOfImage){fprintf(f," %llx",a);q++;}}fputc('\n',f);}}
  Sleep(1);}
 fclose(f);}
