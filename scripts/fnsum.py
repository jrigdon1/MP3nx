# One line per function in an address range: start, size, calls, special registers, referenced strings/globals.
# Usage: fnsum.py main.dol MAP.txt xref.tsv START END     (analysis only; prints no code bytes)
import bisect, re, struct, sys, collections
dolp, mapp, xrefp = sys.argv[1:4]; lo, hi = int(sys.argv[4], 16), int(sys.argv[5], 16)
b = open(dolp, 'rb').read()
off = struct.unpack_from('>18I', b, 0); addr = struct.unpack_from('>18I', b, 0x48); sz = struct.unpack_from('>18I', b, 0x90)
def rd(a):
    for i in range(18):
        if sz[i] and addr[i] <= a < addr[i] + sz[i]: return struct.unpack_from('>I', b, off[i] + a - addr[i])[0]
starts = sorted({int(l.split()[0], 16) for l in open(mapp) if re.match(r'^[0-9A-Fa-f]{8}\s', l)})
xr = collections.defaultdict(list)
for line in open(xrefp):
    f, at, kind, tgt, s = line.rstrip('\n').split('\t')
    xr[int(f, 16)].append((kind, int(tgt, 16), s))
SN = {26:'srr0',27:'srr1',22:'dec',272:'sprg0',273:'sprg1',274:'sprg2',275:'sprg3',1008:'hid0',1009:'hid1',920:'hid2',1011:'hid4',921:'wpar',952:'mmcr0',956:'mmcr1',953:'pmc1',954:'pmc2',957:'pmc3',958:'pmc4',1017:'l2cr',284:'tbl',285:'tbu',1013:'dabr',1010:'iabr',18:'dsisr',19:'dar',912:'gqr0'}
i0 = bisect.bisect_left(starts, lo)
for k in range(i0, len(starts)):
    s = starts[k]
    if s >= hi: break
    e = starts[k + 1] if k + 1 < len(starts) else s + 4
    calls = []; special = set(); n = 0
    for a in range(s, e, 4):
        w = rd(a)
        if w is None: break
        n += 1; op = w >> 26; xo = (w >> 1) & 1023
        if op == 18:
            li = w & 0x03FFFFFC
            if li & 0x02000000: li -= 0x04000000
            t = (a + li) & 0xFFFFFFFF
            calls.append(('' if w & 1 else 'b:') + f'{t:08X}')
        elif op == 31 and xo in (339, 467):
            spr = ((w >> 16) & 31) | (((w >> 11) & 31) << 5)
            if spr in SN: special.add(('mf' if xo == 339 else 'mt') + SN[spr])
        elif op == 31 and xo in (83, 146, 371, 598, 854, 86, 54, 470, 1014, 982): special.add({83:'mfmsr',146:'mtmsr',371:'mftb',598:'sync',854:'eieio',86:'dcbf',54:'dcbst',470:'dcbi',1014:'dcbz',982:'icbi'}[xo])
        elif op == 19 and xo in (50, 150): special.add({50:'rfi',150:'isync'}[xo])
        elif op == 15 and ((w >> 16) & 31) == 0 and (w & 0xFFFF) in (0xCC00, 0xCC01, 0xCD00, 0xCD80, 0xCD01, 0xCD81, 0xCC02, 0xCC03, 0xCC06, 0xCC04, 0xCC05): special.add(f'hw{w & 0xFFFF:X}')
    refs = []
    for kind, t, st in xr.get(s, []):
        if st: refs.append('"' + st[:40] + '"')
        elif kind != 'addr' or not (s <= t < e): refs.append(f'{kind}:{t:08X}')
    refs = list(dict.fromkeys(refs))
    print(f'{s:08X} {4*n:5X} calls[{" ".join(dict.fromkeys(calls))}] {" ".join(sorted(special))} {" ".join(refs[:12])}')
