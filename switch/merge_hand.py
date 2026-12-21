"""The nine changes merge_hunks.py leaves over, by hand."""
import re
S='D:/mp3recomp/switch/stage/';B='D:/mp3recomp/tmp/nxpatches/bad/'
rd=lambda p:open(p,encoding='utf8',newline='').read().replace('\r\n','\n')
def wr(p,s): open(p,'w',encoding='utf8',newline='').write(s)
def sub(s,a,b,n=1):
    assert s.count(a)==n,(s.count(a),a[:80]); return s.replace(a,b)
p=S+'runtime/src/perf_diag.cpp';s=rd(p)
s=sub(s,'ax blk/s=%llu tickCap/s=%llu\\n"','ax blk/s=%llu tickCap/s=%llu yield/s=%llu\\n"')
s=sub(s,'(unsigned long long)iv.axTickCaps);','(unsigned long long)iv.axTickCaps, (unsigned long long)iv.axTickYields);');wr(p,s)
p=S+'runtime/include/abi_bridge.h';s=rd(p)
s=sub(s,'kIndirectDispatchCacheBits = 12;','kIndirectDispatchCacheBits = 14;')
s=sub(s,'        cached = {address, record, IsPlainRawDispatch(record) ? record->entry : nullptr};','        if (cached.record != nullptr) victim = cached;  // see PromoteVictim\n        cached = {address, record, IsPlainRawDispatch(record) && FastEntriesAllowed() ? record->entry : nullptr};')
i=s.index('// Indirect jump (bctr without link)');h,t=s[:i],s[i:]
t=t.replace('inline void InvokeIndirectJumpSlow(','inline void InvokeIndirectJumpResolve(',1).replace('inline void InvokeIndirectCpuSlow(','inline void InvokeIndirectCpuResolve(',1)
a=t.index('// Every bctrl/bctr.');b=t.index('#if defined(__SWITCH__)\n// perf.cfg `eabi_verify');assert a<b
s=h+t[:a]+t[b:];wr(p,s)
p=S+'runtime/include/ppc_runtime.h';s=rd(p);d=rd(B+'02-runtime-cpu.patch-ppc_runtime.h.patch').split('\n')
k=next(i for i,l in enumerate(d) if l.startswith('@@'));new=[l[1:] for l in d[k+1:] if l[:1] in (' ','+')]
j=s.index('#include "isa/ppc_isa_config.h"');m=s.index(new[0]);wr(p,s[:m]+'\n'.join(new)+'\n')
p=S+'runtime/src/hle/gx/gx_stubs.cpp';s=rd(p);log=rd('D:/mp3recomp/tmp/merge.log')
a=s.index('extern "C" void GX__DrawDone_8016eab0() {');b=s.index('PPC_NATIVE_OVERRIDE_VOID(8016eab0')
L=log[log.index('--- LEFT runtime/src/hle/gx/gx_stubs.cpp'):].split('\n')[1:]
L=L[:next(i for i,l in enumerate(L) if 'PPC_NATIVE_OVERRIDE_VOID(8016eab0' in l)]
wr(p,s[:a]+'\n'.join(l[1:] for l in L if l[:1] in(' ','+'))+'\n'+s[b:])
p=S+'aurora-main/lib/gx/command_processor.cpp';s=rd(p)
a=s.index('  auto& entry = cache[liveHash & (CacheSize - 1)];');b=s.index('  nextVictim[set] = (victim % Ways + 1) % Ways;')
L=log[log.index('--- LEFT aurora-main/lib/gx/command_processor'):].split('\n')
L=[l[1:] for l in L if l[:1]=='+'];L=L[L.index('  constexpr size_t Ways = 4;'):L.index('  nextVictim[set] = (victim % Ways + 1) % Ways;')]
wr(p,s[:a]+'\n'.join(L+['  }'])+'\n'+s[b:]);print('ok')
