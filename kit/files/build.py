# Prime 3 Switch builder: makes switch/prime3 for the SD card from the user's own Metroid Prime 3: Corruption disc
# (USA, RM3E01). Everything made from the disc is made here, on the user's PC, and stays here.
#   python kit/build.py "D:\path\to\Metroid Prime 3.iso" [--jobs N] [--keep-work]
# Steps are skipped when their result is already there, so a stopped build continues where it stopped.
import argparse, glob, hashlib, os, re, shutil, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__))).replace('\\', '/')
K = ROOT + '/kit'; T = ROOT + '/tools'; WORK = ROOT + '/work'; SD = ROOT + '/SD/switch/prime3'
DKP = (os.environ.get('DEVKITPRO') or 'C:/devkitPro').replace('\\', '/')
if not os.path.isdir(DKP + '/libnx'): DKP = 'C:/devkitPro'  # the installer's value is an msys path (/opt/devkitpro)
A = DKP + '/devkitA64/aarch64-none-elf'
CLANG = T + '/llvm/bin/clang.exe'; CLANGXX = T + '/llvm/bin/clang++.exe'
DOTNET = T + '/dotnet/dotnet.exe'; TRANSLATOR = T + '/translator/Translator.Cli.dll'
sys.path.insert(0, K + '/scripts'); import nxtools  # noqa: E402

GAME_ID = b'RM3E01'
MAP_SHA256 = '@MAP_SHA256@'  # the function map this build was made with (addresses only)

def say(msg): print(f'[{time.strftime("%H:%M:%S")}] {msg}', flush=True)
def fail(msg): print('\nERROR: ' + msg, flush=True); sys.exit(1)
def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()
def run(cmd, log, cwd=None):
    with open(log, 'w', encoding='utf-8', errors='replace') as f:
        r = subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT)
    if r.returncode:
        tail = open(log, encoding='utf-8', errors='replace').read()[-3000:]
        fail(f'{os.path.basename(str(cmd[0]))} failed (exit {r.returncode}); log: {log}\n{tail}')
def esc(p): return p.replace(':', '$:')

def extract(iso):
    disc = WORK + '/disc'
    if os.path.exists(disc + '/sys/main.dol') and os.path.exists(disc + '/.complete'):
        say('disc already extracted'); return disc
    if not iso: fail('give the path of your Metroid Prime 3: Corruption disc image (.iso, .wbfs, .rvz, ...)')
    if not os.path.exists(iso): fail('not found: ' + iso)
    if os.path.exists(disc): shutil.rmtree(disc)
    say('extracting the disc (4 GB, a few minutes)')
    run([T + '/nodtool.exe', 'extract', '-q', iso, disc], WORK + '/extract.log')
    boot = open(disc + '/sys/boot.bin', 'rb').read(6)
    if boot != GAME_ID:
        fail(f'this disc is {boot.decode(errors="replace")}; the builder needs Metroid Prime 3: Corruption (USA), '
             f'{GAME_ID.decode()}. Trilogy and PAL discs are not supported.')
    open(disc + '/.complete', 'w').close()
    return disc

