# Run once on memory_access.h after fast_float.py: saves/restores guest registers in 64-bit pairs on Switch.
p='D:/mp3recomp/wiicompiled/runtime/include/guest_abi/memory_access.h'
s=open(p,encoding='utf-8',newline='').read()
nl='\r\n' if '\r\n' in s else '\n'
assert 'StackGprPair' not in s
def ins(after,text):
    global s
    after=after.replace('\n',nl);assert s.count(after)==1,(s.count(after),after)
    s=s.replace(after,after+text.replace('\n',nl))
ins('''struct __attribute__((packed, may_alias)) StackGprWord {
    uint32_t bits;
};
''','''
// Switch: no page faults are serviced, so a block may cross a page, and 64-bit pairs avoid the
// slow general-to-vector register moves of the Cortex-A57.
struct __attribute__((packed, may_alias)) StackGprPair {
    uint64_t bits;
};
''')
ins('''    static_assert(alignof(Vector) == 1);
    StackGprBlock<Count> values;
''','''#if MKW_FAST_FLOAT
    for (size_t i = 0; i < Count; i += 2) {
        const uint64_t pair = ByteSwap64(reinterpret_cast<const volatile StackGprPair*>(src + 4 * i)->bits);
        values.words[i] = static_cast<uint32_t>(pair >> 32);
        values.words[i + 1] = static_cast<uint32_t>(pair);
    }
    return values;
#endif
''')
ins('''MKW_MEMORY_FORCE_INLINE void WriteStackGprs(uint8_t* dst, StackGprBlock<Count> values) {
''','''#if MKW_FAST_FLOAT
    for (size_t i = 0; i < Count; i += 2)
        reinterpret_cast<volatile StackGprPair*>(dst + 4 * i)->bits =
            ByteSwap64((static_cast<uint64_t>(values.words[i]) << 32) | values.words[i + 1]);
    return;
#endif
''')
open(p,'w',encoding='utf-8',newline='').write(s)
