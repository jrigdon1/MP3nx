# Writes tmp/nxrt/build.ninja: runtime, aurora, natives and third-party sources for the Switch. Takes sources, defines and include
# dirs from the PC build's build.ninja; what the Switch needs instead comes from switch/src, switch/sdlcfg and runtime/src/switch.
import re,os,sys,collections,glob,subprocess
G=sys.argv[1] # fe, mp1, mp2 or mp3; prime3: the standalone Prime 3
FOLDER='prime3' if G=='prime3' else 'primetrilogy'
OWN=' -DPRIME_FOLDER=\\"prime3\\" -DPRIME_STANDALONE -DPRIME_VERSION=\\"'+open('D:/mptrilogy/switch/version_prime3.txt').read().strip()+'\\"' if G=='prime3' else ''
BUILD=open('D:/mptrilogy/switch/build'+('_prime3' if G=='prime3' else '')+'.txt').read().strip()
R='D:/mp3recomp' # tools and libraries of the Prime 3 port, read only
T='D:/mptrilogy';B=f'{T}/tmp/build_{G}';SUF=os.environ.get('NXSUF','');N=f'{T}/tmp/nxrt_{G}{SUF}';os.makedirs(N,exist_ok=True)
src=open(T+'/switch/gen_ninja.py').read();ns={}
exec(src[:src.index("T='D:/mptrilogy'")],ns);base=ns['base']
t=open(B+'/build.ninja').read();n=collections.Counter()
o=[f'cxx = {R}/tools/llvm-mingw/bin/clang++.exe',f'cc = {R}/tools/llvm-mingw/bin/clang.exe',
 'rule cxx','  command = $cxx '+base+' -std=gnu++20 -O2 -fno-strict-aliasing -fno-fast-math -ffp-contract=off -w -ferror-limit=6 $d $i -MD -MF $out.d -c $in -o $out','  depfile = $out.d','  deps = gcc',
 'rule cc','  command = $cc '+base.replace('-stdlib=libstdc++','')+' -O2 -w -ferror-limit=6 $d $i -MD -MF $out.d -c $in -o $out','  depfile = $out.d','  deps = gcc']
PROF=os.environ.get('PGO','') # recording for our own code, runtime and aurora (switch/pgo_all.py, pgo_fit.py)
if PROF: o[3]=o[3].replace(' -w ',f' -w -fprofile-instr-use={PROF} ',1);assert 'instr-use' in o[3]
objs=[]
# The pinned Dawn (switch/dawn_config.sh) in place of the PC's prebuilt one, and the folder of the deko3d layer
DW=R+'/KartPadNX/ref/dawn';DWI=f'-isystem {R}/tmp/nxdawn/gen/include -isystem {DW}/include -I{T}/switch/deko'
# x86 code, desktop-only parts, and what the real Dawn would bring along
SKIP=re.compile(r'/src/switch/|_simd\.cpp$|_avx\.cpp$|_sse\.cpp$|_asm|masm|/x86/|/intel/|/powerpc/|/test|bench\d?\.cpp|validat|rdrand|rdseed|padlkrng|/arch/(?!generic|arm)|failure_signal_handler|examine_stack|poison\.cc$|TracyClient|fuzz|example|pngtest|minigzip|metalfx\.mm|aurora-main/lib/main\.cpp')
def items():
  for m in re.finditer(r'^build (\S+\.obj): (C|CXX)_COMPILER\S* (\S+)(.*?)\n((?:  .*\n)+)',t,re.M):
    out,lang,s,_,body=m.groups();s=s.replace('$:',':')
    if 'Unity/' in s:
        f=s if ':' in s else B+'/'+s
        for k,x in enumerate(re.findall(r'#include "([^"]+)"',open(f).read())): yield out[:-4]+'/'+os.path.basename(x)+'.obj',lang,x,_,body
    else: yield out,lang,s,_,body