def game_files(disc):
    g = WORK + '/game'
    os.makedirs(g + '/RSO', exist_ok=True)
    shutil.copy2(disc + '/sys/main.dol', g + '/main.dol')
    for f in glob.glob(disc + '/files/RSO/*') + glob.glob(disc + '/files/RSO/*/*'):
        if os.path.isfile(f): shutil.copy2(f, g + '/RSO/')
    ws = WORK + '/ws/projects/prime3'
    os.makedirs(ws, exist_ok=True)
    yml = open(K + '/project/recomp.yml.in').read().replace('@GAME@', g).replace('@GEN@', WORK + '/ws/generated')
    open(ws + '/recomp.yml', 'w', newline='\n').write(yml)
    for d in ('native', 'include'):
        if os.path.exists(ws + '/' + d): shutil.rmtree(ws + '/' + d)
        shutil.copytree(K + '/project/' + d, ws + '/' + d)
    m = g + '/MAP.txt'
    if not (os.path.exists(m) and sha256(m) == MAP_SHA256):
        say('finding the functions')
        py = sys.executable
        run([py, K + '/scripts/mkmap.py', g + '/main.dol', g + '/RSO/selfile.sel', m], WORK + '/map.log')
        with open(WORK + '/map.log', 'a') as f:
            r = subprocess.run([py, K + '/scripts/mkmap_rso.py', ws + '/recomp.yml', m], stdout=f, stderr=subprocess.STDOUT)
        if r.returncode: fail('function map failed; log: ' + WORK + '/map.log')
        if sha256(m) != MAP_SHA256:
            fail('the function map differs from the one this kit was made with: the disc is not the expected one.')
    return ws + '/recomp.yml'

def translate(yml):
    wsr = WORK + '/ws'; gen = wsr + '/generated'; shards = WORK + '/shards'
    if os.path.exists(shards + '/.complete'):
        say('game already translated'); return gen, shards
    tr = [DOTNET, TRANSLATOR]
    env_yml = 'projects/prime3/recomp.yml'
    say('translating the game data sections')
    run(tr + ['generate-data-init', '--project', env_yml], WORK + '/translate_data.log', cwd=wsr)
    say('translating the game program (about a minute)')
    run(tr + ['translate-recursive', '0x80006320', '--project', env_yml,
              '--output-metadata', gen + '/base_translation_output.json'], WORK + '/translate.log', cwd=wsr)
    if os.path.exists(shards): shutil.rmtree(shards)
    say('splitting it into files to compile')
    run(tr + ['emit-build-shards', '--project', env_yml, '--base-metadata', gen + '/base_translation_output.json',
              '--base-functions-dir', gen + '/functions', '--native-source-dir', 'projects/prime3/native',
              '--out', shards], WORK + '/shards.log', cwd=wsr)
    run([sys.executable, K + '/scripts/patch_shards.py', shards], WORK + '/patch_shards.log')
    open(shards + '/.complete', 'w').close()
    return gen, shards

