# Links tmp/nxbuild (game code) + tmp/nxrt (everything else) into tmp/nxout/prime3.nro with lld, the way KartPadNX's
# aio/pipeline/nxtools.py does it (imported from the clone, GPL-3.0), against the installed devkitA64.
import glob,os,re,subprocess,sys
sys.path.insert(0,'D:/mp3recomp/KartPadNX/aio/pipeline');import nxtools
from pathlib import Path
GAME=sys.argv[1];SUF=os.environ.get('NXSUF','');T='D:/mptrilogy';NAME={'fe':'trilogy_menu','mp1':'prime1','mp2':'prime2','mp3':'prime3','prime3':'prime3'}[GAME];TITLE={'fe':'Metroid Prime: Trilogy','mp1':'Metroid Prime','mp2':'Metroid Prime 2: Echoes','mp3':'Metroid Prime 3: Corruption','prime3':'Metroid Prime 3: Corruption'}[GAME]
R='D:/mp3recomp';DK='C:/devkitPro';OUT=f'{T}/tmp/nxout_{GAME}{SUF}';os.makedirs(OUT,exist_ok=True)
LL=R+'/tools/llvm-mingw/bin'
v=os.path.basename(sorted(glob.glob(DK+'/devkitA64/lib/gcc/aarch64-none-elf/*'))[-1])
G=f'{DK}/devkitA64/lib/gcc/aarch64-none-elf/{v}/pic';C=f'{DK}/devkitA64/aarch64-none-elf/lib/pic'
nxtools.lld_linker_script(DK+'/libnx/switch.ld',OUT+'/switch.ld')
name=nxtools.module_name_object(NAME,OUT,LL+'/clang.exe')
game=sorted(glob.glob(f'{T}/tmp/nxbuild_{GAME}{SUF}'+'/base_*/*.o'));rt=[f'{T}/tmp/nxrt_{GAME}{SUF}/'+l for l in open(f'{T}/tmp/nxrt_{GAME}{SUF}/objs.txt').read().split()]
# Third-party code goes in as one archive, so only what is used is linked; our own objects all go in (registrations).
dep=[o for o in rt if re.search(r'/o/(_deps|sdl|uam)|sqlite3|cryptopp|zstd|xxhash',o)];own=[o for o in rt if o not in set(dep)]
lib=OUT+'/libdeps.a'
rsp=OUT+'/ar.rsp';same=os.path.exists(rsp) and open(rsp).read()=='\n'.join(dep)
if not same or not os.path.exists(lib) or any(os.path.getmtime(o)>os.path.getmtime(lib) for o in dep if os.path.exists(o)):
    if os.path.exists(lib): os.remove(lib)
    open(OUT+'/ar.rsp','w').write('\n'.join(dep));subprocess.run([LL+'/llvm-ar.exe','rcs',lib,'@'+OUT+'/ar.rsp'],check=True)
cmd=['-m','aarch64elf','-Bstatic','-T',OUT+'/switch.ld','-pie','--no-dynamic-linker','--gc-sections','-z','text','-z','now',
 '-z','pack-relative-relocs','--build-id=sha1','--undefined=main','--error-limit=0','-Map',OUT+f'/{NAME}.map',
 '--wrap=eventWait','--wrap=condvarWaitTimeout','--wrap=svcSleepThread','--wrap=threadCreate','--wrap=threadClose',*['--wrap='+x for x in 'nvMapCreate nvMapClose nvAddressSpaceCreate nvAddressSpaceClose nvGpuChannelCreate nvGpuChannelClose'.split()],'--wrap=pthread_create','--wrap=pthread_join','--wrap=exit','--wrap=abort','--wrap=malloc','--wrap=__malloc_lock','--wrap=free','--wrap=rename','--wrap=pthread_detach','--wrap=fchmod','--wrap=chmod',
 *['--wrap='+x for x in open(T+'/switch/deko/wrap-symbols.txt').read().split()],'--wrap=nvGpuChannelAppendEntry','--wrap=nvGpuChannelKickoff',
 G+'/crti.o',G+'/crtbegin.o',str(name),f'-L{DK}/libnx/lib',f'-L{G}',f'-L{C}',*game,*own,'--start-group',lib,*sorted(glob.glob(R+'/tmp/nxdawn/**/*.a',recursive=True)),'-ldeko3d','-lnx','-lstdc++','-lm','-lgcc','-lc','-lsysbase','--end-group',
 G+'/crtend.o',G+'/crtn.o','-o',OUT+f'/{NAME}.elf']
open(OUT+'/link.rsp','w').write('\n'.join(nxtools.quote_windows(c.replace('\\','/')) for c in cmd))
r=subprocess.run([LL+'/ld.lld.exe','--rsp-quoting=windows','@'+OUT+'/link.rsp'],capture_output=True,text=True)
open(OUT+'/link.log','w').write(r.stderr)
und=re.findall(r'undefined symbol: (.*)',r.stderr);other=[l for l in r.stderr.splitlines() if 'error:' in l and 'undefined symbol' not in l]
print('link exit',r.returncode,'| undefined',len(und),'| other errors',len(other))
for l in und[:90]: print('  U',l[:130])
for l in other[:15]: print('  E',l[:260])
if r.returncode: sys.exit(1)
nacp=OUT+f'/{NAME}.nacp';Path(nacp).write_bytes(nxtools.make_nacp(TITLE,'local build','0.1'))
icon=(R if GAME=='prime3' else T)+'/switch/icon.jpg'  # 256x256 baseline JPEG from the disc's opening.bnr (local only)
nxtools.elf2nro(OUT+f'/{NAME}.elf',OUT+f'/{NAME}.nro',icon=icon if os.path.exists(icon) else None,nacp=nacp)
print('nro',os.path.getsize(OUT+f'/{NAME}.nro')>>20,'MiB')
