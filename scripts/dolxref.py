# Function-level cross references in main.dol: which function builds which address (lis+addi/ori, lis+load/store
# displacement, r13/r2-relative addi/loads), plus the C strings those addresses point at. Analysis only: prints
# addresses, function starts and short SDK message strings, never code bytes.
# Usage: dolxref.py main.dol MAP.txt sda_base sda2_base > out.tsv   (func \t kind \t target \t string)
import bisect, re, struct, sys
dolp, mapp = sys.argv[1:3]; sda, sda2 = int(sys.argv[3], 16), int(sys.argv[4], 16)
b = open(dolp, 'rb').read()
off = struct.unpack_from('>18I', b, 0); addr = struct.unpack_from('>18I', b, 0x48); sz = struct.unpack_from('>18I', b, 0x90)
def rd(a, n=4):
    for i in range(18):
        if sz[i] and addr[i] <= a and a + n <= addr[i] + sz[i]: return b[off[i] + a - addr[i]: off[i] + a - addr[i] + n]
    return None
def cstr(a):
    s = bytearray()
    while len(s) < 200:
        c = rd(a + len(s), 1)
        if not c or c == b'\0': break
        s += c
    try: t = s.decode('ascii')
    except UnicodeDecodeError: return None
    return t if len(t) >= 4 and all(32 <= ord(ch) < 127 or ch in '\n\t' for ch in t) else None
starts = sorted(int(l.split()[0], 16) for l in open(mapp) if re.match(r'^[0-9A-Fa-f]{8}\s', l) and int(l.split()[0], 16) < 0x81800000)
def func_of(a):
    i = bisect.bisect_right(starts, a) - 1
    return starts[i] if i >= 0 else 0
s16 = lambda x: x - 0x10000 if x & 0x8000 else x
out = []
for i in range(7):
    if not sz[i]: continue
    hi = {}
    for k in range(sz[i] // 4):
        a = addr[i] + 4 * k; w = struct.unpack_from('>I', b, off[i] + 4 * k)[0]; op = w >> 26
        rt = (w >> 21) & 31; ra = (w >> 16) & 31; imm = w & 0xFFFF
        if a in set() : pass
        if op == 15 and ra == 0: hi[rt] = (imm << 16) & 0xFFFFFFFF; continue
        tgt = None; kind = None
        if op in (14, 24) and (ra if op == 14 else rt) in hi:   # addi rt,ra,imm / ori ra,rt,imm
            base = hi[ra] if op == 14 else hi[rt]
            tgt = (base + (s16(imm) if op == 14 else imm)) & 0xFFFFFFFF; kind = 'addr'
        elif op in (32, 34, 40, 42, 48, 50, 36, 38, 44, 52, 54, 33, 37) and ra in hi:
            tgt = (hi[ra] + s16(imm)) & 0xFFFFFFFF; kind = 'ld' if op in (32, 34, 40, 42, 48, 50, 33) else 'st'
        elif op == 14 and ra in (13, 2):
            tgt = ((sda if ra == 13 else sda2) + s16(imm)) & 0xFFFFFFFF; kind = 'addr'
        elif op in (32, 34, 40, 42, 48, 50, 36, 38, 44, 52, 54) and ra in (13, 2):
            tgt = ((sda if ra == 13 else sda2) + s16(imm)) & 0xFFFFFFFF; kind = 'ld' if op in (32, 34, 40, 42, 48, 50) else 'st'
        if op == 18 or (op == 19 and ((w >> 1) & 0x3FF) in (16, 528)) : hi.clear()
        if tgt is None: continue
        if (op == 14 and rt == ra) or op != 14: pass
        if op == 14 and ra not in (13, 2) and rt != ra: pass
        s = cstr(tgt) if kind == 'addr' and 0x80000000 <= tgt < 0x81800000 else None
        out.append(f'{func_of(a):08X}\t{a:08X}\t{kind}\t{tgt:08X}\t{(s or "").replace(chr(10), " ").replace(chr(9), " ")[:120]}')
sys.stdout.write('\n'.join(out) + '\n')
