# Makes an online update for "Check for Update" in the Trilogy menu: small patches from finished builds of older kits to a new one.
#   python make_update.py --new SD/switch/primetrilogy --again OTHER/SD/switch/primetrilogy --old OLD1 [--old OLD2 ...] --version 1.0.2 --about "Fixes ..." --out FOLDER [--file shaders_mp3.bin ...]
# --again is a second build of the same new kit in another folder: both must be equal, else the players' builds would not fit, or this
# PC made a mistake (its memory flipped a bit on 2027-01-01). The folders are what Build.cmd of each kit made on this PC (never the developer's own build: it differs). Publish what --out
# holds as the branch "updates" of the public repository. It holds no programs: only differences and the new parts.
#
# latest.txt:  PTONLINE 1 / version V / about TEXT / program PATH SIZE SHA256, each followed by "from SHA256 PATCH SIZE SHA256" lines /
#              file PATH SIZE SHA256 NAME / end SHA256-of-everything-above
# A program's size and hash are those of the program itself, without the icon and title behind it (made on each player's PC).
# A patch: "PTD1", three packed sizes, then the three zlib streams of mkdelta.cpp.
import argparse, hashlib, os, shutil, struct, subprocess, sys, tempfile, zlib
from concurrent.futures import ThreadPoolExecutor
HERE = os.path.dirname(os.path.abspath(__file__))
PROGRAMS = {'trilogy': ['trilogy.nro', 'programs/mp1native.nro', 'programs/mp2native.nro', 'programs/mp3.nro'], 'prime3': ['prime3.nro']}  # --game; prime3: the standalone, folders SD/switch/prime3, repository MP3nx, its version is switch/version_prime3.txt
FILES = ('READ_ME.txt', 'dsp_coef.bin')  # and shaders_*.bin: nothing from the disc
sha = lambda b: hashlib.sha256(b).hexdigest()

def body(path):
    d = open(path, 'rb').read()
    if d[16:20] != b'NRO0': sys.exit(path + ' is not a program for the Switch')
    return d[:struct.unpack_from('<I', d, 24)[0]]

def main():
    ap = argparse.ArgumentParser()
    for a in ('--new', '--again', '--version', '--about', '--out'): ap.add_argument(a, required=True)
    ap.add_argument('--game', default='trilogy', choices=list(PROGRAMS)); ap.add_argument('--old', action='append', required=True); ap.add_argument('--file', action='append', default=[])
    a = ap.parse_args()
    if os.path.exists(a.out) and os.listdir(a.out): sys.exit(a.out + ' is not empty')
    if '\n' in a.about or len(a.about) > 180 or len(a.version) > 30: sys.exit('--about: one line of at most 180 characters')
    for f in a.file:
        if f not in FILES and not (f.startswith('shaders_') and f.endswith('.bin') and '/' not in f): sys.exit(f + ': only READ_ME.txt, dsp_coef.bin and shaders_*.bin may go online')
    os.makedirs(a.out, exist_ok=True); tmp = tempfile.mkdtemp(dir=os.path.dirname(os.path.abspath(a.out))); text = f'PTONLINE 1\nversion {a.version}\nabout {a.about}\n'
    def patch(job):
        p, new, old = job; N, O = sha(new), sha(old); base = f'{tmp}/{N[:12]}_{O[:12]}'
        for e, d in (('.n', new), ('.o', old)): open(base + e, 'wb').write(d)
        r = subprocess.run([HERE + '/mkdelta.exe', base + '.o', base + '.n', base + '.d'], capture_output=True, text=True)
        if r.returncode: sys.exit(f'{p}: {r.stdout}')
        raw = open(base + '.d', 'rb').read(); at = 0; parts = []
        for _ in range(3): z = struct.unpack_from('<Q', raw, at)[0]; parts.append(zlib.compress(raw[at + 8:at + 8 + z], 9)); at += 8 + z
        out = struct.pack('<4s3I', b'PTD1', *map(len, parts)) + b''.join(parts); name = f'p_{N[:12]}_{O[:12]}.bin'
        open(f'{a.out}/{name}', 'wb').write(out); print(f'{p}: {len(out) / 1e6:.2f} MB instead of {len(new) / 1e6:.1f} ({r.stdout.strip()})')
        return f'from {O} {name} {len(out)} {sha(out)}\n'
    with ThreadPoolExecutor(3) as pool:
        for p in PROGRAMS[a.game]:
            new = body(f'{a.new}/{p}')
            if sha(new) != sha(body(f'{a.again}/{p}')): sys.exit(f'{p}: the two new builds differ. Nothing may be published.')
            olds = {sha(b): b for b in (body(f'{o}/{p}') for o in a.old)}; olds.pop(sha(new), None)
            text += f'program {p} {len(new)} {sha(new)}\n' + ''.join(pool.map(patch, [(p, new, o) for o in olds.values()]))
    for f in a.file:
        d = open(f'{a.new}/{f}', 'rb').read(); name = f'f_{sha(d)[:12]}.bin'; open(f'{a.out}/{name}', 'wb').write(d); text += f'file {f} {len(d)} {sha(d)} {name}\n'
    open(a.out + '/latest.txt', 'wb').write((text + f'end {sha(text.encode())}\n').encode()); shutil.rmtree(tmp)
    print(f'done: {a.out}, {sum(os.path.getsize(f"{a.out}/{x}") for x in os.listdir(a.out)) / 1e6:.2f} MB')
if __name__ == '__main__': main()
