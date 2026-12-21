# Re-spaces the RSO modules in recomp.yml so each one has room for the whole file while the game links it
# (see rsopins.py). Rewrites load_address and the room comment of every module line and memory.size.
# Usage: rsorespace.py recomp.yml   (prints the new end; reads RSO headers only)
import re, struct, sys
a32 = lambda x: (x + 31) & ~31
yml = sys.argv[1]
text = open(yml, encoding='utf-8').read()
line_re = re.compile(r'^(\s*- \{ path: (\S+\.rso), format: rso, load_address: )0x[0-9A-Fa-f]+( \}).*$', re.M)
addr = None
def place(m):
    global addr
    b = open(m.group(2), 'rb').read()
    if addr is None:
        addr = 0x81800000
    fixed, bss = struct.unpack_from('>I', b, 0x30)[0], struct.unpack_from('>I', b, 0x1C)[0]
    room = max(a32(len(b)), a32(fixed) + a32(bss))
    line = f'{m.group(1)}0x{addr:08X}{m.group(3)}  # room 0x{room:X} (file 0x{len(b):X}, resident 0x{a32(fixed) + a32(bss):X})'
    addr += room
    return line
text, n = line_re.subn(place, text)
size = ((addr - 0x80000000) + 0xFFFFF) & ~0xFFFFF
text = re.sub(r'(\n  size: )0x[0-9A-Fa-f]+', lambda m: f'{m.group(1)}0x{size:08X}', text, count=1)
text = text.replace('# 24 MiB MEM1 + 6 MiB above it for the RSO modules',
                    '# 24 MiB MEM1 + room above it for the RSO modules')
open(yml, 'w', encoding='utf-8', newline='').write(text)
print(f'{n} modules placed, end 0x{addr:08X}, memory.size 0x{size:08X}')
