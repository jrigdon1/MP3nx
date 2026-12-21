# Adds the Switch-only float path (MKW_FAST_FLOAT) to the runtime headers. Run once on unpatched headers.
# Same conversions and rounding points; only the checks for NaN payloads, signaling NaNs and the FLT_MIN edge go.
# ARM computes subnormals like the Wii does, and its flush mode (FPCR.FZ) follows the game's FPSCR[NI] as before.
I='D:/mp3recomp/wiicompiled/runtime/include/'
def patch(name,subs):
    p=I+name;s=open(p,encoding='utf-8',newline='').read()
    crlf='\r\n' in s
    s=s.replace('\r\n','\n')
    for a,b in subs:
        assert s.count(a)==1,(name,s.count(a),a[:90])
        s=s.replace(a,b)
    open(p,'w',encoding='utf-8',newline='').write(s.replace('\n','\r\n') if crlf else s)
def early(sig,body):  # fast body in front of the exact one
    return (sig+'\n{\n',sig+'\n{\n#if MKW_FAST_FLOAT\n    '+body+'\n#endif\n')
patch('isa/ppc_isa_config.h',[('inline constexpr bool MkwStateFreeAbiEnabled','''// Float helpers without the checks for rare values: each check moves a result from a float register to an
// integer one and branches on it, which costs the Switch's Cortex-A57 more than the arithmetic.
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(MKW_EXACT_FLOAT)
#define MKW_FAST_FLOAT 1
#else
#define MKW_FAST_FLOAT 0
#endif

inline constexpr bool MkwStateFreeAbiEnabled''')])
patch('isa/ppc_isa_float.h',[
 early('inline float PpcForceSingleValueInline(double value)','return static_cast<float>(value);'),
 early('inline float PpcFlushSingleForNiInline(float value)','return value;'),
 early('inline double PpcForce25BitInline(double value)','''// In the float registers; infinities and zeros come out unchanged.
    return vget_lane_f64(vreinterpret_f64_u64(vand_u64(
        vadd_u64(vreinterpret_u64_f64(vdup_n_f64(value)), vdup_n_u64(1ULL << 27)), vdup_n_u64(~0xFFFFFFFULL))), 0);'''),
 early('inline int32_t PpcClampIntegerWordInline(double value)','''int32_t word; // saturates like the Wii; only NaN differs (0)
    __asm__("fcvtzs %w0, %d1" : "=r"(word) : "w"(value));
    return value == value ? word : static_cast<int32_t>(0x80000000u);'''),
 early('MKW_PPC_FORCE_INLINE T PpcFpModeOperandInline(T value)','return value;'),
 early('inline float PpcPsMaddLaneAddendInline(float b)','return Subtract ? -b : b;'),
 early('inline double PpcAccurateSingleMaddIntermediateInline(double a, double c, double b)','return std::fma(a, SingleMultiplier ? c : PpcForce25BitInline(c), Subtract ? -b : b);'),
 early('inline bool PpcSingleResultNeedsGenericInline(float result)','return false;'),
 early('inline uint64_t PpcPairNanLaneBitsInline(PpcPairVec value)','return 0;'),
 early('inline PpcPairVec PpcNegateNonNanLanesInline(PpcPairVec value)','return vneg_f32(value);'),
 early('inline bool PpcSingleBitsWidenOnHostInline(uint32_t value)','return true;'),
 early('inline float PpcSingleValueInline(PpcLoadedSingle v)','return v.value;'),
 early('inline float PpcMaddSingleInline(A a, C c, B b)','''const float fused = std::fma(PpcSingleValueInline(a), PpcSingleValueInline(c),
                                 Subtract ? -PpcSingleValueInline(b) : PpcSingleValueInline(b));
    return Negate ? -fused : fused;'''),
 early('inline float PpcPairedSumInline(float a, float b)','return a + b;'),
])
patch('isa/ppc_isa_quantized.h',[
 early('inline uint32_t PpcLoadPsqFloatBitsInline(uint32_t value)','return value;'),
 early('inline uint32_t PpcStorePsqFloatBitsInline(uint32_t value)','return value;'),
 early('inline uint64_t PpcLoadPairPsqFloatBitsPackedInline(uint64_t value)','return value;'),
 early('inline uint64_t PpcStorePairPsqFloatBitsPackedInline(uint64_t value)','return value;'),
 early('inline double PpcLoadPairPsqFloatFromHostInline(const uint8_t* host)','''double pair;
    std::memcpy(&pair, host, sizeof(pair));
    return vget_lane_f64(vreinterpret_f64_u8(vrev64_u8(vreinterpret_u8_f64(vdup_n_f64(pair)))), 0);'''),
 early('inline void PpcStorePairPsqFloatToHostInline(uint8_t* host, double value)','''const double bytes = vget_lane_f64(vreinterpret_f64_u8(vrev64_u8(vreinterpret_u8_f64(vdup_n_f64(value)))), 0);
    std::memcpy(host, &bytes, sizeof(bytes));
    return;'''),
])
sig='MKW_MEMORY_FORCE_INLINE uint32_t %s {\n'
f='''#if MKW_FAST_FLOAT
    return PpcBitCastToU32Inline(static_cast<float>(value));
#endif
'''
patch('guest_abi/memory_access.h',[(sig%n,sig%n+f) for n in ('ConvertPpcDoubleToSingleBits(double value)','ConvertPpcKnownSingleToSingleBits(double value)')]+
 [(sig%'ConvertPpcShadowedSingleToSingleBits(double value, float shadow)',sig%'ConvertPpcShadowedSingleToSingleBits(double value, float shadow)'+f)])
