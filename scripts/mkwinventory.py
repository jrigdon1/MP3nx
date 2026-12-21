# Lists every Mario Kart address in the runtime's sources that a Prime 3 build must replace or leave off:
# native registrations (with their symbol names), MKW_GADDR data addresses and MKW_GUEST_FUNC calls.
# Usage: mkwinventory.py <runtime dir> <out.txt>
import os, re, sys
root, out = sys.argv[1:3]
reg = re.compile(r'(?:REGISTER_NATIVE_[A-Z_]*\(\s*0x([0-9A-Fa-f]{8})\s*,\s*([A-Za-z0-9_]+)|PPC_NATIVE_OVERRIDE(?:_VOID)?\(\s*([0-9A-Fa-f]{8})\s*,\s*([A-Za-z0-9_]+))')
gaddr = re.compile(r'MKW_GADDR(?:_CT)?\(([0-9A-Fa-f]{8})\)')
gfunc = re.compile(r'MKW_GUEST_(?:FUNC|NEXT)\(([0-9A-Fa-f]{8})\)')
rows = []; totals = [0, 0, 0]
for d, _, files in os.walk(os.path.join(root, 'src')):
    for f in sorted(files):
        if not f.endswith(('.cpp', '.h', '.inc')): continue
        p = os.path.join(d, f); s = open(p, encoding='utf-8', errors='replace').read()
        natives = sorted({(m.group(1) or m.group(3)).upper() + ' ' + (m.group(2) or m.group(4)) for m in reg.finditer(s)})
        data = sorted({m.group(1).upper() for m in gaddr.finditer(s)} - {n.split()[0] for n in natives})
        calls = sorted({m.group(1).upper() for m in gfunc.finditer(s)})
        if natives or data or calls:
            rows.append((os.path.relpath(p, root).replace('\\', '/'), natives, data, calls))
            totals[0] += len(natives); totals[1] += len(data); totals[2] += len(calls)
with open(out, 'w', newline='\n') as o:
    o.write(f'# Mario Kart addresses in the runtime: {totals[0]} natives, {totals[1]} data addresses, {totals[2]} calls into game code\n')
    for path, natives, data, calls in rows:
        o.write(f'\n## {path}: {len(natives)} natives, {len(data)} data, {len(calls)} calls\n')
        for n in natives: o.write(f'native {n}\n')
        if data: o.write('data ' + ' '.join(data) + '\n')
        if calls: o.write('calls ' + ' '.join(calls) + '\n')
print(f'{len(rows)} files; natives {totals[0]}, data addresses {totals[1]}, calls {totals[2]}')