for out,lang,s,_,body in items():
    if '/shards_' in s or not re.search(r'wiicompiled/(runtime|aurora-main|projects)|/gen_\w+/|_deps/(?!sdl|libusb)',s): continue
    if SKIP.search(s): continue
    if 'abseil-cpp-src' in s: continue # Dawn brings its own (one abseil for everything)
    if 'cmake_pch' in s or '/tests/' in s: n['skip']+=1;print('skip',s[-70:]);continue
    v=dict(re.findall(r'  (\w+) = (.*)',body))
    d=' '.join(x for x in v.get('DEFINES','').split() if not re.search(r'WIN32|_WIN|WINVER|NTDDI|MINGW|D3D|VULKAN|TRACY|PNG_DLL|DLL_EXPORT|_shared_EXPORTS|SQLITE_|^-DX86_|HAVE_CPUID|ZLIB_DLL',x))
    if 'sqlite3' in s: d+=' -DSQLITE_OMIT_WAL -DSQLITE_MAX_MMAP_SIZE=0 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_THREADSAFE=1 -DSQLITE_DQS=0'
    if 'png-src' in s: d+=' -DPNG_DLL_EXPORT= -DPNG_IMPEXP= -DPNG_ARM_NEON_OPT=0'
    if 'time_zone_libc' in s: d+=' -D__TM_GMTOFF=tm_gmtoff -D__TM_ZONE=tm_zone'
    s=s.replace('builds/windows/ftsystem.c','src/base/ftsystem.c')
    i=re.sub(r'-isystem (\S+)',r'-isystem \1',v.get('INCLUDES',''))
    if s.endswith('runtime/src/memory.cpp'): rt=(d,i)
    ob='o/'+re.sub(r'[^\w./-]','_',out.replace('$:',''))[:150].replace('.obj','.o');objs.append(ob)
    o+=[f'build {ob}: {'cc' if lang=='C' else 'cxx'} {s.replace(':','$:')}',f'  d = {d} -DAURORA_PLATFORM_SWITCH=1'+(OWN if 'wiicompiled' in s else '')+(f' -DRECOMP_GAME_NAME=\\"{G}\\"' if 'trilogy_handover' in s else '')+(' -DAURORA_GFX_DEKO3D=1' if 'wiicompiled' in s or '/gen_' in s else ''),f'  i = {i}'.replace('-I_deps',f'-I{B}/_deps').replace(B+'/_deps/abseil-cpp-src',DW+'/third_party/abseil-cpp').replace('D$:/mptrilogy/tmp/build_'+G+'/_deps/abseil-cpp-src',DW+'/third_party/abseil-cpp')]
    n[re.search(r'wiicompiled/(\w+)|_deps/(\w+)|/gen_',s)[0]]+=1
ob='o/generated_blobs.o';objs.append(ob) # .incbin of the game's data
W=f'{T}/tmp/gen_{G}';blob=open(W+'/data_sections_init_blobs.S').read().replace('.section .rdata,"dr"','.section .rodata,"a"')
if not os.path.exists(N+'/blobs.S') or open(N+'/blobs.S').read()!=blob: open(N+'/blobs.S','w',newline='\n').write(blob)
o+=[f"build {ob}: cc {N.replace(':','$:')}/blobs.S",'  d = ',f'  i = -I{W}']
for f in glob.glob(T+'/wiicompiled/runtime/src/switch/*.[cS]*'):
    ob='o/switch/'+os.path.basename(f)+'.o';f=f.replace('\\','/');objs.append(ob)
    o+=[f"build {ob}: {'cxx' if f.endswith('.cpp') else 'cc'} {f.replace(':','$:')}",f'  d = {rt[0]}{OWN}',f'  i = {rt[1]}']
SDL=B+'/_deps/sdl-src'
for f in glob.glob(SDL+'/src/**/*.c',recursive=True):
    f=f.replace('\\','/')
    if re.search(r'/(windows|cocoa|android|haiku|emscripten|ios|uikit|gdk|wingdk|ngage|n3ds|ps2|psp|vita|riscos|apple|darwin|linux|freebsd|openbsd|netbsd|bsd|libusb|hidapi|vulkan|wayland|x11|kmsdrm|xbox|openvr|steam|virtual|gpu|main|test|macos|qnx|directsound|wasapi|dos)/|tray/unix|thread/generic|SDL_gtk|SDL_dbus|SDL_ibus|SDL_fcitx|SDL_udev|SDL_ime|SDL_evdev',f): continue
    ob='o/sdl/'+f[len(SDL)+5:].replace('/','_')+'.o';objs.append(ob)
    o+=[f'build {ob}: cc {f.replace(":","$:")}','  d = -DSDL_PLATFORM_PRIVATE -DSDL_PLATFORM_PRIVATE_NAME=\\"Switch\\" -include sdl_switch.h -DSDL_STATIC_LIB -DHAVE_PTHREAD_H',f'  i = -I{T}/switch/sdlcfg -I{SDL}/include -I{SDL}/include/build_config -I{SDL}/src']
for f in glob.glob(T+'/switch/src/*.c*'):
    f=f.replace('\\','/');ob='o/switch/'+os.path.basename(f)+'.o';objs.append(ob)
    o+=[f"build {ob}: {'cc' if f.endswith('.c') else 'cxx'} {f.replace(':','$:')}",f'  d = -DPRIME_PROGRAM=\\"{G}\\" -DPRIME_BUILD=\\"{BUILD}\\"{OWN}',f'  i = -I{B}/_deps/dawn_prebuilt-src/include -I{B}/_deps/tracy-src/public -I{B}/_deps/zlib-build']
