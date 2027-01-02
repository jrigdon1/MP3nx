# Metroid Prime 3 builder for the Switch: makes switch/prime3 for the SD card from the user's own Metroid Prime 3: Corruption disc
# (Wii, USA, RM3E01). Everything made from the disc is made here, on the user's PC, and stays here.
#   python kit/build.py "D:\path\to\Metroid Prime 3.iso" [--jobs N] [--keep-work]
# Finished steps are skipped, so a stopped build goes on where it stopped.
import argparse, glob, hashlib, json, os, re, shutil, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__))).replace('\\', '/')
K = ROOT + '/kit'; T = ROOT + '/tools'; WORK = ROOT + '/work'; SD = ROOT + '/SD/switch'; TRI = SD + '/prime3'
DKP = (os.environ.get('DEVKITPRO') or 'C:/devkitPro').replace('\\', '/')
if not os.path.isdir(DKP + '/libnx'): DKP = 'C:/devkitPro'  # the installer's value is an msys path (/opt/devkitpro)
A = DKP + '/devkitA64/aarch64-none-elf'; LL = T + '/llvm/bin'
DOTNET = T + '/dotnet/dotnet.exe'; TRANSLATOR = T + '/translator/Translator.Cli.dll'
sys.path.insert(0, K + '/scripts'); import nxtools  # noqa: E402

GAMES = {'prime3': dict(dol='sys/main.dol', rso='files/RSO', title='Metroid Prime 3: Corruption', nro='prime3.nro', label='Prime 3')}

def say(msg): print(f'[{time.strftime("%H:%M:%S")}] {msg}', flush=True)
def fail(msg): print('\nERROR: ' + msg, flush=True); sys.exit(1)
def read(p): return open(p, encoding='utf-8').read()
def write(p, t):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    if not os.path.exists(p) or read(p) != t: open(p, 'w', encoding='utf-8', newline='\n').write(t)
def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
    return h.hexdigest()
def map_sha(p): return hashlib.sha256('\n'.join(sorted({l.split()[0].lower() for l in open(p) if l.strip() and l[0] != '#'})).encode()).hexdigest()  # the function addresses, in any order
def body_sha(p):  # the finished program without its icon and title
    d = open(p, 'rb').read(); return hashlib.sha256(d[:int.from_bytes(d[24:28], 'little')]).hexdigest()
def run(cmd, log, cwd=None):
    with open(log, 'w', encoding='utf-8', errors='replace') as f: r = subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT)
    if r.returncode: fail(f'{os.path.basename(str(cmd[0]))} failed (exit {r.returncode}); log: {log}\n' + open(log, encoding='utf-8', errors='replace').read()[-3000:])
def esc(p): return p.replace(':', '$:')

def places(t):  # places written by make_kit.py -> folders here
    M = {'CXXINC': os.path.dirname(glob.glob(A + '/include/c++/*/aarch64-none-elf')[0].replace('\\', '/')), 'DKP': DKP, 'LLVM': LL,
         'GEN_': WORK + '/gen_', 'SHARDS_': WORK + '/shards_', 'INC_': WORK + '/inc_', 'EXT': K + '/ext',
         'PY': sys.executable.replace('\\', '/')}
    for k, v in M.items(): t = t.replace('{' + k + '$}', esc(v)).replace('{' + k + '}', v)
    return t
