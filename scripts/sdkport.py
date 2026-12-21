# Re-registers the runtime's Mario Kart SDK natives at their Prime 3 addresses.
#
# Reads projects/prime3/include/prime3_sdk_map.inc (Mario Kart address -> Prime 3 address) and every native
# registration in runtime/src, and writes projects/prime3/native/prime3_sdk_natives.cpp: one registration per
# mapped native, at the Prime 3 address, with the same macro kind (a PPC_NATIVE_OVERRIDE keeps its signature,
# which the translator reads for the ABI). The runtime/src registrations themselves are skipped in a
# RECOMP_GAME=prime3 build (abi_bridge.h), and the translator only scans projects/prime3/native.
#
# Each native must have external linkage; the script finds its definition and copies the declaration, and
# stops if a native is static or in an anonymous namespace.
#
# Usage: sdkport.py <wiicompiled dir> [--check]   (--check: report only, write nothing)
import os, re, sys

root = sys.argv[1]
check = '--check' in sys.argv[2:]
src = os.path.join(root, 'runtime', 'src')
map_path = os.path.join(root, 'projects', 'prime3', 'include', 'prime3_sdk_map.inc')
out_path = os.path.join(root, 'projects', 'prime3', 'native', 'prime3_sdk_natives.cpp')


def strip_comments(text):
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith('//', i):
            j = text.find('\n', i)
            i = n if j < 0 else j
        elif text.startswith('/*', i):
            j = text.find('*/', i + 2)
            out.append(' ' * ((n if j < 0 else j + 2) - i)); i = n if j < 0 else j + 2
        elif c == '"' or c == "'":
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            out.append(text[i:j + 1]); i = j + 1
        else:
            out.append(c); i += 1
    return ''.join(out)


mapping, names = {}, {}
for line in open(map_path, encoding='utf-8'):
    m = re.match(r'\s*PRIME3_SDK\(\s*0x([0-9A-Fa-f]{8})\s*,\s*(0x[0-9A-Fa-f]{8}|0)\s*,\s*"([^"]*)"\s*\)', line)
    if m:
        mkw = int(m.group(1), 16)
        if mkw in mapping:
            sys.exit(f'duplicate Mario Kart address {mkw:08X} in {map_path}')
        mapping[mkw] = int(m.group(2), 16)
        names[mkw] = m.group(3)
p3_seen = {}
for mkw, p3 in mapping.items():
    if p3 and p3 in p3_seen:
        sys.exit(f'Prime 3 address {p3:08X} is listed twice ({p3_seen[p3]:08X} and {mkw:08X})')
    p3_seen[p3] = mkw

sources = {}
for dirpath, _, files in os.walk(src):
    for f in files:
        if f.endswith(('.cpp', '.h', '.hpp', '.inc')):
            p = os.path.join(dirpath, f)
            sources[p] = strip_comments(open(p, encoding='utf-8', errors='replace').read())

override = re.compile(r'PPC_NATIVE_OVERRIDE(_VOID)?\(\s*([0-9A-Fa-f]{8})\s*,\s*(\w+)\s*,(.*?)\)\s*;', re.S)
register = re.compile(r'REGISTER_NATIVE_(FUNCTION|FUNCTION_AS|WRAPPER_AS|REPLACEMENT_AS)\(\s*0x([0-9A-Fa-f]{8})\s*,\s*(\w+)\s*(?:,\s*("[^"]*"))?\s*\)\s*;')
regs = []  # (mkw, kind, name, extra, file)
for p, text in sources.items():
    if os.path.basename(p) == 'hle_stubs.h' or os.path.basename(p) == 'abi_bridge.h':
        continue
    for m in override.finditer(text):
        regs.append((int(m.group(2), 16), 'override_void' if m.group(1) else 'override', m.group(3), m.group(4).strip(), p))
    for m in register.finditer(text):
        regs.append((int(m.group(2), 16), m.group(1), m.group(3), m.group(4), p))


