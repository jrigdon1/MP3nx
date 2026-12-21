// pcsample <pid> <seconds> <out>: samples the instruction pointer of the busiest threads of a process, as offsets
// from the image base. "thread cpu-ms name" lines, then "S thread offset" lines. Read by pcsample.py.
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <algorithm>
struct T{DWORD id;HANDLE h;ULONGLONG t0,d;std::vector<ULONGLONG> ip;};
static ULONGLONG cpu(HANDLE h){FILETIME a,b,k,u;GetThreadTimes(h,&a,&b,&k,&u);return ((ULONGLONG(k.dwHighDateTime)<<32)+k.dwLowDateTime)+((ULONGLONG(u.dwHighDateTime)<<32)+u.dwLowDateTime);}
int main(int c,char**v){DWORD pid=atoi(v[1]);double sec=atof(v[2]);FILE*f=fopen(v[3],"w");
 HANDLE p=OpenProcess(PROCESS_ALL_ACCESS,0,pid);HMODULE m;DWORD n;if(!p||!EnumProcessModules(p,&m,sizeof m,&n))return 1;MODULEINFO mi;GetModuleInformation(p,m,&mi,sizeof mi);
 std::vector<T> ts;HANDLE s=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);THREADENTRY32 e{sizeof e};
 for(BOOL ok=Thread32First(s,&e);ok;ok=Thread32Next(s,&e))if(e.th32OwnerProcessID==pid){HANDLE h=OpenThread(THREAD_ALL_ACCESS,0,e.th32ThreadID);if(h)ts.push_back({e.th32ThreadID,h,cpu(h),0,{}});}
 Sleep(1000);for(auto&t:ts)t.d=cpu(t.h)-t.t0;std::sort(ts.begin(),ts.end(),[](auto&a,auto&b){return a.d>b.d;});if(ts.size()>5)ts.resize(5);
 for(auto&t:ts){PWSTR w=0;GetThreadDescription(t.h,&w);fprintf(f,"T %lu %.1f %ls\n",t.id,t.d/1e4,w?w:L"");}
 timeBeginPeriod(1);DWORD end=GetTickCount()+DWORD(sec*1000);while(GetTickCount()<end){for(auto&t:ts){CONTEXT x;x.ContextFlags=CONTEXT_CONTROL;ULONGLONG a=cpu(t.h);SuspendThread(t.h);if(GetThreadContext(t.h,&x))t.ip.push_back(x.Rip);ResumeThread(t.h);}Sleep(1);}
 for(auto&t:ts)for(auto i:t.ip){ULONGLONG o=i-(ULONGLONG)mi.lpBaseOfDll;fprintf(f,"S %lu %llx\n",t.id,o<mi.SizeOfImage?o:0ull);}fclose(f);}
