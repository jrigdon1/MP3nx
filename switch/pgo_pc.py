# Writes tmp/pgo/build.ninja: the PC game with counters in the translated code (clang -fprofile-instr-generate).
# Everything else is taken from tmp/p3build as it is. The counts are per source construct, so the Switch build can use them.
import re,subprocess,os
R='D:/mp3recomp';P=R+'/tmp/p3build';W=R+'/tmp/pgo'
cmds=subprocess.run([R+'/tools/ninja/ninja.exe','-C',P,'-t','commands','WiiCompiled'],capture_output=True,text=True).stdout.splitlines()
o=['rule cc','  command = cmd /c cd /d '+P.replace('/','\\')+' && $cmd','  description = $out','rule link','  command = $cmd','  description = link']
esc=lambda p:p.replace(':','$:')
swap={};objs=[]
for c in cmds:
    m=re.search(r' -o (\S+/p3shards/(base_common|base_dispatch|base_registration)/(\S+?)\.cpp\.obj) ',c)
    if not m: continue
    out=f'{W}/{m[2]}/{m[3]}.obj'
    c=re.sub(r' -MD -MT \S+ -MF \S+','',c).replace(' -o '+m[1],' -fprofile-instr-generate -o '+out)
    c=c.replace(' -mllvm -hot-cold-split=true','')
# The precompiled header is marked as a system header, whose inline helpers would get no counters; and use the
    # Switch build's language version, so both see the same source.
    c=re.sub(r'-Winvalid-pch .*?cmake_pch\.hxx(\.pch)? -Xclang -include -Xclang \S+','',c).replace(' -std=gnu++17',' -std=gnu++20').replace(' -DNDEBUG','')
    swap[m[1]]=out;objs.append(out)
    o+=[f'build {esc(out)}: cc','  cmd = '+c.replace('$','$$')]
open(W+'/flush.cpp','w').write('''#include <thread>
#include <chrono>
extern "C" int __llvm_profile_write_file(void);
static const bool started=[]{std::thread([]{for(;;){std::this_thread::sleep_for(std::chrono::seconds(10));__llvm_profile_write_file();}}).detach();return true;}();
''')
CXX=R+'/tools/llvm-mingw/bin/x86_64-w64-mingw32-clang++.exe'
o+=[f'build {esc(W)}/flush.obj: cc',f'  cmd = {CXX} -std=gnu++17 -O2 -c {W}/flush.cpp -o {W}/flush.obj']
import json
j=json.loads(subprocess.run([R+'/tools/ninja/ninja.exe','-C',P,'-t','compdb','-x'],capture_output=True,text=True).stdout)
l=[e['command'] for e in j if e['output'].endswith('WiiCompiled.exe')][0] # ninja deletes the response file after the link
rsp=l[l.index('CMakeFiles/mkw' if 'CMakeFiles/mkw' in l else 'CMakeFiles'):l.index(' -o WiiCompiled.exe')];n=0
for a,b in swap.items():
    for f in(a,a.replace('/','\\'),a.replace('/','\\\\')):
        if f in rsp: rsp=rsp.replace(f,b);n+=1;break
# the rest sits in one library that holds nothing else
rest=[b for b in swap.values() if b not in rsp]
assert rsp.count(' libmkw_base_shared.a ')==1
names={l for l in subprocess.run([R+'/tools/llvm-mingw/bin/llvm-ar.exe','t',P+'/libmkw_base_shared.a'],capture_output=True,text=True).stdout.split()}
print('library members without a replacement:',names-{os.path.basename(b)[:-4]+'.cpp.obj' for b in rest})
rsp=rsp.replace(' libmkw_base_shared.a ',' '+' '.join(rest)+' ')
open(W+'/link.rsp','w').write(rsp+f' {W}/flush.obj')
exe=f'{W}/WiiCompiled.exe'
o+=[f'build {esc(exe)}: link {" ".join(map(esc,objs))} {esc(W)}/flush.obj',
    f'  cmd = cmd /c cd /d {P} && {CXX} -O3 -mwindows -fprofile-instr-generate --rsp-quoting=windows @{W}/link.rsp -o {exe}']
o.append('default '+esc(exe));open(W+'/build.ninja','w').write('\n'.join(o)+'\n')
print(len(objs),'objects,',n,'replaced in the link')
