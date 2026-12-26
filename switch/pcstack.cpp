// pcstack <pid> <seconds> <out>: call stacks of the busiest thread of a process (offsets from the image base, innermost
// first, one stack a line), unwound with the image's own tables, so they are exact. Read by pcstack.py.
#include <windows.h>
#include <dbghelp.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <cstdio>
#include <cstdlib>
#include <string>
static ULONGLONG Cpu(HANDLE h){FILETIME a,b,k,u;GetThreadTimes(h,&a,&b,&k,&u);return ((ULONGLONG(k.dwHighDateTime)<<32)+k.dwLowDateTime)+((ULONGLONG(u.dwHighDateTime)<<32)+u.dwLowDateTime);}
int main(int,char**v){
 DWORD pid=atoi(v[1]);double sec=atof(v[2]);HANDLE p=OpenProcess(PROCESS_ALL_ACCESS,0,pid);HMODULE m;DWORD n;MODULEINFO mi;
 if(!p||!EnumProcessModules(p,&m,sizeof m,&n))return 1;GetModuleInformation(p,m,&mi,sizeof mi);const ULONGLONG base=(ULONGLONG)mi.lpBaseOfDll;
 SymSetOptions(SYMOPT_DEFERRED_LOADS|SYMOPT_NO_PROMPTS);SymInitialize(p,nullptr,TRUE);
 struct T{HANDLE h;ULONGLONG t;};T t[256];int c=0;HANDLE s=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);THREADENTRY32 e{};e.dwSize=sizeof e;
 for(BOOL ok=Thread32First(s,&e);ok&&c<256;ok=Thread32Next(s,&e))if(e.th32OwnerProcessID==pid)if(HANDLE h=OpenThread(THREAD_ALL_ACCESS,0,e.th32ThreadID))t[c++]={h,Cpu(h)};
 Sleep(1000);int best=0;for(int i=0;i<c;++i){t[i].t=Cpu(t[i].h)-t[i].t;if(t[i].t>t[best].t)best=i;}
 HANDLE h=t[best].h;FILE*f=fopen(v[3],"w");PWSTR w=nullptr;GetThreadDescription(h,&w);fprintf(f,"# %ls %.1f ms in 1 s\n",w?w:L"",t[best].t/1e4);
 timeBeginPeriod(1);const DWORD start=GetTickCount(),end=start+DWORD(sec*1000);const ULONGLONG c0=Cpu(h);
 while(GetTickCount()<end){CONTEXT x;x.ContextFlags=CONTEXT_FULL;SuspendThread(h);if(GetThreadContext(h,&x)){
   STACKFRAME64 q{};q.AddrPC.Offset=x.Rip;q.AddrFrame.Offset=x.Rbp;q.AddrStack.Offset=x.Rsp;q.AddrPC.Mode=q.AddrFrame.Mode=q.AddrStack.Mode=AddrModeFlat;std::string l;char b[24];
   for(int d=0;d<90&&StackWalk64(IMAGE_FILE_MACHINE_AMD64,p,h,&q,&x,nullptr,SymFunctionTableAccess64,SymGetModuleBase64,nullptr)&&q.AddrPC.Offset;++d){const ULONGLONG o=q.AddrPC.Offset-base;snprintf(b,sizeof b,"%llx ",o<mi.SizeOfImage?o:0ull);l+=b;}
   ResumeThread(h);fprintf(f,"%s\n",l.c_str());}else ResumeThread(h);Sleep(1);}
 fprintf(f,"# cpu %.1f ms in %lu ms\n",(Cpu(h)-c0)/1e4,GetTickCount()-start);fclose(f);}
