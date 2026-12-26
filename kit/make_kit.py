# Assembles the Prime 3 Switch builder kit in D:/mp3recomp/kit/Prime3NX from this machine's build (build 58).
# The kit holds no game code or data: the translated program, the game's data sections and anything else made from
# the disc are produced on the user's PC from their own ISO by kit/build.py. Run: python kit/make_kit.py
import glob, os, re, shutil, subprocess, sys

R = 'D:/mp3recomp'; DKP = 'C:/devkitPro'; LLVM = R + '/tools/llvm-mingw'
OUT = R + '/kit/Prime3NX'; K = OUT + '/kit'
NINJA = R + '/tools/ninja/ninja.exe'

def cp(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True); shutil.copy2(src, dst)

def cptree(src, dst, ignore=None):
    shutil.copytree(src, dst, dirs_exist_ok=True, ignore=ignore)

# The objects of the engine build that are made from the game: built by the user instead.
GAME_OBJS = ('generated/data_sections_init.cpp.o', 'generated/guest_symbol_table.cpp.o',
             'game/runtime_config_values.cpp.o', 'o/generated_blobs.o')

def main():
    if os.path.exists(OUT):
        print('remove', OUT, 'first'); sys.exit(1)
    os.makedirs(K)

    # ---- engine: everything in tmp/nxrt except the game-made objects ----
    objs = open(R + '/tmp/nxrt/objs.txt').read().split()
    game = [o for o in objs if o.endswith(GAME_OBJS)]
    assert len(game) == 4, game
    rest = [o for o in objs if o not in game]
    dep = [o for o in rest if re.search(r'/?o/(_deps|sdl|uam)|sqlite3|cryptopp|zstd|xxhash', '/' + o)]
    own = [o for o in rest if o not in set(dep)]
    for o in own: cp(R + '/tmp/nxrt/' + o, K + '/engine/' + o)
    open(K + '/engine/own.txt', 'w').write('\n'.join(own))
    ar = K + '/engine/libdeps.a'
    open(R + '/tmp/kit_ar.rsp', 'w').write('\n'.join(R + '/tmp/nxrt/' + o for o in dep))
    subprocess.run([LLVM + '/bin/llvm-ar.exe', 'rcs', ar, '@' + R + '/tmp/kit_ar.rsp'], check=True)
    for a in glob.glob(R + '/tmp/nxdawn/**/*.a', recursive=True):
        cp(a, K + '/engine/dawn/' + os.path.relpath(a, R + '/tmp/nxdawn').replace('\\', '/'))
    print('engine:', len(own), 'objects,', len(dep), 'in libdeps.a')

    # ---- compile lines of the game-made objects, paths made relative ----
    nj = open(R + '/tmp/nxrt/build.ninja').read()
    lines = {}
    for o in game:
        m = re.search(r'^build ' + re.escape(o) + r': (\w+) (\S+)\n  d = (.*)\n  i = (.*)$', nj, re.M)
        lines[o] = m.groups()
    # headers those objects and the shards read
    hdr = set()
    for d, objsel in ((R + '/tmp/nxrt', set(game)), (R + '/tmp/nxbuild', None)):
        cur = None; keep = False
        for ln in subprocess.run([NINJA, '-C', d, '-t', 'deps'], capture_output=True, text=True).stdout.splitlines():
            if ln and not ln.startswith(' '):
                cur = ln.split(':')[0]; keep = objsel is None or cur in objsel
            elif keep and ln.strip():
                hdr.add(ln.strip().replace('\\', '/'))
    n = 0
    for h in sorted(hdr):
        if h.startswith(R + '/wiicompiled/generated') or '/tmp/p3shards' in h or 'p3gen' in h or h.startswith(DKP) \
                or h.startswith(LLVM) or not os.path.exists(h):
            continue
        cp(h, K + '/src/' + h[len(R) + 1:]); n += 1
    print('headers:', n)
    for o, (rule, src, d, i) in lines.items():
        pass
    open(K + '/game_objects.txt', 'w').write('\n'.join(
        '\t'.join((o, rule, src.replace('$:', ':'), d, i)) for o, (rule, src, d, i) in lines.items()))
    # runtime_config_values.cpp is our own source
    cp(R + '/wiicompiled/runtime/game/runtime_config_values.cpp', K + '/src/wiicompiled/runtime/game/runtime_config_values.cpp')

    # ---- translator, project file, natives (read for the native index), scripts ----
    cptree(R + '/wiicompiled/translator/src/Translator.Cli/bin/Release/net8.0', OUT + '/tools/translator')
    P = R + '/wiicompiled/projects/prime3'
    cptree(P + '/native', K + '/project/native')
    cptree(P + '/include', K + '/project/include')
    yml = open(P + '/recomp.yml').read()
    assert yml.count('D:/mp3recomp/game/') >= 76, 'unexpected recomp.yml paths'
    yml = yml.replace('D:/mp3recomp/game/', '@GAME@/').replace('root: D:/mp3recomp/tmp/p3gen', 'root: @GEN@')
    assert 'D:/' not in yml and 'C:/' not in yml, [l for l in yml.splitlines() if ':/' in l][:5]
    open(K + '/project/recomp.yml.in', 'w', newline='\n').write(yml)
    for s in ('mkmap.py', 'mkmap_rso.py', 'patch_shards.py'):
        cp(R + '/scripts/' + s, K + '/scripts/' + s)
    cp(R + '/KartPadNX/aio/pipeline/nxtools.py', K + '/scripts/nxtools.py')
    mh = __import__('hashlib').sha256(open(R + '/game/MAP.txt', 'rb').read()).hexdigest()
    open(K + '/build.py', 'w', newline='\n').write(open(R + '/kit/files/build.py').read().replace('@MAP_SHA256@', mh))
    ps = open(K + '/scripts/patch_shards.py').read()
    ps2 = ps.replace("D='D:/mp3recomp/tmp/p3shards/base_common/'", "D=sys.argv[1].replace('\\\\','/').rstrip('/')+'/base_common/'")
    assert ps2 != ps; open(K + '/scripts/patch_shards.py', 'w', newline='\n').write(ps2)
    cp(R + '/kit/files/bnr_icon.py', K + '/scripts/bnr_icon.py')
    cp(R + '/kit/files/icon.ps1', K + '/scripts/icon.ps1')
    cp(R + '/kit/files/Build.cmd', OUT + '/Build.cmd')
    cp(R + '/kit/files/README.txt', OUT + '/README.txt')
    if os.path.exists(R + '/tmp/pgo/switch.profdata'):
        cp(R + '/tmp/pgo/switch.profdata', K + '/switch.profdata')
    cp(R + '/switch/deko/wrap-symbols.txt', K + '/wrap-symbols.txt')

    # ---- files for the card ----
    C = K + '/card'
    cp(R + '/wiicompiled/runtime/assets/dsp/dsp_coef.bin', C + '/dsp_coef.bin')
    open(C + '/portable.txt', 'w').write('Portable root: user state goes to UserData here.\n')
    open(C + '/perf.cfg', 'w').write('')
    # ---- tools: clang/lld, Python, .NET runtime, ninja, nodtool ----
    T = OUT + '/tools'
    for b in ('clang.exe', 'clang++.exe', 'clang-22.exe', 'clang-target-wrapper.exe', 'ld.lld.exe', 'lld.exe',
              'llvm-ar.exe', 'llvm-profdata.exe', 'libLLVM-22.dll', 'libclang-cpp.dll', 'libc++.dll',
              'libunwind.dll', 'libwinpthread-1.dll'):
        if os.path.exists(LLVM + '/bin/' + b): cp(LLVM + '/bin/' + b, T + '/llvm/bin/' + b)
    v = os.path.basename(glob.glob(LLVM + '/lib/clang/*')[0])
    cptree(f'{LLVM}/lib/clang/{v}/include', f'{T}/llvm/lib/clang/{v}/include')
    cp(LLVM + '/LICENSE.TXT', OUT + '/LICENSES/llvm-mingw.txt')
    cptree(LLVM + '/python', T + '/python', ignore=shutil.ignore_patterns('test', 'tests', 'idlelib', 'tkinter',
                                                                          'turtledemo', '__pycache__', '*.a', 'pkgconfig'))
    for b in ('libpython3.14.dll', 'libpython3.dll', 'libffi-8.dll', 'libwinpthread-1.dll'):
        cp(LLVM + '/bin/' + b, T + '/python/bin/' + b)
    D = R + '/tools/dotnet'
    for f in ('dotnet.exe', 'LICENSE.txt', 'ThirdPartyNotices.txt'): cp(D + '/' + f, T + '/dotnet/' + f)
    cptree(D + '/host', T + '/dotnet/host')
    rv = sorted(os.listdir(D + '/shared/Microsoft.NETCore.App'))[-1]
    cptree(f'{D}/shared/Microsoft.NETCore.App/{rv}', f'{T}/dotnet/shared/Microsoft.NETCore.App/{rv}')
    cp(NINJA, T + '/ninja.exe'); cp(R + '/tools/nodtool/nodtool.exe', T + '/nodtool.exe')

    # ---- licences and our source (GPL-3.0: the source of what the kit contains) ----
    cp(R + '/wiicompiled/LICENSE', OUT + '/LICENSE')
    cp(R + '/wiicompiled/THIRD-PARTY-NOTICES.md', OUT + '/LICENSES/WiiCompiled-THIRD-PARTY-NOTICES.md')
    cp(R + '/wiicompiled/aurora-main/LICENSE', OUT + '/LICENSES/aurora.txt')
    cp(R + '/KartPadNX/LICENSE', OUT + '/LICENSES/KartPadNX.txt')
    # source of everything in the kit that is ours or GPL (WiiCompiled with our changes, Aurora, KartPadNX parts,
    # the Switch layer and scripts); no game files, no generated code
    SRC = OUT + '/source'
    git = 'C:/Program Files/Git/cmd/git.exe'
    files = subprocess.run([git, '-C', R + '/wiicompiled', 'ls-files', '-co', '--exclude-standard'], capture_output=True,
                           text=True, check=True).stdout.split('\n')
    for f in files:
        if f and not f.startswith('generated') and os.path.isfile(R + '/wiicompiled/' + f):
            cp(R + '/wiicompiled/' + f, SRC + '/wiicompiled/' + f)
    cptree(R + '/wiicompiled/aurora-main', SRC + '/wiicompiled/aurora-main', ignore=shutil.ignore_patterns('.git', 'build*'))
    cptree(R + '/KartPadNX/switch/uam', SRC + '/KartPadNX/switch/uam', ignore=shutil.ignore_patterns('.git'))
    cp(R + '/KartPadNX/aio/pipeline/nxtools.py', SRC + '/KartPadNX/aio/pipeline/nxtools.py')
    for d in ('src', 'deko', 'sdlcfg', 'patches'):
        cptree(R + '/switch/' + d, SRC + '/switch/' + d)
    for f in glob.glob(R + '/switch/*.*'):
        if not f.endswith(('.jpg', '.png')): cp(f, SRC + '/switch/' + os.path.basename(f))
    cptree(R + '/scripts', SRC + '/scripts', ignore=shutil.ignore_patterns('__pycache__'))
    cp(R + '/kit/make_kit.py', SRC + '/kit/make_kit.py'); cptree(R + '/kit/files', SRC + '/kit/files')
    print('kit at', OUT)

if __name__ == '__main__':
    main()