def ninja(folder, jobs, log):
    # the compiler crashes once in a while by chance; finished files stay, so what is missing is simply tried again
    c = [T + '/ninja.exe', '-C', folder]
    for j in (jobs, max(1, jobs // 2)):
        with open(log + '.try', 'w') as f:
            if subprocess.run(c + ['-k', '0', '-j', str(j)], stdout=f, stderr=subprocess.STDOUT).returncode == 0: return
        say('a file did not compile, trying again')
    run(c + ['-j', '1'], log)

def extract(iso):
    disc = WORK + '/disc'
    if os.path.exists(TRI + '/disc/sys/main.dol'): say('using the disc files already in the SD folder'); return TRI + '/disc'
    if not os.path.exists(disc + '/.complete'):
        if not iso: fail('give the path of your Metroid Prime 3: Corruption disc image (.iso, .wbfs, .rvz, ...)')
        if not os.path.exists(iso): fail('not found: ' + iso)
        if os.path.exists(disc): shutil.rmtree(disc)
        say('extracting the disc (4 GB, a few minutes)')
        run([T + '/nodtool.exe', 'extract', '-q', iso, disc], WORK + '/extract.log')
        boot = open(disc + '/sys/boot.bin', 'rb').read(6)
        if boot != b'RM3E01': fail(f'this disc is {boot.decode(errors="replace")}; the builder needs Metroid Prime 3: Corruption (USA), RM3E01. '
                                   'For the Trilogy disc see https://github.com/jrigdon1/PrimeTrilogyNX; PAL and Japanese discs are not supported.')
        if sha256(disc + '/sys/main.dol') != json.loads(read(K + '/prime3/sha256.json'))['main.dol']: fail('the game program is not the expected one; is the disc image modified or damaged?')
        open(disc + '/.complete', 'w').close()
    return disc

# ---- the game: translated from the disc ----
def translate(g, disc):
    G = GAMES[g]; W = f'{WORK}/game_{g}'; ws = f'{WORK}/ws/projects/{g}'; gen = f'{WORK}/gen_{g}'; shards = f'{WORK}/shards_{g}'
    if os.path.exists(shards + '/.complete'): say(f'{G["label"]}: already translated'); return
    os.makedirs(W + '/RSO', exist_ok=True); shutil.copy2(f'{disc}/{G["dol"]}', W + '/main.dol')
    for f in glob.glob(f'{disc}/{G["rso"]}/**/*', recursive=True):
        if os.path.isfile(f): shutil.copy2(f, W + '/RSO/')
    if os.path.exists(ws): shutil.rmtree(ws)
    shutil.copytree(f'{K}/{g}/project', ws)
    write(ws + '/recomp.yml', read(f'{K}/{g}/project/recomp.yml.in').replace('@GAME@', W).replace('@GEN@', gen))
    say(f'{G["label"]}: finding the functions'); py = sys.executable; m = W + '/MAP.txt'
    run([py, K + '/scripts/mkmap.py', W + '/main.dol', W + '/RSO/selfile.sel', m], f'{WORK}/map_{g}.log')
    run([py, K + '/scripts/mkmap_rso.py', ws + '/recomp.yml', m], f'{WORK}/map_rso_{g}.log')
    if map_sha(m) != json.loads(read(f'{K}/{g}/sha256.json'))['MAP.txt']: fail('the function map differs from the one this kit was made with: the disc is not the expected one.')
    tr = [DOTNET, TRANSLATOR]; y = f'projects/{g}/recomp.yml'; c = WORK + '/ws'
    say(f'{G["label"]}: translating (about a minute)')
    run(tr + ['generate-data-init', '--project', y], f'{WORK}/translate_data_{g}.log', c)
    run(tr + ['translate-recursive', '0x80006320', '--project', y, '--output-metadata', gen + '/base_translation_output.json'], f'{WORK}/translate_{g}.log', c)
    if os.path.exists(shards): shutil.rmtree(shards)
    run(tr + ['emit-build-shards', '--project', y, '--base-metadata', gen + '/base_translation_output.json', '--base-functions-dir', gen + '/functions',
              '--native-source-dir', f'projects/{g}/native', '--out', shards], f'{WORK}/shards_{g}.log', c)
    run([py, K + '/scripts/patch_shards.py', g, shards], f'{WORK}/patch_shards_{g}.log')
    os.makedirs(f'{WORK}/inc_{g}/generated', exist_ok=True); shutil.copy2(gen + '/RuntimeConfig.h', f'{WORK}/inc_{g}/generated/RuntimeConfig.h')
    write(f'{WORK}/blobs_{g}.S', read(gen + '/data_sections_init_blobs.S').replace('.section .rdata,"dr"', '.section .rodata,"a"'))
    open(shards + '/.complete', 'w').close()

def compile_translated(g, jobs):
    G = GAMES[g]; shards = f'{WORK}/shards_{g}'; B = f'{WORK}/build_{g}'; objs = []
    cmd = places(read(f'{K}/{g}/shard_command.txt')).replace('{PROF}', f'{K}/{g}/play.profdata').replace('$cxx', LL + '/clang++.exe')
    base = cmd[:cmd.index(' -std=gnu++20')]
    o = ['rule shard', '  command = ' + cmd, '  depfile = $out.d', '  deps = gcc',
         'rule cxx', f'  command = {base} -std=gnu++20 -O2 -fno-strict-aliasing -fno-fast-math -ffp-contract=off -w $d $i -MD -MF $out.d -c $in -o $out', '  depfile = $out.d', '  deps = gcc',
         'rule cc', f'  command = {base.replace("clang++.exe", "clang.exe")} -O2 -w $d $i -c $in -o $out']
    for d in ('base_common', 'base_dispatch', 'base_registration'):
        for c in sorted(glob.glob(f'{shards}/{d}/*.cpp')):
            c = c.replace('\\', '/'); ob = f'{d}/{os.path.basename(c)[:-4]}.o'; objs.append(ob); o.append(f'build {ob}: shard {esc(c)}')
    if len(objs) < 50: fail(f'only {len(objs)} translated files; see {WORK}/shards_{g}.log')
    for ln in read(f'{K}/{g}/game_objects.txt').splitlines():
        ob, rule, src, d, i = ln.split('\t'); src = f'{WORK}/blobs_{g}.S' if src.endswith('blobs.S') else places(src)
        o += [f'build game/{ob}: {rule} {esc(src)}', f'  d = {places(d)}', f'  i = {places(i)}']; objs.append('game/' + ob)
    write(B + '/build.ninja', '\n'.join(o) + '\ndefault ' + ' '.join(objs) + '\n')
    say(f'{G["label"]}: compiling ({len(objs)} files)'); ninja(B, jobs, f'{WORK}/compile_{g}.log')
    E = f'{K}/{g}'; own = [f'{E}/{x}' for x in read(E + '/own.txt').split()]
    return link(g, [f'{B}/{x}' for x in objs if x.startswith('base_')] + own + [f'{B}/{x}' for x in objs if x.startswith('game/')], E)

def link(name, objs, E):
    out = f'{WORK}/link_{name}'; os.makedirs(out, exist_ok=True); say(f'linking {name}')
    G = glob.glob(DKP + '/devkitA64/lib/gcc/aarch64-none-elf/*/pic')[0].replace('\\', '/')
    nxtools.lld_linker_script(DKP + '/libnx/switch.ld', out + '/switch.ld'); mod = nxtools.module_name_object('prime3', out, LL + '/clang.exe')
    cmd = ['-m', 'aarch64elf', '-Bstatic', '-T', out + '/switch.ld', '-pie', '--no-dynamic-linker', '--gc-sections', '-z', 'text', '-z', 'now', '-z', 'pack-relative-relocs', '--build-id=sha1',
           '--undefined=main', '--error-limit=0', '-Map', f'{out}/{name}.map', *['--wrap=' + w for w in read(E + '/wraps.txt').split()], G + '/crti.o', G + '/crtbegin.o', str(mod),
           f'-L{DKP}/libnx/lib', f'-L{G}', f'-L{A}/lib/pic', *objs, '--start-group', E + '/libdeps.a', *sorted(glob.glob(K + '/dawn/**/*.a', recursive=True)),
           '-ldeko3d', '-lnx', '-lstdc++', '-lm', '-lgcc', '-lc', '-lsysbase', '--end-group', G + '/crtend.o', G + '/crtn.o', '-o', f'{out}/{name}.elf']
    open(out + '/link.rsp', 'w').write('\n'.join(nxtools.quote_windows(c.replace('\\', '/')) for c in cmd))
    run([LL + '/ld.lld.exe', '--rsp-quoting=windows', '@' + out + '/link.rsp'], f'{WORK}/link_{name}.log')
    return f'{out}/{name}.elf'

def icon(disc):
    jpg = WORK + '/icon.jpg'
    if os.path.exists(jpg): return jpg
    try:
        subprocess.run([sys.executable, K + '/scripts/bnr_icon.py', disc + '/files/opening.bnr', WORK + '/icon_parts'], check=True, capture_output=True)
        subprocess.run(['powershell', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', K + '/scripts/icon.ps1', WORK + '/icon_parts', jpg], check=True, capture_output=True)
        return jpg
    except Exception as e: say(f'no icon ({e}); the homebrew menu will show the default one')  # it works without one

def nro(name, elf, title, to, jpg):
    p = f'{WORK}/link_{name}/{name}.nacp'; open(p, 'wb').write(nxtools.make_nacp(title, 'build 61', '0.6'))
    os.makedirs(os.path.dirname(f'{TRI}/{to}'), exist_ok=True); nxtools.elf2nro(elf, f'{TRI}/{to}', icon=jpg, nacp=p)

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('iso', nargs='?', help='the disc image'); ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    ap.add_argument('--keep-work', action='store_true', help='keep the extracted disc in work/ too (needs 4 GB more)')
    a = ap.parse_args(); t0 = time.time()
    if ' ' in ROOT: fail('please put the kit in a folder whose path has no spaces, e.g. C:\\Prime3NX')
    need = [A + '/lib/pic/libc.a', DKP + '/libnx/lib/libnx.a', DKP + '/libnx/lib/libdeko3d.a', DKP + '/libnx/switch.ld']
    if not all(os.path.exists(p) for p in need):
        fail(f'devkitPro (devkitA64, libnx and deko3d) was not found at {DKP}. Install it with the official installer from '
             'https://devkitpro.org/wiki/Getting_Started (choose the Switch development group), then run this again.')
    os.makedirs(WORK, exist_ok=True)
    disc = extract(a.iso)
    for g in GAMES: translate(g, disc)
    elf = {g: compile_translated(g, a.jobs) for g in GAMES}
    say('making the SD card folder'); jpg = icon(disc)
    for g, G in GAMES.items(): nro(g, elf[g], G['title'], G['nro'], jpg)
    for d, _, fs in os.walk(K + '/card'):
        for f in fs:
            to = SD + d.replace('\\', '/')[len(K + '/card'):] + '/' + f
            if f in ('perf.cfg', 'Config.toml') and os.path.exists(to): continue  # the user's settings stay
            os.makedirs(os.path.dirname(to), exist_ok=True); shutil.copy2(f'{d}/{f}', to)
    if disc != TRI + '/disc':
        if os.path.exists(TRI + '/disc'): shutil.rmtree(TRI + '/disc')
        (shutil.copytree if a.keep_work else shutil.move)(disc, TRI + '/disc')
        for x in glob.glob(TRI + '/disc/.complete'): os.remove(x)
    known = K + '/online.json'  # what this kit's builds come out as, for the update check in the game
    if os.path.exists(known):
        other = [f for f, h in json.loads(read(known)).items() if body_sha(f'{TRI}/{f}') != h]
        say('The update check in the game will work with this build.' if not other else 'NOTE: ' + ', '.join(other) + ' came out different from the build this kit was tested with (another devkitPro version?). '
            'The game should work, but it cannot update itself: later versions need the kit again.')
    say(f'done in {int(time.time() - t0) // 60} min. Copy the "switch" folder inside "{ROOT}/SD" to the root of your SD card (about 4.5 GB).')

if __name__ == '__main__': main()