# The picture: switch/deko (deko3d under the WebGPU calls), uam (GLSL to GPU code) and the layer's own small shaders
DK=T+'/switch/deko';U=R+'/KartPadNX/switch/uam';DD=N+'/dksh';os.makedirs(DD,exist_ok=True)
for g in sorted(glob.glob(DK+'/shaders/*.glsl')):
    k=os.path.basename(g)[:-5];b=f'{DD}/{k}.dksh';h=f'{DD}/{k}_dksh.h'
    if os.path.exists(h) and os.path.getmtime(h)>os.path.getmtime(g): continue
    subprocess.run(['C:/devkitPro/tools/bin/uam.exe','-s','vert' if k.endswith('_vsh') else 'frag','-o',b,g],check=True);x=open(b,'rb').read()
    open(h,'w').write(f'#pragma once\n#include <cstddef>\nalignas(16) inline constexpr unsigned char {k}_dksh[] = {{{",".join(map(str,x))}}};\ninline constexpr size_t {k}_dksh_size = {len(x)};\n')
Z=f'-I{B}/_deps/zlib-src -I{B}/_deps/zlib-build -I{B}/_deps/xxhash-src'
for k in 'device memory descriptors pattern shader_cache shaders shader_translate dksh_file aurora/dk_objects backend_objects backend_pipelines backend_commands backend_present'.split():
    ob='o/deko/'+os.path.basename(k)+'.o';objs.append(ob)
    o+=[f"build {ob}: cxx {DK.replace(':','$:')}/{k}.cpp",f'  d = -DCOS_SWITCH_NRO_DIR=\\"/switch/{FOLDER}\\" -DCOS_SWITCH_DATA_DIR=\\"sdmc:/switch/{FOLDER}\\"{OWN}',f'  i = -I{DK}/aurora -I{U} -I{DD} {DWI} -I{DW} -I{R}/tmp/nxdawn/gen -I{DW}/third_party/abseil-cpp {Z}']
M=U+'/mesa-imported';GE=U+'/generated'
us=[U+'/source/'+x for x in 'compiler_iface.cpp glsl_frontend.cpp mini-os.c tgsi_support.cpp'.split()]+[U+'/uam_api.cpp',M+'/glsl/glcpp/pp.c']+[GE+'/glsl/'+x for x in 'glsl_parser.cpp glsl_lexer.cpp glcpp/glcpp-parse.c glcpp/glcpp-lex.c'.split()]
for sub in 'codegen tgsi util cso_cache glsl compiler program state_tracker main'.split():
    for m in re.findall(r'files\(([^)]*)\)',open(f'{M}/{sub}/meson.build').read()): us+=[f'{M}/{sub}/{x}' for x in re.findall(r"'([^']+)'",m)]
for f in us:
    ob='o/uam/'+f[len(U)+1:].replace('/','_')+'.o';objs.append(ob);c=f.endswith('.c')
    o+=[f"build {ob}: {'cc' if c else 'cxx'} {f.replace(':','$:')}",f'  d = -std={"gnu99" if c else "gnu++11"} -DPACKAGE_STRING=\\""uam 1.1.0"\\" -DDESKTOP -D_USE_MATH_DEFINES -DHAVE_POSIX_MEMALIGN -DNDEBUG -DUAM_PHASE_TIMING',f'  i = -I{U} -I{U}/source -I{M} -I{GE} -I{GE}/glsl -I{GE}/glsl/glcpp']
o=[x.replace(f'-isystem {B}/_deps/dawn_prebuilt-src/include',DWI).replace(f'-I{B}/_deps/dawn_prebuilt-src/include',DWI) for x in o]
# zlib-ng was set up for the PC's processor: use its plain C functions, three of which that set-up leaves out
o=[x+' -DWITH_ALL_FALLBACKS' if x.startswith('  d =') and 'ZLIB_COMPAT' in x else x for x in o]
for k in 'chunkset_c compare256_c slide_hash_c'.split():
    ob=f'o/zlib_{k}.o';objs.append(ob)
    o+=[f"build {ob}: cc {B.replace(':','$:')}/_deps/zlib-src/arch/generic/{k}.c",'  d = -DHAVE_ATTRIBUTE_ALIGNED -DHAVE_BUILTIN_ASSUME_ALIGNED -DHAVE_BUILTIN_CTZ -DHAVE_BUILTIN_CTZLL -DHAVE_VISIBILITY_HIDDEN -DWITH_GZFILEOP -DWITH_OPTIM -DZLIB_COMPAT -DWITH_ALL_FALLBACKS',f'  i = {Z}']
open(N+'/objs.txt','w').write('\n'.join(objs))
o.append('default '+' '.join(objs));open(N+'/build.ninja','w',newline='\n').write('\n'.join(o)+'\n');print(n)