def find_definition(name):
    pat = re.compile(r'(^|[;}\n])\s*((?:extern\s+"C"\s+)?(?:\[\[\w+\]\]\s*)?(?:static\s+)?(?:inline\s+)?[\w:<>\*&\s]+?[\s\*&])' + re.escape(name) +
                     r'\s*\(([^;{]*?)\)\s*(?:noexcept\s*)?\{')
    hits = []
    for p, text in sources.items():
        if not p.endswith('.cpp'):
            continue
        for m in pat.finditer(text):
            prefix = m.group(2).strip()
            if re.search(r'\b(return|else|if|while)\b', prefix):
                continue
            hits.append((p, prefix, ' '.join(m.group(3).split()), m.start(2)))
        # os_init.cpp's PPC_SPR_STUB_BODY(name, message) defines extern "C" void name().
        for m in re.finditer(r'PPC_SPR_STUB_BODY\(\s*' + re.escape(name) + r'\s*,', text):
            hits.append((p, 'extern "C" void', '', m.start()))
        # nand_async.cpp's NAND_ASYNC_FWD_BODY*(name, sync, (params), (args)) defines extern "C" int32_t name(params).
        for m in re.finditer(r'NAND_ASYNC_FWD_BODY\w*\(\s*' + re.escape(name) + r'\s*,\s*\w+\s*,\s*\(([^)]*)\)', text):
            hits.append((p, 'extern "C" int32_t', ' '.join(m.group(1).split()), m.start()))
        # os_interrupt.cpp's EXI_CHANNEL_STUB(name, limit, label) defines extern "C" uint32_t name(uint32_t channel).
        for m in re.finditer(r'EXI_CHANNEL_STUB\(\s*' + re.escape(name) + r'\s*,', text):
            hits.append((p, 'extern "C" uint32_t', 'uint32_t channel', m.start()))
        # gx_fatal_stubs.cpp's GX_FATAL_STUB(addr, sym) defines extern "C" void gx_stub_<addr>(CpuContext* ctx).
        sm = re.fullmatch(r'gx_stub_(\w+)', name)
        if sm:
            for m in re.finditer(r'GX_FATAL_STUB\(\s*' + re.escape(sm.group(1)) + r'\s*,', text):
                hits.append((p, 'extern "C" void', 'CpuContext* ctx', m.start()))
    return hits


def in_anonymous_namespace(text, pos):
    stack = []
    for m in re.finditer(r'namespace\s*(\w*)\s*\{|\{|\}', text[:pos]):
        tok = m.group(0)
        if tok.startswith('namespace'):
            stack.append('anon' if not m.group(1) else 'named')
        elif tok == '{':
            stack.append('block')
        elif stack:
            stack.pop()
    return 'anon' in stack


emit, problems, unmapped, skipped = [], [], [], []
decls = {}
for mkw, kind, name, extra, p in sorted(regs):
    if mkw not in mapping:
        unmapped.append((mkw, name))
        continue
    p3 = mapping[mkw]
    if not p3:
        skipped.append((mkw, name))
        continue
    if name not in decls:
        hits = find_definition(name)
        if len(hits) != 1:
            problems.append(f'{name}: {len(hits)} definitions found')
            continue
        path, prefix, args, pos = hits[0]
        if re.search(r'\bstatic\b', prefix) or in_anonymous_namespace(sources[path], pos):
            problems.append(f'{name}: internal linkage in {os.path.relpath(path, root)}')
            continue
        ret = re.sub(r'(\bextern\s+"C"|\binline\b|\[\[\w+\]\])\s*', '', prefix).strip()
        attr = ' '.join(re.findall(r'\[\[\w+\]\]', prefix))
        ret = (attr + ' ' + ret).strip()
        linkage = 'extern "C" ' if 'extern "C"' in prefix else ''
        decls[name] = f'{linkage}{ret} {name}({args});'
    emit.append((p3, mkw, kind, name, extra, names[mkw]))

print(f'{len(regs)} registrations in runtime/src; {len(emit)} ported, {len(skipped)} stripped in Prime 3, '
      f'{len(unmapped)} not mapped yet')
for x in problems:
    print('PROBLEM', x)
if problems:
    sys.exit(1)
if check:
    sys.exit(0)

lines = ['// Generated by scripts/sdkport.py from projects/prime3/include/prime3_sdk_map.inc. Do not edit.',
         '// The runtime\'s Mario Kart SDK natives, registered at their Prime 3 addresses.',
         '#define RECOMP_GAME_NATIVE_SOURCE 1',
         '#if !defined(RECOMP_GAME_PRIME3)',
         '#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"',
         '#endif',
         '#include <cstdint>',
         '#include "abi_bridge.h"',
         '#include "hle_stubs.h"',
         '#include "ppc_runtime.h"',
         '',
         '// Definitions live in runtime/src.']
lines += sorted(set(decls[e[3]] for e in emit))
lines.append('')
for p3, mkw, kind, name, extra, label in sorted(emit):
    a = f'{p3:08X}'
    lines.append(f'// {label} (Mario Kart {mkw:08X})')
    if kind == 'override':
        lines.append(f'PPC_NATIVE_OVERRIDE({a}, {name}, {extra});')
    elif kind == 'override_void':
        lines.append(f'PPC_NATIVE_OVERRIDE_VOID({a}, {name}, {extra});')
    elif kind == 'FUNCTION':
        lines.append(f'REGISTER_NATIVE_FUNCTION(0x{a}, {name});')
    else:
        lines.append(f'REGISTER_NATIVE_{kind}(0x{a}, {name}, {extra});')
text = '\r\n'.join(lines) + '\r\n'
old = open(out_path, encoding='utf-8', newline='').read() if os.path.exists(out_path) else None
if old != text:
    open(out_path, 'w', encoding='utf-8', newline='').write(text)
    print('wrote', out_path)
else:
    print('unchanged', out_path)