def compile_game(gen, shards, jobs):
    cfg = glob.glob(A + '/include/c++/*/aarch64-none-elf')[0].replace('\\', '/')
    base = (f'--target=aarch64-none-elf --sysroot={A} -stdlib=libstdc++ --gcc-toolchain={DKP}/devkitA64 '
            '-mcpu=cortex-a57+crc+crypto -ftls-model=local-exec -ffunction-sections -fdata-sections -D__SWITCH__=1 '
            f'-D_GNU_SOURCE -D_DEFAULT_SOURCE -Wno-multichar -Wno-multilib-not-found -I{cfg} -fPIE '
            f'-fdirect-access-external-data -isystem {DKP}/libnx/include')
    S = K + '/src'; W = S + '/wiicompiled'
    shard = ('-std=gnu++20 -O3 -fno-strict-aliasing -fno-fast-math -ffp-contract=off -fno-math-errno '
             '-fomit-frame-pointer -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-slp-vectorize -w -pipe '
             '-DMKW_TRANSLATED_GUEST_REGION=0 -DNOMINMAX -DRECOMP_GAME_PRIME3 -DTARGET_PC')
    prof = K + '/switch.profdata'
    if os.path.exists(prof): shard += f' -fprofile-instr-use={prof} -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date'
    inc = f'-I{W}/runtime/include -I{W}/runtime/src -I{W} -I{W}/aurora-main/include -I{WORK}/ws'
    o = [f'cxx = {CLANGXX}', f'cc = {CLANG}',
         'rule shard', f'  command = $cxx {base} {shard} {inc} -MD -MF $out.d -c $in -o $out',
         '  depfile = $out.d', '  deps = gcc', '  description = $in',
         'rule cxx', f'  command = $cxx {base} -std=gnu++20 -O2 -fno-strict-aliasing -fno-fast-math -ffp-contract=off '
         '-w $d $i -MD -MF $out.d -c $in -o $out', '  depfile = $out.d', '  deps = gcc',
         'rule cc', f'  command = $cc {base} -O2 -w $d $i -c $in -o $out']
    objs = []
    for d in ('base_common', 'base_dispatch', 'base_registration'):
        for c in sorted(glob.glob(f'{shards}/{d}/*.cpp')):
            c = c.replace('\\', '/'); ob = f'o/{d}/{os.path.basename(c)[:-4]}.o'; objs.append(ob)
            o.append(f'build {ob}: shard {esc(c)}')
    if len(objs) < 50: fail(f'only {len(objs)} translated files; see {WORK}/shards.log')
    # the four engine files made from the game: same flags as the engine, paths into this kit
    def fix(s):
        s = s.replace('D:/mp3recomp/wiicompiled/generated', '\0G').replace('D$:/mp3recomp/wiicompiled/generated', '\0G')
        s = s.replace('D:/mp3recomp/', '\0S/').replace('D$:/mp3recomp/', '\0S/')
        return s.replace('\0G', gen).replace('\0S', S)
    blob = open(gen + '/data_sections_init_blobs.S').read().replace('.section .rdata,"dr"', '.section .rodata,"a"')
    open(WORK + '/blobs.S', 'w', newline='\n').write(blob)
    for ln in open(K + '/game_objects.txt').read().splitlines():
        ob, rule, src, d, i = ln.split('\t')
        ob = 'o/game/' + os.path.basename(ob)
        src = WORK + '/blobs.S' if src.endswith('blobs.S') else fix(src)
        o += [f'build {ob}: {rule} {esc(src)}', f'  d = {d}', f'  i = {fix(i)} -I{WORK}/ws']
        objs.append(ob)
    o.append('default ' + ' '.join(objs))
    os.makedirs(WORK + '/build', exist_ok=True)
    nj = WORK + '/build/build.ninja'
    new = '\n'.join(o) + '\n'
    if not os.path.exists(nj) or open(nj).read() != new: open(nj, 'w', newline='\n').write(new)
    say(f'compiling the game for the Switch ({len(objs)} files, {jobs} at a time; 10-40 minutes)')
    run([T + '/ninja.exe', '-C', WORK + '/build', '-j', str(jobs)], WORK + '/compile.log')
    return [WORK + '/build/' + x for x in objs]

def link(objs):
    out = WORK + '/link'; os.makedirs(out, exist_ok=True)
    say('linking')
    G = glob.glob(DKP + '/devkitA64/lib/gcc/aarch64-none-elf/*/pic')[0].replace('\\', '/')
    C = A + '/lib/pic'; E = K + '/engine'
    nxtools.lld_linker_script(DKP + '/libnx/switch.ld', out + '/switch.ld')
    name = nxtools.module_name_object('prime3', out, CLANG)
    own = [E + '/' + x for x in open(E + '/own.txt').read().split()]
    game = [x for x in objs if '/o/base_' in x]; data = [x for x in objs if '/o/game/' in x]
    wraps = ['pthread_create', 'pthread_join', 'exit', 'abort', 'malloc', '__malloc_lock', 'free', 'rename',
             'pthread_detach', 'fchmod', 'chmod', *open(K + '/wrap-symbols.txt').read().split(),
             'nvGpuChannelAppendEntry', 'nvGpuChannelKickoff']
    cmd = ['-m', 'aarch64elf', '-Bstatic', '-T', out + '/switch.ld', '-pie', '--no-dynamic-linker', '--gc-sections',
           '-z', 'text', '-z', 'now', '-z', 'pack-relative-relocs', '--build-id=sha1', '--undefined=main',
           '--error-limit=0', '-Map', out + '/prime3.map', *['--wrap=' + w for w in wraps],
           G + '/crti.o', G + '/crtbegin.o', str(name), f'-L{DKP}/libnx/lib', f'-L{G}', f'-L{C}', *game, *own, *data,
           '--start-group', E + '/libdeps.a', *sorted(glob.glob(E + '/dawn/**/*.a', recursive=True)),
           '-ldeko3d', '-lnx', '-lstdc++', '-lm', '-lgcc', '-lc', '-lsysbase', '--end-group',
           G + '/crtend.o', G + '/crtn.o', '-o', out + '/prime3.elf']
    open(out + '/link.rsp', 'w').write('\n'.join(nxtools.quote_windows(c.replace('\\', '/')) for c in cmd))
    run([T + '/llvm/bin/ld.lld.exe', '--rsp-quoting=windows', '@' + out + '/link.rsp'], WORK + '/link.log')
    return out + '/prime3.elf'

