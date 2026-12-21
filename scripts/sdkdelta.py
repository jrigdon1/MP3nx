# Finds blocks of SDK functions that sit at one constant offset from Mario Kart's addresses: for every MKW
# native address (from tmp/mkw_inventory.txt) and every Prime 3 DOL function start, counts the offsets.
# Usage: sdkdelta.py inventory.txt p3_function_dir
import os, re, sys, collections
inv, fdir = sys.argv[1:3]
mk = {}
for line in open(inv):
    m = re.match(r'native ([0-9A-F]{8}) (\S+)', line)
    if m: mk[int(m.group(1), 16)] = m.group(2)
p3 = sorted(int(f[5:13], 16) for f in os.listdir(fdir) if f.startswith('func_') and f[5:13] < '81800000')
p3set = set(p3)
cnt = collections.Counter()
for a in mk:
    for p in p3:
        d = p - a
        if -0x400000 < d < 0x400000: cnt[d] += 1
print(len(mk), 'MKW natives,', len(p3), 'Prime 3 DOL functions')
for d, c in cnt.most_common(25):
    hits = sorted(a for a in mk if a + d in p3set)
    print(f'delta {d:+#x}: {c} hits, MKW {hits[0]:08X}..{hits[-1]:08X}', ' '.join(mk[h].split('_8')[0] for h in hits[:4]))
