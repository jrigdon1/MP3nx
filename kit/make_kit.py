# Assembles the Prime 3 Switch builder kit in D:/mp3recomp/kit/Prime3NX (since build 60 from D:/mptrilogy: the standalone Prime 3 is
# the program "prime3" there and shares its code with the Trilogy's). The kit holds no game code or data: the game is translated on
# the user's PC from their own disc by kit/files/build.py. Run: python kit/make_kit.py
import glob, hashlib, json, os, re, shutil, subprocess, sys, difflib

T = 'D:/mptrilogy'; R = 'D:/mp3recomp'; DKP = 'C:/devkitPro'; LLVM = R + '/tools/llvm-mingw'
KIT = R + '/kit'; OUT = KIT + '/Prime3NX'; OLD = KIT + '/Prime3NX-old59'; K = OUT + '/kit'; NINJA = R + '/tools/ninja/ninja.exe'
GIT = 'C:/Program Files/Git/cmd/git.exe'
GAME_OBJS = ('data_sections_init.cpp.o', 'guest_symbol_table.cpp.o', 'game/runtime_config_values.cpp.o', 'o/generated_blobs.o')

def cp(a, b): os.makedirs(os.path.dirname(b), exist_ok=True); shutil.copy2(a, b)
def cptree(a, b, ignore=None): shutil.copytree(a, b, dirs_exist_ok=True, ignore=ignore)
def put(p, t): os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'w', encoding='utf-8', newline='\n').write(t)
def deps(d):
    D = {}; cur = None
    for l in subprocess.run([NINJA, '-C', d, '-t', 'deps'], capture_output=True, text=True, errors='replace').stdout.splitlines():
        if l[:1] not in (' ', ''): cur = l.split(':')[0]; D[cur] = []
        elif l.strip(): D[cur].append(l.strip().replace('\\', '/'))
    return D
def ar(lib, files):
    os.makedirs(os.path.dirname(lib), exist_ok=True); put(T + '/tmp/kit_ar.rsp', '\n'.join(files))
    subprocess.run([LLVM + '/bin/llvm-ar.exe', 'rcs', lib, '@' + T + '/tmp/kit_ar.rsp'], check=True)

# Paths of this machine -> places on the user's. {X} = path, {X$} = path written for ninja (C$:/...)
CXXV = os.path.basename(glob.glob(DKP + '/devkitA64/aarch64-none-elf/include/c++/*')[0])
def places(t):
    for a, b in ((DKP + '/devkitA64/aarch64-none-elf/include/c++/' + CXXV, 'CXXINC'), (DKP, 'DKP'), (LLVM + '/bin', 'LLVM'),
                 (T + '/tmp/gen_', 'GEN_'), (T + '/tmp/shards_', 'SHARDS_'),
                 (T + '/wiicompiled/runtime/../../tmp/inc_', 'INC_'), (T + '/tmp/inc_', 'INC_'), ('D:/', 'EXT')):
        z = b == 'EXT'
        t = t.replace(a.replace(':', '$:'), '{' + b + '$}' + ('/' if z else '')).replace(a, '{' + b + '}' + ('/' if z else ''))
    return t
HDR = set()
def header(h):
    if re.match(r'(?i)c:/devkitpro|D:/mp[12]native/src/|D:/mp3recomp/tools/|D:/mptrilogy/tmp/', h) or not re.match('[A-Z]:/', h): return
    if os.path.exists(h) and h not in HDR: HDR.add(h); cp(h, K + '/ext/' + h[3:])