def icon(disc):
    jpg = WORK + '/icon.jpg'
    if os.path.exists(jpg): return jpg
    parts = WORK + '/icon_parts'
    try:
        subprocess.run([sys.executable, K + '/scripts/bnr_icon.py', disc + '/files/opening.bnr', parts],
                       check=True, capture_output=True)
        subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', K + '/scripts/icon.ps1',
                        parts, jpg], check=True, capture_output=True)
        return jpg
    except Exception as e:  # the program works without it
        say(f'no icon ({e}); the homebrew menu will show the default one')
        return None

def card(elf, disc, keep):
    say('making the SD card folder')
    os.makedirs(SD, exist_ok=True)
    nacp = WORK + '/link/prime3.nacp'
    open(nacp, 'wb').write(nxtools.make_nacp('Metroid Prime 3: Corruption', 'local build', '0.1'))
    nxtools.elf2nro(elf, SD + '/prime3.nro', icon=icon(disc), nacp=nacp)
    for f in os.listdir(K + '/card'):
        if f == 'perf.cfg' and os.path.exists(SD + '/perf.cfg'): continue  # keep the user's settings
        shutil.copy2(K + '/card/' + f, SD + '/' + f)
    if not os.path.exists(SD + '/disc/sys/main.dol'):
        if os.path.exists(SD + '/disc'): shutil.rmtree(SD + '/disc')
        if keep: shutil.copytree(disc, SD + '/disc')
        else: shutil.move(disc, SD + '/disc')
        for x in glob.glob(SD + '/disc/.complete'): os.remove(x)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('iso', nargs='?'); ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    ap.add_argument('--keep-work', action='store_true', help='keep the extracted disc in work/ too (needs 4 GB more)')
    a = ap.parse_args()
    if ' ' in ROOT: fail('please put the kit in a folder whose path has no spaces, e.g. C:\\Prime3NX')
    need = [A + '/lib/pic/libc.a', DKP + '/libnx/lib/libnx.a', DKP + '/libnx/lib/libdeko3d.a', DKP + '/libnx/switch.ld']
    if not all(os.path.exists(p) for p in need):
        fail(f'devkitPro (devkitA64, libnx and deko3d) was not found at {DKP}. Install it with the official installer from '
             'https://devkitpro.org/wiki/Getting_Started (choose the Switch development group), then run this again.')
    os.makedirs(WORK, exist_ok=True)
    t0 = time.time()
    if os.path.exists(SD + '/disc/sys/main.dol') and not os.path.exists(WORK + '/disc'):
        disc = SD + '/disc'; say('using the disc files already in the SD folder')
    else:
        disc = extract(a.iso)
    yml = game_files(disc)
    gen, shards = translate(yml)
    objs = compile_game(gen, shards, a.jobs)
    elf = link(objs)
    card(elf, disc, a.keep_work)
    say(f'done in {int(time.time() - t0) // 60} min. Copy the "switch" folder inside "{ROOT}/SD" to the root of '
        'your SD card (it holds switch/prime3 with the game files, about 4.4 GB).')

if __name__ == '__main__':
    main()
