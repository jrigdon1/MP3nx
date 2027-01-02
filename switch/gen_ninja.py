# Writes tmp/nxbuild/build.ninja: Prime 3's translated shards for the Switch, with KartPadNX's flags
# (switch/cmake/SwitchClang.cmake and FullApp.cmake there). No download, no Docker: our own clang + devkitA64's sysroot.
import glob,os,sys
R='D:/mp3recomp';DK='C:/devkitPro';A=DK+'/devkitA64/aarch64-none-elf'
cfg=[d for d in glob.glob(A+'/include/c++/*/aarch64-none-elf') if os.path.exists(d+'/bits/c++config.h')][0].replace('\\','/')
base=(f'--target=aarch64-none-elf --sysroot={A} -stdlib=libstdc++ --gcc-toolchain={DK}/devkitA64 '
 '-mcpu=cortex-a57+crc+crypto -ftls-model=local-exec -ffunction-sections -fdata-sections -D__SWITCH__=1 -D_GNU_SOURCE '
 f'-D_DEFAULT_SOURCE -Wno-multichar -Wno-multilib-not-found -I{cfg} -fPIE -fdirect-access-external-data')
base+=f' -isystem {DK}/libnx/include'
shard=('-std=gnu++20 -O3 -fno-strict-aliasing -fno-fast-math -ffp-contract=off -fno-math-errno -fomit-frame-pointer '
 '-fno-unwind-tables -fno-asynchronous-unwind-tables -fno-slp-vectorize -w -pipe '
 '-DMKW_TRANSLATED_GUEST_REGION=0 -DNOMINMAX -DRECOMP_GAME_PRIME3 -DRECOMP_TRILOGY -DTARGET_PC')
if sys.argv[1:2]==['prime3']: shard=shard.replace(' -DRECOMP_TRILOGY','') # the standalone Prime 3
prof='D:/mptrilogy/tmp/pgo/'+(sys.argv[1] if len(sys.argv)>1 else '')+'.profdata' # recording of real play (switch/pgo_pc.py, pgo_play.sh, pgo_rename.py)
SUF=os.environ.get('NXSUF','') # a second build beside the usual one
prof=os.environ.get('PGO',prof) # another recording
if os.path.exists(prof) and not os.environ.get('NOPGO'): shard+=f' -fprofile-instr-use={prof}'
T='D:/mptrilogy';G=sys.argv[1] if len(sys.argv)>1 else 'mp1'
W=T+'/wiicompiled'
inc=f'-I{W}/projects/{G}/include -I{T}/tmp/inc_{G} -I{W}/runtime/include -I{W}/runtime/src -I{W} -I{W}/aurora-main/include'
o=[f'cxx = {R}/tools/llvm-mingw/bin/clang++.exe',
 'rule shard','  command = $cxx '+base+' '+shard+' '+inc+' -MD -MF $out.d -c $in -o $out','  depfile = $out.d','  deps = gcc','  description = $in']
esc=lambda p:p.replace('\\','/').replace(':','$:')
objs=[]
for d in ('base_common','base_dispatch','base_registration'):
    for c in sorted(glob.glob(f'{T}/tmp/shards_{G}/{d}/*.cpp')):
        obj=f'{d}/{os.path.basename(c)[:-4]}.o';objs.append(obj);o.append(f'build {obj}: shard {esc(c)}'+(f' | {esc(prof)}' if 'instr-use' in shard else ''))
o.append('build shards: phony '+' '.join(objs));o.append('default shards')
os.makedirs(f'{T}/tmp/nxbuild_{G}{SUF}',exist_ok=True)
open(f'{T}/tmp/nxbuild_{G}{SUF}/build.ninja','w',newline='\n').write('\n'.join(o)+'\n');print(len(objs),'files')