def translated(g):
    prof = f'{T}/tmp/pgo/{g}_fight.profdata'; X = f'{T}/tmp/nxrt_{g}_t'; E = f'{K}/{g}'; objs = open(X + '/objs.txt').read().split(); nj = open(X + '/build.ninja').read()
    game = [o for o in objs if o.endswith(GAME_OBJS)]; assert len(game) == 4, game
    rest = [o for o in objs if o not in game]; dep = [o for o in rest if re.search(r'^o/(_deps|sdl|uam)|sqlite3|cryptopp|zstd|xxhash', o)]
    own = [o for o in rest if o not in set(dep)]; short = {o: f'{i:03}_{os.path.basename(o)}' for i, o in enumerate(own)}
    D = deps(X)
    for o in rest: assert not any(re.search(r'/(mp3recomp/game|mptrilogy/(game|tmp/(gen|shards)))', d) for d in D.get(o, [])), o
    for o in own: cp(f'{X}/{o}', f'{E}/o/{short[o]}')
    put(E + '/own.txt', '\n'.join('o/' + short[o] for o in own)); ar(E + '/libdeps.a', [f'{X}/{o}' for o in dep])
    lines = []
    for o in game:
        m = re.search(r'^build ' + re.escape(o) + r': (\w+) (\S+)\n  d = (.*)\n  i = (.*)$', nj, re.M)
        lines.append('\t'.join((os.path.basename(o), m[1], m[2].replace('$:', ':'), m[3], m[4])))
        for h in D.get(o, []): header(h)
    put(E + '/game_objects.txt', places('\n'.join(lines)))
    header(T + '/wiicompiled/runtime/game/runtime_config_values.cpp')
    DS = deps(f'{T}/tmp/nxbuild_{g}_t'); assert len(DS) > 50
    for v in DS.values():
        for h in v: header(h)
    b = open(f'{T}/tmp/nxbuild_{g}_t/build.ninja').read(); r = re.search(r'^  command = (.*)$', b, re.M)[1].replace(prof, '{PROF}')
    put(E + '/shard_command.txt', places(r))
    cp(prof, E + '/play.profdata'); assert '{PROF}' in r and '/pgo/' not in r
    J = f'{T}/wiicompiled/projects/{g}'; cptree(J + '/native', E + '/project/native'); cptree(J + '/include', E + '/project/include')
    y = open(J + '/recomp.yml').read().replace(R + '/game/', '@GAME@/').replace(f'root: {T}/tmp/gen_{g}', 'root: @GEN@'); assert ':/' not in y
    put(E + '/project/recomp.yml.in', y)
    sha = {f: hashlib.sha256(open(f'{R}/game/{f}', 'rb').read()).hexdigest() for f in ('main.dol',)}
    sha['MAP.txt'] = hashlib.sha256('\n'.join(sorted({l.split()[0].lower() for l in open(R + '/game/MAP.txt') if l.strip() and l[0] != '#'})).encode()).hexdigest()
    put(E + '/sha256.json', json.dumps(sha))
    l = open(T + '/switch/link.py').read(); w = re.findall(r"--wrap=([A-Za-z_]\w*)'", l)
    for m in re.findall(r"'--wrap='\+x for x in '([^']*)'\.split", l): w += m.split()
    put(E + '/wraps.txt', '\n'.join(dict.fromkeys(w + open(T + '/switch/deko/wrap-symbols.txt').read().split())))
    print(g, len(own), 'kept objects', len(dep), 'in libdeps.a')

