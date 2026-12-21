# Which of our runtime/aurora sources compile for the Switch as they are? Takes sources, defines and include dirs from the PC build.
import re,os,collections,glob
R='D:/mp3recomp';B=R+'/tmp/p3build'
src=open(R+'/switch/gen_ninja.py').read();ns={}
exec(src[:src.index("W=R+'/wiicompiled'")],ns);base=ns['base']
t=open(B+'/build.ninja').read();n=collections.Counter()
o=[f'cxx = {R}/tools/llvm-mingw/bin/clang++.exe',f'cc = {R}/tools/llvm-mingw/bin/clang.exe',
 'rule cxx','  command = $cxx '+base+' -std=gnu++20 -O2 -fno-strict-aliasing -fno-fast-math -ffp-contract=off -w -ferror-limit=6 $d $i -MD -MF $out.d -c $in -o $out','  depfile = $out.d','  deps = gcc',
 'rule cc','  command = $cc '+base.replace('-stdlib=libstdc++','')+' -O2 -w -ferror-limit=6 $d $i -MD -MF $out.d -c $in -o $out','  depfile = $out.d','  deps = gcc']
objs=[]
def items():
  for m in re.finditer(r'^build (\S+\.obj): (C|CXX)_COMPILER\S* (\S+)(.*?)\n((?:  .*\n)+)',t,re.M):
    out,lang,s,_,body=m.groups();s=s.replace('$:',':')
    if 'Unity/' in s:
        f=s if ':' in s else B+'/'+s
        for k,x in enumerate(re.findall(r'#include "([^"]+)"',open(f).read())): yield out[:-4]+'/'+os.path.basename(x)+'.obj',lang,x,_,body
    else: yield out,lang,s,_,body
for out,lang,s,_,body in items():
    if 'p3shards' in s or 'cryptopp' in s or not re.search(r'wiicompiled/(runtime|aurora-main|projects)',s): continue
    if 'cmake_pch' in s or '/tests/' in s: n['skip']+=1;print('skip',s[-70:]);continue
    v=dict(re.findall(r'  (\w+) = (.*)',body))
    d=' '.join(x for x in v.get('DEFINES','').split() if not re.search(r'WIN32|_WIN|WINVER|NTDDI|MINGW|D3D|VULKAN',x))
    i=re.sub(r'-isystem (\S+)',r'-isystem \1',v.get('INCLUDES',''))
    if s.endswith('runtime/src/memory.cpp'): rt=(d,i)
    ob='o/'+re.sub(r'[^\w./-]','_',out.replace('$:',''))[:150].replace('.obj','.o');objs.append(ob)
    o+=[f'build {ob}: {'cc' if lang=='C' else 'cxx'} {s.replace(':','$:')}',f'  d = {d} -DAURORA_PLATFORM_SWITCH=1',f'  i = {i}'.replace('-I_deps',f'-I{B}/_deps')]
    n[re.search(r'wiicompiled/(\w+)|_deps/(\w+)',s)[0]]+=1
for f in glob.glob(R+'/wiicompiled/runtime/src/switch/*.c*'):
    ob='o/switch/'+os.path.basename(f)+'.o';f=f.replace('\\','/');objs.append(ob)
    o+=[f"build {ob}: {'cc' if f.endswith('.c') else 'cxx'} {f.replace(':','$:')}",f'  d = {rt[0]}',f'  i = {rt[1]}']
o.append('default '+' '.join(objs));open(R+'/tmp/nxrt/build.ninja','w',newline='\n').write('\n'.join(o)+'\n');print(n)