def main():
    if os.path.exists(OUT): print('move', OUT, 'away first'); sys.exit(1)
    os.makedirs(K)
    translated('prime3'); print('headers', len(HDR))
    for a in glob.glob(R + '/tmp/nxdawn/**/*.a', recursive=True): cp(a, K + '/dawn/' + os.path.relpath(a, R + '/tmp/nxdawn').replace('\\', '/'))
    # ---- scripts ----
    for s in ('mkmap.py', 'mkmap_rso.py'): cp(f'{T}/scripts/{s}', f'{K}/scripts/{s}')
    ps = open(T + '/scripts/patch_shards.py').read(); a = "g=sys.argv[1]; D=f'D:/mptrilogy/tmp/shards_{g}/base_common/'"; assert ps.count(a) == 1
    b = "PLACES='../wiicompiled/projects/prime3/include/prime3_patch_places.txt'"; assert ps.count(b) == 1
    put(K + '/scripts/patch_shards.py', ps.replace(a, "g=sys.argv[1]; D=sys.argv[2].replace('\\\\','/')+'/base_common/'").replace(b, "PLACES='../prime3/project/include/prime3_patch_places.txt'"))
    cp(R + '/KartPadNX/aio/pipeline/nxtools.py', K + '/scripts/nxtools.py')
    F = KIT + '/files'; cp(F + '/build.py', K + '/build.py')
    for f in ('Build.cmd', 'README.txt'): cp(f'{F}/{f}', f'{OUT}/{f}')
    for f in ('bnr_icon.py', 'icon.ps1'): cp(f'{F}/{f}', f'{K}/scripts/{f}')
    # ---- files for the card, with the shaders prepared ahead (compiled shaders and numbers only) ----
    S = R + '/tmp/nxsd/switch/prime3'; C = K + '/card/prime3'
    for f in ('dsp_coef.bin', 'initial_dksh_cache.bin', 'shaders_prime3.bin', 'portable.txt', 'UserData/Config.toml'): cp(f'{S}/{f}', f'{C}/{f}')
    cp(R + '/wiicompiled/runtime/assets/dsp/dsp_coef.bin', C + '/dsp_coef.bin')
    cptree(S + '/wii_bootstrap', C + '/wii_bootstrap') # the empty system files a first start copies into UserData/NAND
    put(C + '/perf.cfg', 'fast_game 1\n'); cp(F + '/TEXTURES.txt', C + '/textures/READ_ME.txt'); put(C + '/textures/prime3/put_pack_here.txt', 'A texture pack for Metroid Prime 3 goes here, see READ_ME.txt one folder up.\n')
    # ---- tools and licences: those of the last kit ----
    cptree(OLD + '/tools', OUT + '/tools'); cp(R + '/wiicompiled/LICENSE', OUT + '/LICENSE'); cptree(OLD + '/LICENSES', OUT + '/LICENSES')
    source(); print('kit at', OUT)

def source():
    SRC = OUT + '/source'; no = shutil.ignore_patterns('.git', 'build*', '__pycache__', '*.png', '*.jpg', '*.wav')
    for f in subprocess.run([GIT, '-C', T + '/wiicompiled', 'ls-files', '-co', '--exclude-standard'], capture_output=True, text=True, check=True).stdout.split('\n'):
        if f and os.path.isfile(f'{T}/wiicompiled/{f}') and not f.startswith(('generated', 'projects/mp1/', 'projects/mp2/', 'projects/mp3/', 'projects/fe/')): cp(f'{T}/wiicompiled/{f}', f'{SRC}/wiicompiled/{f}')
    cp(T + '/wiicompiled/projects/mp3/native/port_textures.cpp', SRC + '/wiicompiled/projects/mp3/native/port_textures.cpp')
    cptree(T + '/wiicompiled/aurora-main', SRC + '/wiicompiled/aurora-main', no)
    cptree(R + '/KartPadNX/switch/uam', SRC + '/KartPadNX/switch/uam', shutil.ignore_patterns('.git')); cp(R + '/KartPadNX/aio/pipeline/nxtools.py', SRC + '/KartPadNX/aio/pipeline/nxtools.py')
    for d in ('src', 'deko', 'sdlcfg', 'prompts'): cptree(f'{T}/switch/{d}', f'{SRC}/switch/{d}', no)
    cptree(R + '/switch/patches', SRC + '/switch/patches', no)
    for f in ('gen_ninja.py', 'gen_runtime.py', 'link.py', 'build_prime3.txt', 'version_prime3.txt', 'dawn_config.sh', 'pgo_standalone.py'): cp(f'{T}/switch/{f}', f'{SRC}/switch/{f}')
    for f in ('mkmap.py', 'mkmap_rso.py', 'patch_shards.py', 'translate.sh', 'configure.sh', 'sdkmatch.py'): cp(f'{T}/scripts/{f}', f'{SRC}/scripts/{f}')
    for f in ('make_update.py', 'mkdelta.cpp', 'build.cmd'): cp(f'{T}/online_update/{f}', f'{SRC}/online_update/{f}')
    cp(KIT + '/make_kit.py', SRC + '/kit/make_kit.py'); cptree(KIT + '/files', SRC + '/kit/files', shutil.ignore_patterns('__pycache__')) # not `no`: it would drop build.py and Build.cmd

if __name__ == '__main__': main()
