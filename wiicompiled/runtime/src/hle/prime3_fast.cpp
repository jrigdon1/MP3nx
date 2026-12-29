// Prime 3: costly game functions written out by hand (NOTES.md "Prime 3: native pieces"). scripts/patch_shards.py calls them at the start of the
// translated ones; false = the translated code goes on. perf.cfg `fast_game 0` (PC: PRIME_FAST=0): all translated. PC test: PRIME_FAST=2
// runs both on the same data and compares every value written.
#include "guest_abi/dispatch.h"
#include "guest_abi/memory_access.h"
#include "memory.h"
#include "ppc_runtime.h"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
// The code below names the Trilogy's addresses. P3 and S3 (distances from r13) turn them into the standalone game's when it is built for
// that one; an address without a counterpart in the table does not compile.
#if defined(RECOMP_TRILOGY)
consteval uint32_t P3(uint32_t a) { return a; }
consteval uint32_t S3(uint32_t a) { return a; }
constexpr uint32_t kSpecialMode = 0x3538, kModules = 0x81800000u, kModulesEnd = 0x81DE4000u; // the separately loaded modules
constexpr bool kFeedsEarly = true;
#else
struct P3Pair { uint32_t trilogy, own; };
constexpr P3Pair kP3Addresses[] = {
#include "../../../projects/prime3/include/prime3_fast_addresses.inc"
};
constexpr P3Pair kP3Small[] = {
#include "../../../projects/prime3/include/prime3_fast_small.inc"
};
consteval uint32_t P3(uint32_t a) { for (const P3Pair& p : kP3Addresses) if (p.trilogy == a) return p.own; throw "not in prime3_fast_addresses.inc"; }
consteval uint32_t S3(uint32_t a) { for (const P3Pair& p : kP3Small) if (p.trilogy == a) return p.own; throw "not in prime3_fast_small.inc"; }
constexpr uint32_t kSpecialMode = 0x3530, kModules = 0x81800000u, kModulesEnd = 0x81E062C0u;
constexpr bool kFeedsEarly = false; // its older sound library never fills the line of the first echoes (804C299C reads it only)
#endif
extern "C" uint64_t PPC_ReadTimeBase();
extern "C" void GxNotifyGuestRamDmaWrite(uint32_t addr, uint32_t size);
extern "C" bool GxLoadMatrixSet(const uint16_t* index, const uint8_t* slot, uint32_t count); // gx/gx_transform.cpp
#if defined(__SWITCH__)
extern "C" int kartpad_opt(const char* key, int fallback);
#else
extern uint64_t g_testClock; // ppc_helpers.cpp
#endif

// The game rounds after every step, in its order. The runtime is built with -ffast-math, which allows other orders and fused steps.
#pragma float_control(precise, on)
#pragma clang fp contract(off)

#if !defined(__SWITCH__)
extern void (*g_gxTrace)(uint32_t kind, uint32_t a, uint32_t b); // gx/gx_dl.cpp
extern bool g_gxDrop;
#endif
namespace {
// 0 off, 1 on, 2 both and compare (PC only), 3 on and off by turns with the times in the log ("[fast]"), 6 the same for the drawing code alone, 8 for setting up materials alone
int Setting() {
#if defined(__SWITCH__)
    static const int mode = [] { int v = kartpad_opt("fast_game", 1); if (v == 2) v = 1; std::fprintf(stderr, "[fast] native parts of the game: %s\n", v == 0 ? "off" : v == 3 ? "on and off by turns" : v == 6 ? "on, drawing by turns" : v == 8 ? "on, new materials by turns" : "on"); return v; }();
#else
    static const int mode = [] { const char* v = std::getenv("PRIME_FAST"); return v ? std::atoi(v) : 1; }();
#endif
    return mode;
}
bool g_turn = true; // only the game's thread uses it
inline int Mode() { const int s = Setting(); return s == 3 ? g_turn : s; }
inline uint32_t R32(uint32_t a) { return MemoryInline::FlatLoad<uint32_t>(a); }
inline int32_t RS16(uint32_t a) { return static_cast<int16_t>(MemoryInline::FlatLoad<uint16_t>(a)); }
inline float RF(uint32_t a) { return std::bit_cast<float>(R32(a)); }
inline void W32(uint32_t a, uint32_t v) { MemoryInline::FlatStore<uint32_t>(a, v); }
inline void W16(uint32_t a, int32_t v) { MemoryInline::FlatStore<uint16_t>(a, static_cast<uint16_t>(v)); }
inline float Swap(uint32_t raw) { return std::bit_cast<float>(__builtin_bswap32(raw)); }
inline uint32_t Swap(float v) { return __builtin_bswap32(std::bit_cast<uint32_t>(v)); }
inline size_t Room(uint32_t addr) {
    if (addr >= Memory::kMem1CachedBase && addr < Memory::kMem1CachedBase + Memory::kMem1Size) return Memory::kMem1CachedBase + Memory::kMem1Size - addr;
    if (addr >= Memory::kMem2CachedBase && addr < Memory::kMem2CachedEnd) return Memory::kMem2CachedEnd - addr;
    return 0;
}
using Clock = std::chrono::steady_clock;
double Ms(Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); }

// ---- The reverb of the sound library (AXFXReverbHi with floats, 804C12F8): 96 samples of three channels per call. ----
// The game goes sample by sample through eleven delay lines. No line feeds itself within a block, so each goes over the whole block here.
constexpr int kLen = 96;
void ToInt(const float* in, float gain, int32_t* out) { // fctiwz: towards zero, held at the ends
#if defined(__aarch64__)
    for (int i = 0; i < kLen; i += 4) vst1q_s32(out + i, vcvtq_s32_f32(vmulq_n_f32(vld1q_f32(in + i), gain)));
#else
    for (int i = 0; i < kLen; ++i) {
        const float v = in[i] * gain;
        out[i] = v >= 2147483648.0f ? INT32_MAX : v > -2147483648.0f ? static_cast<int32_t>(v) : INT32_MIN;
    }
#endif
}
// a comb: total += line; line = in + line * gain
void Comb(uint32_t line, uint32_t at, uint32_t len, float gain, const float* __restrict in, float* __restrict total) {
    uint32_t* __restrict b = reinterpret_cast<uint32_t*>(Memory::GetPointer(line));
    for (int i = 0; i < kLen;) {
        const int n = static_cast<int>(std::min<uint32_t>(len - at, kLen - i));
        uint32_t* __restrict p = b + at;
        for (int k = 0; k < n; ++k) {
            const float d = Swap(p[k]);
            total[i + k] = total[i + k] + d;
            p[k] = Swap(in[i + k] + d * gain);
        }
        i += n;
        if ((at += n) >= len) at = 0;
    }
}
// an all-pass: w = v + line * gain; v = line - w * gain; line = w
void AllPass(uint32_t line, uint32_t at, uint32_t len, float gain, float* __restrict v) {
    uint32_t* __restrict b = reinterpret_cast<uint32_t*>(Memory::GetPointer(line));
    for (int i = 0; i < kLen;) {
        const int n = static_cast<int>(std::min<uint32_t>(len - at, kLen - i));
        uint32_t* __restrict p = b + at;
        for (int k = 0; k < n; ++k) {
            const float d = Swap(p[k]), w = v[i + k] + d * gain;
            p[k] = Swap(w);
            v[i + k] = d - w * gain;
        }
        i += n;
        if ((at += n) >= len) at = 0;
    }
}
struct Span { uint32_t addr, bytes; };
// what a call reads and writes; false = something unexpected, left to the game
bool ReverbSpans(uint32_t bus, uint32_t s, std::vector<Span>* out) {
    Span list[32]; int n = 0;
    bool ok = true;
    auto line = [&](uint32_t ptr, uint32_t at, uint32_t len) {
        ok = ok && len != 0 && len < 0x100000 && at < len && (ptr & 3) == 0 && Room(ptr) >= len * 4;
        if (n < 32) list[n++] = {ptr, len * 4};
    };
    for (int c = 0; c < 3; ++c) {
        for (int k = 0; k < 3; ++k) ok = ok && R32(s + 0xC + 4 * k) < R32(s + 0x18);
        line(R32(s + 4 * c), R32(s + 0x14), R32(s + 0x18));
        if (R32(s + 0x3C)) line(R32(s + 0x2C + 4 * c), R32(s + 0x38), R32(s + 0x3C));
        for (int k = 0; k < 3; ++k) line(R32(s + 0x44 + 12 * c + 4 * k), R32(s + 0x68 + 4 * k), R32(s + 0x74 + 4 * k));
        for (int k = 0; k < 2; ++k) line(R32(s + 0x98 + 8 * c + 4 * k), R32(s + 0xB0 + 4 * k), R32(s + 0xB8 + 4 * k));
        line(R32(s + 0xC8 + 4 * c), R32(s + 0xD4 + 4 * c), R32(s + 0xE0 + 4 * c));
        line(R32(bus + 4 * c), 0, kLen);
    }
    const uint32_t more = R32(s + 0x13C);
    if (more) for (int c = 0; c < 3; ++c) line(R32(more + 4 * c), 0, kLen);
    if (const uint32_t extra = R32(s + 0x138)) for (int c = 0; c < 3; ++c) { // only read; must not be one of the outputs
        const uint32_t p = R32(extra + 4 * c);
        ok = ok && (p & 3) == 0 && Room(p) >= kLen * 4;
        for (int i = 0; i < n; ++i) ok = ok && (p + kLen * 4 <= list[i].addr || p >= list[i].addr + list[i].bytes);
    }
    if (!ok) return false;
    for (int i = 0; i < n; ++i) for (int j = 0; j < i; ++j)
        if (list[i].addr < list[j].addr + list[j].bytes && list[j].addr < list[i].addr + list[i].bytes) return false;
    if (out) { out->assign(list, list + n); out->push_back({s, 0x148}); }
    return true;
}
void Reverb(uint32_t bus, uint32_t s) {
    const float damp = RF(s + 0x108), keep = 1.0f - damp, pass = RF(s + 0xF8), wet = 0.6f * RF(s + 0x134), cross = 0.5f * RF(s + 0x12C);
    const uint32_t extra = R32(s + 0x138), more = R32(s + 0x13C), earlyLen = R32(s + 0x18), preLen = R32(s + 0x3C);
    alignas(16) float in[kLen], early[kLen], sum[3][kLen];
    for (int c = 0; c < 3; ++c) {
        const uint32_t* a = reinterpret_cast<const uint32_t*>(Memory::GetPointer(R32(bus + 4 * c)));
        if (extra) {
            const uint32_t* b = reinterpret_cast<const uint32_t*>(Memory::GetPointer(R32(extra + 4 * c)));
            for (int i = 0; i < kLen; ++i) in[i] = static_cast<float>(static_cast<int32_t>(__builtin_bswap32(a[i]) + __builtin_bswap32(b[i])));
        } else for (int i = 0; i < kLen; ++i) in[i] = static_cast<float>(static_cast<int32_t>(__builtin_bswap32(a[i])));

        // first echoes: three taps of one line, the third is where the input goes in
        uint32_t* line = reinterpret_cast<uint32_t*>(Memory::GetPointer(R32(s + 4 * c)));
        uint32_t t0 = R32(s + 0xC), t1 = R32(s + 0x10), t2 = R32(s + 0x14);
        const float g0 = RF(s + 0x20), g1 = RF(s + 0x24), g2 = RF(s + 0x28);
        for (int i = 0; i < kLen; ++i) {
            const float a0 = g0 * Swap(line[t0]), a1 = g1 * Swap(line[t1]), a2 = g2 * Swap(line[t2]);
            if (kFeedsEarly) line[t2] = Swap(in[i]);
            early[i] = a2 + (a0 + a1);
            if (++t0 >= earlyLen) t0 = 0;
            if (++t1 >= earlyLen) t1 = 0;
            if (++t2 >= earlyLen) t2 = 0;
        }
        if (preLen) {
            uint32_t* p = reinterpret_cast<uint32_t*>(Memory::GetPointer(R32(s + 0x2C + 4 * c)));
            uint32_t at = R32(s + 0x38);
            for (int i = 0; i < kLen; ++i) {
                const float d = Swap(p[at]);
                p[at] = Swap(in[i]);
                in[i] = d;
                if (++at >= preLen) at = 0;
            }
        }
        float* v = sum[c];
        for (int i = 0; i < kLen; ++i) v[i] = 0.0f;
        for (int k = 0; k < 3; ++k) Comb(R32(s + 0x44 + 12 * c + 4 * k), R32(s + 0x68 + 4 * k), R32(s + 0x74 + 4 * k), RF(s + 0x8C + 4 * k), in, v);
        for (int k = 0; k < 2; ++k) AllPass(R32(s + 0x98 + 8 * c + 4 * k), R32(s + 0xB0 + 4 * k), R32(s + 0xB8 + 4 * k), pass, v);
        float low = RF(s + 0xFC + 4 * c);
        for (int i = 0; i < kLen; ++i) v[i] = low = keep * v[i] + damp * low;
        W32(s + 0xFC + 4 * c, std::bit_cast<uint32_t>(low));
        const uint32_t at = R32(s + 0xD4 + 4 * c), len = R32(s + 0xE0 + 4 * c);
        AllPass(R32(s + 0xC8 + 4 * c), at, len, pass, v);
        W32(s + 0xD4 + 4 * c, (at + kLen) % len);
        for (int i = 0; i < kLen; ++i) v[i] = v[i] * wet + early[i];
    }
    alignas(16) float mix[3][kLen];
    alignas(16) int32_t whole[kLen];
    for (int i = 0; i < kLen; ++i) {
        const float l = sum[0][i], r = sum[1][i], b = sum[2][i];
        mix[0][i] = l + (r + b) * cross;
        mix[1][i] = r + (l + b) * cross;
        mix[2][i] = b + (l + r) * cross;
    }
    for (int pair = 0; pair < (more ? 2 : 1); ++pair) for (int c = 0; c < 3; ++c) {
        uint32_t* p = reinterpret_cast<uint32_t*>(Memory::GetPointer(R32((pair ? more : bus) + 4 * c)));
        ToInt(mix[c], RF(s + (pair ? 0x144 : 0x140)), whole);
        for (int i = 0; i < kLen; ++i) p[i] = __builtin_bswap32(static_cast<uint32_t>(whole[i]));
    }
    auto step = [&](uint32_t at, uint32_t len) { W32(s + at, (R32(s + at) + kLen) % len); };
    for (int k = 0; k < 3; ++k) step(0xC + 4 * k, earlyLen);
    if (preLen) step(0x38, preLen);
    for (int k = 0; k < 3; ++k) step(0x68 + 4 * k, R32(s + 0x74 + 4 * k));
    for (int k = 0; k < 2; ++k) step(0xB0 + 4 * k, R32(s + 0xB8 + 4 * k));
}

// ---- The sorted object lists (CSortedListManager::CalculateIntersections, 8026944C). ----
// All objects are kept sorted by the six sides of their boxes; the search takes those that overlap a box along one axis and links them.
// The game looks at each object first (its flags, far apart in memory), links it and only then sorts out by the other two axes. Here the
// boxes, which lie side by side in the lists, are looked at first, and only objects that pass are touched. Same list, same order.
constexpr uint32_t kNode = 0x2C, kIds = 0x16000, kCount = 0x17000, kSide = 0x1004;
inline void Fetch(uint32_t addr) { __builtin_prefetch(MKW_FLAT_GUEST_BASE + addr); }
struct Query { uint32_t lists; int list, a0, a1, b0, b1; float box[6]; int filter; uint64_t want, refuse; };
inline uint64_t R64(uint32_t a) { return static_cast<uint64_t>(R32(a)) << 32 | R32(a + 4); }
bool Wanted(const Query& q, uint32_t object) {
    if (R32(object + 0x38) >> 30) return false;
    const uint64_t m = R64(object + 0x78);
    switch (q.filter) {
    case 1: return (m & q.want) != 0;
    case 2: return (m & q.refuse) == 0;
    case 3: return (m & q.want) != 0 && (m & q.refuse) == 0;
    case 4: return false;
    default: return true;
    }
}
int32_t Search(const Query& q, const int from[3], const int to[3]) {
    int32_t head = -1, tail = -1;
    struct Hit { int16_t id; uint32_t object; } hits[32];
    int n = 0;
    auto flush = [&] {
        for (int i = 0; i < n; ++i) {
            if (!Wanted(q, hits[i].object)) continue;
            const int32_t id = hits[i].id;
            const uint32_t next = q.lists + static_cast<uint32_t>(id) * kNode + 0x28;
            if (head == -1) { W16(next, -1); head = tail = id; }
            else if (RS16(next) == -1 && id != tail) { W16(next, head); head = id; }
        }
        n = 0;
    };
    // the three stretches of the game: its own two, then the shorter way to those that enclose the box on this axis
    for (int part = 0; part < 3; ++part) {
        const int side = part == 0 ? q.list : part == 1 ? q.list + 3 : (from[2] == 0 ? q.list : q.list + 3);
        const uint32_t ids = q.lists + kIds + static_cast<uint32_t>(side) * kSide;
        for (int i = from[part]; i < to[part]; ++i) {
            Fetch(q.lists + static_cast<uint32_t>(RS16(ids + 2 * static_cast<uint32_t>(i + 8))) * kNode + 4);
            const int32_t id = RS16(ids + 2 * static_cast<uint32_t>(i));
            const uint32_t node = q.lists + static_cast<uint32_t>(id) * kNode, box = node + 4;
            if (part == 2) {
                if (from[2] == 0) { if (!(RF(box + 4 * (q.list + 3)) > q.box[q.list + 3])) continue; }
                else if (!(RF(box + 4 * q.list) < q.box[q.list])) continue;
            }
            if (RF(box + 4 * q.a0) > q.box[q.a1] || RF(box + 4 * q.a1) < q.box[q.a0] || RF(box + 4 * q.b0) > q.box[q.b1] || RF(box + 4 * q.b1) < q.box[q.b0]) continue;
            const uint32_t object = R32(node);
            Fetch(object + 0x38);
            Fetch(object + 0x78);
            hits[n++] = {static_cast<int16_t>(id), object};
            if (n == 32) flush();
        }
    }
    flush();
    return head;
}
std::vector<int32_t> Chain(uint32_t lists, int32_t id) {
    std::vector<int32_t> v;
    while (id != -1 && v.size() < 4096) { v.push_back(id); id = RS16(lists + static_cast<uint32_t>(id) * kNode + 0x28); }
    return v;
}
bool g_inside = false;
uint32_t g_sound = 0; // blocks of sound mixed so far
int g_objects = 0; // the test of the object loop: 1 = the native one, 2 = the game's
} // namespace

extern "C" bool Prime3_Reverb(CpuContext* ctx, uint32_t self) {
    const int mode = Mode();
    ++g_sound;
    if (mode == 0 || g_inside) return false;
    const uint32_t bus = ctx->gpr[3], s = ctx->gpr[4];
    if (R32(s + 0x10C) != 0) return false; // asked to skip a block
    if (mode != 2) {
        if (!ReverbSpans(bus, s, nullptr)) return false;
        Reverb(bus, s);
        return true;
    }
    static uint32_t calls = 0, refused = 0, unequal = 0;
    static uint64_t words = 0, sound = 0;
    static double mine = 0, theirs = 0;
    std::vector<Span> spans;
    if (++calls % 2000 == 0) std::fprintf(stderr, "[fast] reverb: %u calls, %u left to the game, %u differ, %llu words compared, %llu not zero; %.1f us, the game's %.1f us\n",
        calls, refused, unequal, static_cast<unsigned long long>(words), static_cast<unsigned long long>(sound), 1000 * mine / calls, 1000 * theirs / calls);
    if (!ReverbSpans(bus, s, &spans)) { ++refused; return false; }
    std::vector<std::vector<uint8_t>> before, after;
    for (const Span& p : spans) { const uint8_t* m = Memory::GetPointer(p.addr); before.emplace_back(m, m + p.bytes); }
    auto t = Clock::now(); Reverb(bus, s); mine += Ms(t);
    for (size_t i = 0; i < spans.size(); ++i) {
        uint8_t* m = Memory::GetPointer(spans[i].addr);
        after.emplace_back(m, m + spans[i].bytes);
        std::memcpy(m, before[i].data(), spans[i].bytes);
    }
    g_inside = true; t = Clock::now(); InvokeIndirectCpu(self, ctx); theirs += Ms(t); g_inside = false;
    bool same = true;
    for (size_t i = 0; i < spans.size(); ++i) {
        const uint8_t* m = Memory::GetPointer(spans[i].addr);
        words += spans[i].bytes / 4;
        for (uint32_t k = 0; k < spans[i].bytes; k += 4) {
            uint32_t a, b; std::memcpy(&a, m + k, 4); std::memcpy(&b, after[i].data() + k, 4);
            sound += a != 0;
            if (a != b && same) {
                same = false;
                if (unequal < 5) std::fprintf(stderr, "[fast] reverb: span %zu word %u: the game %08X, here %08X\n", i, k / 4, __builtin_bswap32(a), __builtin_bswap32(b));
            }
        }
    }
    unequal += !same;
    return true;
}

extern "C" bool Prime3_Intersections(CpuContext* ctx, uint32_t self) {
    const int mode = Mode();
    if (mode == 0 || g_inside) return false;
    Query q;
    q.lists = ctx->gpr[3];
    q.list = static_cast<int>(ctx->gpr[4]);
    if (q.list < 0 || q.list > 2) return false;
    q.a0 = static_cast<int>(R32(P3(0x80581618u) + 4 * q.list)); q.a1 = q.a0 + 3; // the other two axes, the game's own table
    q.b0 = static_cast<int>(R32(P3(0x80581624u) + 4 * q.list)); q.b1 = q.b0 + 3;
    if (q.a0 < 0 || q.a0 > 2 || q.b0 < 0 || q.b0 > 2) return false;
    for (int i = 0; i < 6; ++i) q.box[i] = RF(ctx->gpr[9] + 4 * i);
    const uint32_t f = ctx->gpr[10];
    q.want = R64(f); q.refuse = R64(f + 8); q.filter = static_cast<int>(R32(f + 0x10));
    auto half = [&](int r) { return static_cast<int>(static_cast<int16_t>(ctx->gpr[r])); };
    const int count = static_cast<int>(R32(q.lists + kCount + static_cast<uint32_t>(q.list + 3) * kSide));
    const bool low = half(5) < count - half(8);
    const int from[3] = {half(5), half(7), low ? 0 : half(8)}, to[3] = {half(6), half(8), low ? half(5) : count};
    if (!low && half(8) == 0) return false; // Search tells the two ways apart by the start
    if (mode != 2 || g_objects) { ctx->gpr[3] = static_cast<uint32_t>(Search(q, from, to)); return true; }
    static uint32_t calls = 0, unequal = 0;
    static uint64_t found = 0, seen = 0;
    static double mine = 0, theirs = 0;
    auto t = Clock::now();
    const std::vector<int32_t> here = [&] { const int32_t h = Search(q, from, to); mine += Ms(t); return Chain(q.lists, h); }();
    for (int32_t id : here) W16(q.lists + static_cast<uint32_t>(id) * kNode + 0x28, -1);
    g_inside = true; t = Clock::now(); InvokeIndirectCpu(self, ctx); theirs += Ms(t); g_inside = false;
    const std::vector<int32_t> game = Chain(q.lists, static_cast<int32_t>(ctx->gpr[3]));
    found += game.size();
    for (int i = 0; i < 3; ++i) seen += std::max(0, to[i] - from[i]);
    if (here != game && ++unequal < 5) std::fprintf(stderr, "[fast] lists: %zu objects, the game %zu (list %d, filter %d)\n", here.size(), game.size(), q.list, q.filter);
    if (++calls % 20000 == 0) std::fprintf(stderr, "[fast] lists: %u searches, %u differ, %.1f looked at, %.1f found; %.2f us, the game's %.2f us\n",
        calls, unequal, double(seen) / calls, double(found) / calls, 1000 * mine / calls, 1000 * theirs / calls);
    return true;
}

// ---- The particles (CElementGen::UpdateExistingParticles, 80357C7C; names from PrimeDecomp's Echoes). ----
// The loop over the particles of one system. Everything that varies (speed, turn, size, colour) is a small tree of value objects, each asked
// through its virtual function for every particle. The loop and the usual kinds of value are here; the rare ones are still asked in the game.
namespace {
inline void WF(uint32_t a, float v) { W32(a, std::bit_cast<uint32_t>(v)); }
inline float Whole(int32_t v) { return static_cast<float>(v); }
inline int32_t Cut(float v) { return v >= 2147483648.0f ? INT32_MAX : v > -2147483648.0f ? static_cast<int32_t>(v) : INT32_MIN; }
struct Asked { uint32_t vtable, method; uint64_t n; double ms; };
std::vector<Asked> g_asked; // PRIME_FAST=4: which kinds the game is still asked for
void Ask(CpuContext* ctx, uint32_t object, uint32_t vtable, uint32_t slot, uint32_t r4, uint32_t r5, uint32_t r6) {
    const uint32_t method = R32(vtable + slot);
    ctx->gpr[3] = object; ctx->gpr[4] = r4; ctx->gpr[5] = r5; ctx->gpr[6] = r6; ctx->gpr[12] = method;
#if !defined(__SWITCH__)
    if (Setting() == 4) {
        const auto t = Clock::now();
        InvokeIndirectCpu(method, ctx);
        const double ms = Ms(t);
        for (Asked& a : g_asked) if (a.vtable == vtable && a.method == method) { ++a.n; a.ms += ms; return; }
        g_asked.push_back({vtable, method, 1, ms});
        return;
    }
#endif
    InvokeIndirectCpu(method, ctx);
}
// The kinds of value by the address of their function in the game (0x14 in their table). A value may leave what was there as it is.
inline uint32_t ValueMethod(uint32_t object) { return R32(R32(object) + 0x14); }
inline bool First(uint32_t method) { return method == P3(0x8033F1B4u) || method == P3(0x803B5B18u); } // one for the first frame, another from then on
float Real(CpuContext* ctx, uint32_t object, int32_t frame, float was) {
    const uint32_t r13 = ctx->gpr[13];
    for (;;) {
        switch (ValueMethod(object)) {
        case P3(0x803B3A64u): return RF(object + 4); // a constant
        case P3(0x803B4614u): if (frame != 0) return was; break; // thrown once, in the first frame
        case P3(0x803B5B18u): if (frame == 0) object = R32(object + 4); else { object = R32(object + 8); --frame; } continue;
        case P3(0x803B55F8u): return RF(R32(r13 - S3(0x693C)) + 4 * static_cast<uint32_t>(RS16(R32(r13 - S3(0x6940)) + 2 * R32(object + 4))));
        case P3(0x803B4184u): {
            const float v = Real(ctx, R32(object + 4), frame, 0.0f);
            return v * RF(R32(r13 - S3(0x693C)) + 4 * static_cast<uint32_t>(RS16(R32(r13 - S3(0x6940)) + 2 * R32(object + 8))));
        }
        case P3(0x803B3E2Cu): {
            const float x = Real(ctx, R32(object + 4), frame, 0.0f), y = Real(ctx, R32(object + 8), frame, 0.0f);
            return x + y;
        }
        case P3(0x803B50DCu): { // a table over the particle's life, in hundredths
            if (R32(object + 4) == 0) break; // over the system's time: rare
            const int32_t at = static_cast<int32_t>(R32(r13 - S3(0x2368)));
            const uint32_t t = R32(object + 0x20) + 4 * static_cast<uint32_t>(at);
            if (at == 100) return RF(t);
            const float over = RF(r13 - S3(0x235C));
            return (1.0f - over) * RF(t) + over * RF(t + 4);
        }
        default: break;
        }
        break;
    }
    const uint32_t sp = ctx->gpr[1], own = sp - 0x20;
    W32(own, sp); WF(own + 8, was);
    ctx->gpr[1] = own;
    Ask(ctx, object, R32(object), 0x14, static_cast<uint32_t>(frame), own + 8, 0);
    ctx->gpr[1] = sp;
    return RF(own + 8);
}
inline void RealAt(CpuContext* ctx, uint32_t object, int32_t frame, uint32_t out) { WF(out, Real(ctx, object, frame, RF(out))); }
void ColorAt(CpuContext* ctx, uint32_t object, int32_t frame, uint32_t out) {
    const uint32_t r13 = ctx->gpr[13];
    while (First(ValueMethod(object))) {
        if (frame == 0) object = R32(object + 4); else { object = R32(object + 8); --frame; }
    }
    if (ValueMethod(object) == P3(0x8033E878u) && R32(object + 4) != 0) {
        const int32_t at = static_cast<int32_t>(R32(r13 - S3(0x2368)));
        const uint32_t t = R32(object + 0x20) + 4 * static_cast<uint32_t>(at);
        if (at == 100) { W32(out, R32(t)); return; }
        const uint32_t part = static_cast<uint32_t>(Cut(256.0f * RF(r13 - S3(0x235C)))), from = R32(t), to = R32(t + 4);
        // two channels at a time
        const uint32_t al = from & 0xFF00FFu, bl = to & 0xFF00FFu, ah = (from >> 8) & 0xFF00FFu, bh = (to >> 8) & 0xFF00FFu;
        const uint32_t low = (((bl - al) * part) >> 8) + al, high = (((bh - ah) * part) >> 8) + ah;
        W32(out, (low & 0xFF00FFu) | ((high & 0xFF00FFu) << 8));
        return;
    }
    Ask(ctx, object, R32(object), 0x14, static_cast<uint32_t>(frame), out, 0);
}
struct V3 { float x, y, z; };
inline V3 RV(uint32_t a) { return {RF(a), RF(a + 4), RF(a + 8)}; }
inline void WV(uint32_t a, const V3& v) { WF(a, v.x); WF(a + 4, v.y); WF(a + 8, v.z); }
inline V3 Turn3(uint32_t m, const V3& v) { // 8037B624, three by three
    return {v.z * RF(m + 8) + (v.x * RF(m) + v.y * RF(m + 4)), v.z * RF(m + 0x14) + (v.x * RF(m + 0xC) + v.y * RF(m + 0x10)), v.z * RF(m + 0x20) + (v.x * RF(m + 0x18) + v.y * RF(m + 0x1C))};
}
inline V3 Turn4(uint32_t m, const V3& v) { // 803DDDE4, three by four, in pairs with fused steps
    auto row = [&](uint32_t r) { return std::fmaf(RF(r + 8), v.z, RF(r) * v.x) + (RF(r + 0xC) + RF(r + 4) * v.y); };
    return {row(m), row(m + 0x10), row(m + 0x20)};
}
// One of the things that change a particle's speed and place. True: the particle ends.
bool Move(CpuContext* ctx, uint32_t object, uint32_t args, uint32_t p, int32_t frame) {
    const uint32_t vtable = R32(object + 4), method = R32(vtable + 8);
    if (method != P3(0x803ADB50u) && method != P3(0x803ADBB4u) && method != P3(0x803ADCD4u)) {
        Ask(ctx, object, vtable, 8, args, p, static_cast<uint32_t>(frame));
        return ctx->gpr[3] != 0;
    }
    const uint32_t what = R32(object), sp = ctx->gpr[1];
    if (method == P3(0x803ADB50u)) {
        Ask(ctx, what, R32(what), 0x14, static_cast<uint32_t>(frame), p + 0x1C, p + 4);
    } else {
        const bool both = method == P3(0x803ADCD4u); // in the system's own space: the place, or the speed as well
        const uint32_t own = sp - 0x60, speed = both ? own + 0x44 : p + 0x1C, place = own + 0x38, origin = R32(args + 0x18);
        const V3 o = RV(origin), at = RV(p + 4);
        const uint32_t in = R32(args + (both ? 0xC : 4)), back = R32(args + (both ? 8 : 0));
        W32(own, sp);
        if (both) WV(speed, Turn3(in, RV(p + 0x1C)));
        WV(place, Turn3(in, {at.x - o.x, at.y - o.y, at.z - o.z}));
        ctx->gpr[1] = own;
        Ask(ctx, what, R32(what), 0x14, static_cast<uint32_t>(frame), speed, place);
        ctx->gpr[1] = sp;
        const V3 l = RV(place);
        if (both) WV(p + 0x1C, Turn4(back, RV(speed)));
        const V3 r = both ? Turn4(back, l) : Turn3(back, l), o2 = RV(origin);
        WV(p + 4, {r.x + o2.x, r.y + o2.y, r.z + o2.z});
    }
    if (ctx->gpr[3] == 0) return false;
    W32(p, 0xFFFFFFFFu);
    return true;
}

void ParticleLoop(CpuContext* ctx, uint32_t self, uint32_t sp) {
    const uint32_t r13 = ctx->gpr[13], desc = R32(self + 0x2C);
    const uint32_t speeds = R32(desc + 0x17C), speedList = R32(speeds + 0xC), length = R32(desc + 0x14), width = R32(desc + 0x18), turn = R32(desc + 0x4C), size = R32(desc + 0x40), color = R32(desc + 0x24);
    const uint8_t f315 = MemoryInline::FlatLoad<uint8_t>(self + 0x315), f316 = MemoryInline::FlatLoad<uint8_t>(self + 0x316), f317 = MemoryInline::FlatLoad<uint8_t>(self + 0x317);
    const int32_t now = static_cast<int32_t>(R32(self + 0x88));
    auto kill = [&](uint32_t p, int32_t i) { ctx->gpr[3] = self; ctx->gpr[4] = p; ctx->gpr[5] = static_cast<uint32_t>(i); InvokeIndirectCpu(P3(0x803579C8u), ctx); };
    ctx->gpr[1] = sp;
    for (int32_t i = 0; i < static_cast<int32_t>(R32(self + 0x34));) {
        const uint32_t p = R32(self + 0x3C) + 0x38u * static_cast<uint32_t>(i);
        const int32_t end = static_cast<int32_t>(R32(p));
        if (end < now) { kill(p, i); continue; }
        const float x = RF(p + 4), y = RF(p + 8), z = RF(p + 0xC);
        WF(p + 0x10, x); WF(p + 0x14, y); WF(p + 0x18, z);
        float vx = RF(p + 0x1C), vy = RF(p + 0x20), vz = RF(p + 0x24);
        if (f317 & 0x40) {
            const V3 v = Turn3(self + 0x270, {vx, vy, vz});
            WV(sp + 0xC, v);
            WV(sp + 0x18, v);
            vx = v.x; vy = v.y; vz = v.z;
        }
        WF(p + 4, x + vx); WF(p + 8, y + vy); WF(p + 0xC, z + vz);
        const int32_t born = static_cast<int32_t>(R32(p + 0x28)), frame = now - born, life = end - born;
        W32(r13 - S3(0x2358), p);
        const uint32_t extra = R32(self + 0x60) + 4 * R32(self + 0x304) * R32(self + 0x4C);
        W32(r13 - S3(0x693C), extra ? extra : P3(0x805CF3E0u));
        W32(r13 - S3(0x237C), static_cast<uint32_t>(life));
        const float full = Whole(life);
        WF(r13 - S3(0x2378), full);
        float part = Whole(frame) / (full == 0.0f ? 1.0f : full);
        part = 0.0f - part >= 0.0f ? 0.0f : part;
        part = part - 1.0f >= 0.0f ? 1.0f : part;
        WF(r13 - S3(0x2364), part);
        const float hundred = 100.0f * part;
        const int32_t step = Cut(hundred);
        WF(r13 - S3(0x2360), hundred);
        W32(r13 - S3(0x2368), static_cast<uint32_t>(step));
        WF(r13 - S3(0x235C), hundred - Whole(step));
        if ((f316 & 3) == 3) {
            const uint32_t list = R32(desc + 0x178); // 80357958: the particle's own numbers, 12 bytes each
            for (uint32_t k = 0; static_cast<int32_t>(k) < static_cast<int32_t>(R32(list + 0x18)); ++k) {
                const uint32_t one = R32(list + 0x20) + 12 * k;
                Ask(ctx, one, R32(one + 8), 8, static_cast<uint32_t>(frame), extra, 0);
            }
        }
        bool dead = false;
        for (int32_t k = 0; k < static_cast<int32_t>(R32(speeds + 4)) && !dead; ++k) {
            const uint32_t v = R32(speedList + 4 * static_cast<uint32_t>(k));
            dead = Move(ctx, v, sp + 0x30, p, frame);
        }
        if (dead) { kill(p, i); continue; }
        W32(self + 0x304, R32(self + 0x304) + 1);
        if (f315 & 4) { // lines
            if (length) RealAt(ctx, length, frame, p + 0x2C);
            if (width) {
                RealAt(ctx, width, frame, sp + 8);
                float w = RF(sp + 8);
                w = 0.0f - w >= 0.0f ? 0.0f : w;
                WF(p + 0x30, w - 42.5f >= 0.0f ? 42.5f : w);
            }
        } else {
            if (turn) {
                RealAt(ctx, turn, frame, p + 0x30);
                float a = RF(p + 0x30);
                if (!(std::fabs(a) <= 180.0f)) {
                    a = a - 360.0f * Whole(Cut(0.0027777778450399637f * a));
                    const float over = a - 180.0f, under = -180.0f - a, less = a - 360.0f;
                    a = under >= 0.0f ? 360.0f + a : a;
                    WF(p + 0x30, over >= 0.0f ? less : a);
                }
            }
            if (size) RealAt(ctx, size, frame, p + 0x2C);
        }
        if (color) ColorAt(ctx, color, frame, p + 0x34);
        if (f316 & 0x20) { // the box around all of them (803611C8)
            const float s = RF(p + 0x2C), most = RF(self + 0x37C);
            WF(self + 0x37C, s - most >= 0.0f ? s : most);
            for (uint32_t k = 0; k < 12; k += 4) {
                const float c = RF(p + 4 + k), low = RF(self + 0x364 + k), high = RF(self + 0x370 + k);
                WF(self + 0x364 + k, c - low >= 0.0f ? low : c);
                WF(self + 0x370 + k, c - high >= 0.0f ? c : high);
            }
        }
        ++i;
    }
}
int g_particles = 0; // the test: 1 = this one, 2 = the game's
} // namespace

// At the head of the loop, before its first round. True: the loop is done.
extern "C" bool Prime3_Particles(CpuContext* ctx, uint32_t self, uint32_t sp, uint32_t at) {
    if (at != 0 || g_particles == 2 || g_objects == 2 || Mode() == 0) return false;
    ParticleLoop(ctx, self, sp);
    return true;
}
// PC, PRIME_FAST=2: every 40th call runs both ways from the same state; then the whole memory of the game must be the same (but for the stack below).
extern "C" bool Prime3_ParticlesTest(CpuContext* ctx, uint32_t self) {
#if !defined(__SWITCH__)
    if (Setting() == 4) {
        static uint32_t n = 0;
        if (++n % 20000 == 0) {
            std::sort(g_asked.begin(), g_asked.end(), [](const Asked& a, const Asked& b) { return a.ms > b.ms; });
            double all = 0; for (const Asked& a : g_asked) all += a.ms;
            for (size_t i = 0; i < g_asked.size() && i < 40; ++i) std::fprintf(stderr, "[asked] %u: vtable %08X method %08X %llu times %.1f%%\n", n / 20000, g_asked[i].vtable, g_asked[i].method, static_cast<unsigned long long>(g_asked[i].n), 100 * g_asked[i].ms / all);
        }
        return false;
    }
    if (Setting() != 2 || g_particles || g_objects || std::getenv("PRIME_EFFECTS") || R32(ctx->gpr[3] + 0x34) == 0) return false;
    static uint32_t calls = 0, tests = 0, unequal = 0;
    static uint64_t particles = 0;
    static double mine = 0, theirs = 0;
    if (++calls % 40) return false;
    constexpr size_t kPage = 4096, kOne = Memory::kMem1Size, kTwo = Memory::kMem2CachedEnd - Memory::kMem2CachedBase;
    static std::vector<uint8_t> before(kOne + kTwo), after(kOne + kTwo);
    uint8_t* one = Memory::GetPointer(Memory::kMem1CachedBase); uint8_t* two = Memory::GetPointer(Memory::kMem2CachedBase);
    std::memcpy(before.data(), one, kOne); std::memcpy(before.data() + kOne, two, kTwo);
    const CpuContext start = *ctx;
    particles += R32(ctx->gpr[3] + 0x34);
    g_particles = 1; auto t = Clock::now(); InvokeIndirectCpu(self, ctx); mine += Ms(t);
    std::memcpy(after.data(), one, kOne); std::memcpy(after.data() + kOne, two, kTwo);
    for (size_t o = 0; o < kOne + kTwo; o += kPage) { uint8_t* m = o < kOne ? one + o : two + (o - kOne); if (std::memcmp(m, &before[o], kPage)) std::memcpy(m, &before[o], kPage); }
    *ctx = start;
    g_particles = 2; t = Clock::now(); InvokeIndirectCpu(self, ctx); theirs += Ms(t); g_particles = 0;
    const uint32_t sp = start.gpr[1];
    size_t bad = 0;
    for (size_t o = 0; o < kOne + kTwo; o += 4) {
        const uint8_t* m = o < kOne ? one + o : two + (o - kOne);
        if (std::memcmp(m, &after[o], 4) == 0) continue;
        const uint32_t a = static_cast<uint32_t>(o < kOne ? Memory::kMem1CachedBase + o : Memory::kMem2CachedBase + (o - kOne));
        if (a < sp && a >= sp - 0x4000) continue; // stack no longer in use
        if (bad++ < 4 && unequal < 6) { uint32_t g, h; std::memcpy(&g, m, 4); std::memcpy(&h, &after[o], 4); std::fprintf(stderr, "[fast] particles: %08X the game %08X, here %08X (system %08X, its particles at %08X)\n", a, __builtin_bswap32(g), __builtin_bswap32(h), start.gpr[3], R32(start.gpr[3] + 0x3C)); }
    }
    unequal += bad != 0;
    if (++tests % 100 == 0) std::fprintf(stderr, "[fast] particles: %u tests, %llu particles, %u differ; %.2f us each, the game's %.2f us\n", tests, static_cast<unsigned long long>(particles), unequal, 1000 * mine / particles, 1000 * theirs / particles);
    return true;
#else
    (void)ctx; (void)self;
    return false;
#endif
}

// ---- The object loop: everything in the room, every step. ----
// 8026F1CC goes through the list of objects, 8026F050 updates one and those attached to it, 8026EDC8 finds out which touch and tells both,
// 802697A4 looks for the objects near a box. What the objects do themselves stays the game's.
namespace {
// The stack goes as deep as in the game's version: some objects copy fields nobody has filled in, and then get the same leftovers.
struct Frame {
    CpuContext* ctx; uint32_t sp;
    Frame(CpuContext* c, uint32_t size) : ctx(c), sp(c->gpr[1]) { W32(sp - size, sp); c->gpr[1] = sp - size; }
    ~Frame() { ctx->gpr[1] = sp; }
};
inline bool ObjectsOn() { return g_objects == 1 || (g_objects == 0 && Mode() != 0); }
inline uint32_t Virtual(CpuContext* ctx, uint32_t object, uint32_t slot, uint32_t r3, uint32_t r4, uint32_t r5) {
    const uint32_t method = R32(R32(object) + slot);
    ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5; ctx->gpr[12] = method;
    InvokeIndirectCpu(method, ctx);
    return ctx->gpr[3];
}
// 8010CADC / 8010CB98: the object of an id, 0 if it is gone. A deleted one (the top two bits of its flags) counts as gone.
inline uint32_t ById(CpuContext* ctx, uint32_t manager, uint32_t id) {
    if (id == R32(ctx->gpr[13] - S3(0x49D4))) return 0;
    const uint32_t o = R32(R32(manager + 0x1010) + ((id & 0xFFFF) << 3) + 4);
    if (o == 0 || R32(o + 8) != id) return 0;
    return R32(o + 0x38) >> 30 ? 0 : o;
}
// The box an object can be touched in; most have none, and the two usual functions that say so are answered here.
inline bool Bounds(CpuContext* ctx, uint32_t o, uint32_t out) {
    const uint32_t method = R32(R32(o) + 0x4C);
    if (method == P3(0x8000A314u) || (method == P3(0x801DC244u) && (!(R32(o + 0x38) & 0x20000000u) || !(R32(o + 0x78) & 0x08000000u)))) return false;
    Virtual(ctx, o, 0x4C, out, o, ctx->gpr[5]);
    return R32(out + 0x18) >> 24 != 0;
}
inline void Messages(CpuContext* ctx, uint32_t manager) { // 8027A490, mostly nothing waiting
    const uint32_t q = R32(manager + 0x2130);
    if (R32(q + 0x1800) == R32(q + 0x1804)) return;
    ctx->gpr[3] = manager;
    InvokeIndirectCpu(P3(0x8027A490u), ctx);
}
// Whether an object gets its update (+0x20). Nearly all kinds share 8007507C: not while the game is paused, not in a room long out of sight.
bool WantsUpdate(CpuContext* ctx, uint32_t self, uint32_t o) {
    const uint32_t manager = R32(self + 0x28), list = R32(manager + 0x1018), r13 = ctx->gpr[13];
    if (R32(R32(o) + 0x20) != P3(0x8007507Cu) || R32(R32(list) + 8) != P3(0x8010C878u)) return Virtual(ctx, o, 0x20, o, self, ctx->gpr[5]) != 0;
    const uint32_t f = R32(o + 0x38), room = R32(o + 4);
    if (!(f & 0x40u) && R32(R32(r13 - S3(0x2568)) + 0x134) >> 29 & 1) return false;
    if (!(f & 0x80u) && room != R32(r13 - S3(0x55C0))) {
        const uint32_t area = R32(R32(R32(manager + 0x2134) + 0x38) + 8 * room + 4);
        if (R32(area + 0x98) == 0x11 && RF(R32(area + 0xB4) + 0xC1E8) > 5.0f) return false;
    }
    return f >> 30 != 2;
}
template <class F> void Update(CpuContext* ctx, uint32_t self, uint32_t o, uint32_t only, const F& dt) {
    if (R32(self + 0x29C) == R32(o + 0x28)) return; // had its turn in this step
    const Frame frame(ctx, 0x40);
    if (only == 0) {
        W32(o + 0x38, R32(o + 0x38) & ~0x20u);
        const uint32_t id = R32(o + 8);
        for (uint32_t at = R32(o + 0x18); at != R32(o + 0x18) + 4 * R32(o + 0x10);) {
            const uint32_t child = R32(at), c = ById(ctx, R32(self + 0x28), child);
            if (c != 0) {
                if (R32(c + 0x38) & 0x20400000u) {
                    Update(ctx, self, c, only, dt);
                    if (ById(ctx, R32(self + 0x28), id) == 0) return;
                }
            } else { // 80074FC8: gone, the last one takes its place
                const uint32_t n = R32(o + 0x10), ids = R32(o + 0x18);
                uint32_t p = ids;
                while (p != ids + 4 * n && R32(p) != child) p += 4;
                if (p != ids + 4 * n) { W32(p, R32(ids + 4 * (n - 1))); W32(o + 0x10, n - 1); W32(o + 0x38, R32(o + 0x38) | 0x20u); }
            }
            if (R32(o + 0x38) & 0x20u) { at = R32(o + 0x18); W32(o + 0x38, R32(o + 0x38) & ~0x20u); } // changed: from the start
            else at += 4;
        }
    }
    if (WantsUpdate(ctx, self, o)) { ctx->fpr[1] = dt; Virtual(ctx, o, 0x14, o, self, ctx->gpr[5]); }
    Messages(ctx, R32(self + 0x28));
    W32(o + 0x28, R32(self + 0x29C));
}
// 80268BE0 / 80268C54: the first place in a sorted list that is not below v / that is above v
int Place(uint32_t lists, int list, float v, bool above) {
    const uint32_t ids = lists + kIds + static_cast<uint32_t>(list) * kSide, side = lists + 4 + 4 * static_cast<uint32_t>(list);
    int lo = 0;
    for (int n = static_cast<int>(R32(lists + kCount + static_cast<uint32_t>(list) * kSide)); n > 0;) {
        const int half = n / 2, mid = lo + half;
        const float f = RF(side + static_cast<uint32_t>(RS16(ids + 2 * static_cast<uint32_t>(mid))) * kNode);
        if (above ? !(v < f) : f < v) { lo = mid + 1; n -= half + 1; } else n = half;
    }
    return static_cast<int16_t>(lo);
}
uint32_t Near(CpuContext* ctx, uint32_t lists, uint32_t object, uint32_t box, uint32_t filter) { // 802697A4
    bool measure = true;
    if (object != 0 && !(R32(object + 0xCC) >> 26 & 1)) {
        const uint32_t id = R32(object + 8) & 0xFFFF, first = R32(lists + 0x1C020);
        measure = id >= first && id < first + 0x10;
    }
    int at[3][4];
    auto places = [&](int a) {
        const float low = RF(box + 4 * static_cast<uint32_t>(a)), high = RF(box + 4 * static_cast<uint32_t>(a + 3));
        at[a][0] = Place(lists, a, low, false); at[a][1] = Place(lists, a, high, true);
        at[a][2] = Place(lists, a + 3, low, false); at[a][3] = Place(lists, a + 3, high, true);
    };
    int axis;
    if (measure) { // the axis with the least to look at; the object remembers it
        int cost[3];
        for (int a = 0; a < 3; ++a) {
            places(a);
            const int rest = static_cast<int16_t>(R32(lists + kCount + static_cast<uint32_t>(a + 3) * kSide) - static_cast<uint32_t>(at[a][3]));
            cost[a] = 3 * std::min(rest, at[a][0]) + 4 * ((at[a][1] - at[a][0]) + (at[a][3] - at[a][2]));
        }
        axis = cost[0] < cost[1] && cost[0] < cost[2] ? 0 : cost[1] >= cost[2] ? 2 : 1;
        if (object != 0) {
            uint32_t f = (R32(object + 0xCC) & ~0x03000000u) | static_cast<uint32_t>(axis) << 24;
            if (!(f >> 23 & 1)) f &= ~0x04000000u;
            W32(object + 0xCC, f);
        }
    } else {
        axis = static_cast<int>(R32(object + 0xCC) >> 24 & 3);
        if (axis < 3) places(axis);
        else { axis = 2; for (int& v : at[2]) v = 0; }
    }
    ctx->gpr[3] = lists; ctx->gpr[4] = static_cast<uint32_t>(axis);
    for (int i = 0; i < 4; ++i) ctx->gpr[5 + i] = static_cast<uint32_t>(at[axis][i]);
    ctx->gpr[9] = box; ctx->gpr[10] = filter;
    if (!Prime3_Intersections(ctx, P3(0x8026944Cu))) InvokeIndirectCpu(P3(0x8026944Cu), ctx);
    return ctx->gpr[3];
}
bool Overlap(uint32_t a, uint32_t b) { // 803147A4
    for (uint32_t i = 0; i < 12; i += 4) if (RF(b + i) > RF(a + 12 + i) || RF(a + i) > RF(b + 12 + i)) return false;
    return true;
}
void Touch(CpuContext* ctx, uint32_t self, uint32_t a, uint32_t b) { // 8026ED8C
    if (R32(a + 0x38) & 0x01000000u || R32(b + 0x38) & 0x00800000u) return;
    Virtual(ctx, a, 0x50, a, b, self);
}
bool WalkObjects(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3], manager = R32(self + 0x28), special = R32(manager + 0x2184);
    if (special != 0 && RF(special + kSpecialMode) > 0.0f) return false; // a mode of its own: the game does it
    if (R32(self + 0x2B4) == 1) return true;
    const auto dt = ctx->fpr[1];
    // The game copies the whole list (16 KB) first, as it may change on the way; only the entries in use are taken here.
    const uint32_t list = R32(manager + 0x1018);
    uint32_t objects[2048];
    int n = 0;
    for (int32_t id = RS16(list + 0x4008); id != -1; ) {
        if (id < 0 || id >= 2048 || n == 2048) return false;
        const uint32_t e = list + 8 * static_cast<uint32_t>(id);
        const uint32_t o = R32(e + 4);
        if (o != 0) objects[n++] = o;
        id = RS16(e + 8);
    }
    const Frame frame(ctx, 0x4040);
    const bool everything = R32(R32(list) + 8) == P3(0x8010C878u); // this filter only refuses what is refused below anyway
    Messages(ctx, manager);
    for (int i = 0; i < n; ++i) {
        if (i + 6 < n) { Fetch(objects[i + 6]); Fetch(objects[i + 6] + 0x20); }
        const uint32_t o = objects[i];
        if (R32(o + 0x38) >> 30) continue;
        if (everything || Virtual(ctx, list, 8, list, o, ctx->gpr[5]) != 0) Update(ctx, self, o, 0, dt);
    }
    return true;
}
bool TouchObjects(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3], r13 = ctx->gpr[13], own = ctx->gpr[1] - 0x2190, one = own + 0x28, other = own + 0xC;
    if (static_cast<int8_t>(R32(r13 - S3(0x2CD4)) >> 24) == 0) return false; // the game sets up its filter first
    const uint32_t list = R32(R32(self + 0x28) + 0x1028);
    uint32_t seen[64] = {};
    static uint32_t ids[2048];
    const Frame frame(ctx, 0x2190);
    for (int32_t at = RS16(list + 0x4008); at != -1;) {
        const uint32_t e = list + 8 * static_cast<uint32_t>(at), o = R32(e + 4);
        const int32_t next = RS16(e + 8);
        if (next >= 0) { const uint32_t f = R32(list + 8 * static_cast<uint32_t>(next) + 4); if (f) { Fetch(f); Fetch(f + 0x38); } }
        [&] {
            if (o == 0 || R32(o + 0x38) >> 30) return;
            const uint32_t id = R32(o + 8);
            seen[id >> 5 & 63] |= 1u << (id & 31);
            if (!Bounds(ctx, o, one)) return; // nothing to touch
            if (R32(R32(r13 - S3(0x2568)) + 0x134) >> 29 & 1 && !(R32(o + 0x38) & 0x40u) && R32(o + 8) != R32(R32(R32(self + 0x28) + 0x2184) + 8)) return;
            const uint32_t filter = R32(o + 0x78) & 4 ? P3(0x805C8BA0u) : P3(0x805C9F48u), lists = R32(self + 0x2C) + 8;
            int n = 0;
            for (int32_t k = static_cast<int16_t>(Near(ctx, lists, o, one, filter)); k != -1;) {
                const uint32_t node = lists + static_cast<uint32_t>(k) * kNode;
                if (n < 2048) ids[n++] = R32(R32(node) + 8);
                k = RS16(node + 0x28);
                W16(node + 0x28, -1);
            }
            for (int i = 0; i < n; ++i) {
                const uint32_t b = ids[i];
                if (seen[b >> 5 & 63] & 1u << (b & 31)) continue;
                const uint32_t p = ById(ctx, R32(self + 0x28), b);
                if (p == 0 || !(R32(p + 0x38) & 0x20000000u)) continue;
                if (!Bounds(ctx, p, other) || !Overlap(one, other)) continue;
                Touch(ctx, self, o, p);
                Touch(ctx, self, p, o);
            }
        }();
        at = RS16(e + 8);
    }
    return true;
}
std::string Owner(uint32_t manager, uint32_t a) { // for the messages of the test: the object an address lies in
    if (Room(manager) == 0) return "";
    const uint32_t list = R32(manager + 0x1018);
    if (Room(list) < 0x4010) return "";
    uint32_t best = 0;
    for (uint32_t i = 0; i < 2048; ++i) { const uint32_t o = R32(list + 8 * i + 4); if (o && o <= a && o > best && a - o < 0x4000) best = o; }
    if (!best) return "";
    char t[160]; std::snprintf(t, sizeof t, " (object %08X +%X, vtable %08X think %08X)", best, a - best, R32(best), R32(R32(best) + 0x14));
    return t;
}
// PC, PRIME_FAST=2: some calls run both ways from the same state, then the whole memory of the game is compared. PRIME_FAST=5: the game's
// own version both times, to see what differs by itself (clocks and the like).
#if !defined(__SWITCH__)
// PRIME_EFFECTS=n: every n-th effect is compared after the same random changes for both, so that rare settings come up too; the real memory is put back.
struct Loan { uint32_t object, vtable; };
std::vector<Loan> g_loans[5]; // numbers, whole numbers, sources, colours, places
void Collect(uint32_t e) {
    static const struct { uint32_t slot; int kind; } slots[] = {{8,0},{0x14,0},{0x18,0},{0x40,0},{0x44,0},{0x48,0},{0x4C,0},{0x74,0},{0x28,1},{0x2C,2},{0x24,3},{0x78,4}};
    const uint32_t desc = R32(e + 0x2C);
    for (const auto& x : slots) if (const uint32_t v = R32(desc + x.slot)) {
        auto& l = g_loans[x.kind];
        bool known = false;
        for (Loan& a : l) if (a.object == v) { a.vtable = R32(v); known = true; }
        if (!known && l.size() < 200) l.push_back({v, R32(v)});
    }
}
void Scramble(CpuContext* ctx, uint32_t e, uint32_t seed) {
    auto dice = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 12) % n; };
    const uint32_t desc = R32(e + 0x2C);
    auto put8 = [](uint32_t a, uint32_t v) { MemoryInline::FlatStore<uint8_t>(a, static_cast<uint8_t>(v)); };
    auto get8 = [](uint32_t a) { return static_cast<uint32_t>(MemoryInline::FlatLoad<uint8_t>(a)); };
    auto lend = [&](uint32_t slot, int kind, bool none) {
        if (dice(2)) return;
        if (none && dice(4) == 0) { W32(desc + slot, 0); return; }
        const auto& l = g_loans[kind];
        if (l.empty()) return;
        const Loan& a = l[dice(static_cast<uint32_t>(l.size()))];
        if (R32(a.object) != a.vtable) return;
        const uint32_t method = R32(a.vtable + 0x14);
        if (slot == 0x18 && (method == P3(0x803B4614u) || method == P3(0x803B5B18u))) return; // only filled in at birth: the game then takes leftovers of its stack as the width
        W32(desc + slot, a.object);
    };
    for (uint32_t s : {0x14u, 0x18u, 0x40u, 0x44u, 0x48u, 0x4Cu, 0x74u}) lend(s, 0, true);
    if (dice(6) == 0) lend(8, 0, true);
    lend(0x28, 1, false); /* without one the game takes leftovers */ lend(0x2C, 2, true); lend(0x24, 3, true); lend(0x78, 4, true);
    if (dice(2)) put8(e + 0x315, get8(e + 0x315) ^ 4);
    if (dice(2)) put8(e + 0x317, get8(e + 0x317) ^ 0x40);
    if (dice(2)) put8(e + 0x316, get8(e + 0x316) | (dice(2) ? 0x20 : 0x10));
    if (dice(2) && R32(desc + 0x17C)) put8(desc + 0x36, get8(desc + 0x36) | 1);
    if (dice(3)) { WF(e + 0xA0, 1.0f + static_cast<float>(dice(5))); put8(e + 0x314, get8(e + 0x314) | 0x40); if (static_cast<int32_t>(R32(e + 0x310)) <= static_cast<int32_t>(R32(e + 0x88))) W32(e + 0x310, R32(e + 0x88) + 1 + dice(3)); }
    else if (dice(2)) { W32(e + 0x310, R32(e + 0x88) - dice(2)); if (dice(2)) W32(e + 0x34, 0); }
    if (dice(3) == 0) W32(e + 0x38, R32(e + 0x34)); // its list is full
    if (dice(3) == 0 && static_cast<int32_t>(R32(e + 0x4C) * R32(e + 0x34)) <= static_cast<int32_t>(R32(e + 0x58))) { W32(e + 0x58, R32(e + 0x4C) * R32(e + 0x34)); W32(e + 0x5C, R32(e + 0x58)); }
    const uint32_t life = R32(desc + 0x28);
    if (dice(8) == 0 && life && R32(R32(life) + 0x14) == P3(0x8033DC5Cu)) W32(life + 4, 0xFFFFFFFFu - R32(e + 0x88)); // dies as it is born
    for (uint32_t c = R32(e + 0x32C), end = c + 4 * R32(e + 0x324); c != end; c += 4) {
        const uint32_t child = R32(c);
        if (R32(R32(child) + 0xC) != P3(0x80357020u)) continue;
        const uint32_t what = dice(4);
        if (what == 0) { W32(child + 0x34, 0); W32(child + 0x310, 0); }
        if (what == 1) { put8(child + 0x316, get8(child + 0x316) | 0x20); put8(e + 0x316, get8(e + 0x316) | 0x20); WF(child + 0xA0, 3.0f); W32(child + 0x310, R32(child + 0x88) + 2); put8(child + 0x314, get8(child + 0x314) | 0x40); }
    }
    if (dice(5) == 0) { W32(e + 0x30, 1); W32(e + 0x48, Memory::kMem2CachedBase + 0x2000000u); }
    if (R32(desc + 4) == 0 && dice(10) == 0 && !g_loans[1].empty()) { const Loan& a = g_loans[1][dice(static_cast<uint32_t>(g_loans[1].size()))]; if (R32(a.object) == a.vtable && R32(R32(a.object) + 0x14) == P3(0x8033DC5Cu)) W32(desc + 4, a.object); }
    if (dice(4) == 0) put8(e + 0x315, get8(e + 0x315) & ~1u);
    static const double lengths[] = {1.0 / 60, 1.0 / 60, 1.0 / 60, 1.0 / 30, 0.05, 0.01, 0.0, 0.0166};
    ctx->fpr[1].d = lengths[dice(8)];
}
#endif
#if !defined(__SWITCH__)
// PRIME_FAST=7: the game's version both times, but with other rubbish in the unused stack and in the field +0x118 of the objects 80596C58, which they
// copy from there: does anything else come out differently? (No: the field means nothing.)
uint32_t g_rubbished = 0;
void Rubbish(uint32_t sp, uint32_t value) {
    for (uint32_t a = sp - 0x6000; a < sp; a += 4) W32(a, value);
    g_rubbished = 0;
    for (uint32_t a = Memory::kMem1CachedBase; a < Memory::kMem1CachedBase + Memory::kMem1Size - 0x120; a += 4) if (R32(a) == P3(0x80596C58u) && a >= 0x80680000u && (a < sp - 0x10000 || a > sp)) { W32(a + 0x118, value); ++g_rubbished; }
}
void ScrambleVoices(CpuContext* ctx, uint32_t seed) { // PRIME_VOICES=n: other changes, formats and loads
    auto dice = [&](uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 12) % n; };
    const uint32_t r13 = ctx->gpr[13], blocks = R32(r13 - S3(0x1F18));
    for (uint32_t rank = 0; rank < 32; ++rank) for (uint32_t v = R32(P3(0x805DBA18u) + 4 * rank); v != 0; v = R32(v)) {
        uint32_t f = 0;
        for (int i = 0; i < 31; ++i) f |= (dice(4) == 0 ? 1u : 0u) << i;
        W32(v + 0x1C, dice(8) == 0 ? 0u : dice(16) == 0 ? f | P3(0x80000000u) : f);
        W32(v + 0x20, dice(4) == 0);
        const uint32_t block = blocks + 0x140 * R32(v + 0x18);
        for (uint32_t a = 0; a < 0x140; a += 4) if (dice(2)) { W32(v + 0x28 + a, dice(65536) << 16 | dice(65536)); W32(block + a, dice(65536) << 16 | dice(65536)); }
        W16(v + 0x38, static_cast<int32_t>(dice(3))); W16(block + 0x10, static_cast<int32_t>(dice(2)));
        W16(v + 0x30, static_cast<int32_t>(dice(3))); W16(v + 0x6C, static_cast<int32_t>(dice(2)));
        W16(v + 0xFE, static_cast<int32_t>(dice(2))); W16(v + 0x13C, static_cast<int32_t>(dice(4)));
        W16(v + 0xCE, static_cast<int32_t>(dice(4))); if (dice(2)) W16(v + 0xEA, 0); if (dice(2)) W16(v + 0xE2, 0);
    }
    if (dice(2)) W32(r13 - S3(0x1F00), 0x8000 + dice(0x40000));
}
#endif
#if !defined(__SWITCH__)
std::vector<uint32_t> g_gx; // the display lists and textures handed over during a test
#endif
#if !defined(__SWITCH__)
uint32_t g_branches[64]; // PC test: which kinds of material the random ones were
size_t g_callsSeen;
// PRIME_MIX=n: made-up materials instead of the game's, with the same textures; the memory is put back afterwards
void MixMaterial(CpuContext* ctx, const std::string& name, uint32_t seed) {
    uint32_t s = seed * 2654435761u + 12345u;
    auto dice = [&](uint32_t n) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return static_cast<uint32_t>((static_cast<uint64_t>(s) * n) >> 32); };
    auto byte = [&] { const uint32_t d = dice(4); return d == 0 ? 0u : d == 1 ? 255u : dice(256); };
    auto w8 = [](uint32_t a, uint32_t v) { MemoryInline::FlatStore<uint8_t>(a, static_cast<uint8_t>(v)); };
    auto r16 = [](uint32_t a) { return static_cast<uint32_t>(MemoryInline::FlatLoad<uint16_t>(a)); };
    const bool solid = name == "m:solid";
    const uint32_t material = ctx->gpr[3], index = ctx->gpr[5], how = ctx->gpr[solid ? 6 : 7], textures = ctx->gpr[solid ? 7 : 8], line = R32(material + 0x10) + 0x3C * index;
    const uint32_t row = R32(textures + 0xC) + 0x1E * index, n = r16(row + 4) >> 1, words = dice(P3(0x80000000u)) * 2 + dice(2);
    W32(line + 0x10, dice(3) ? words : words & ~(0x400u << 15)); // the bright parts need that bit off
    for (uint32_t i = 0x2F; i <= 0x31; ++i) w8(line + i, byte());
    W32(line + 0x34, words * 7); if (dice(2)) W32(line + 0x38, words * 13);
    uint32_t valid = 0xFFFF; for (uint32_t i = 0; i < 11; ++i) valid = std::min(valid, r16(line + 0x16 + 2 * i)); // the lowest one belongs to a texture
    if (valid == 0xFFFF) valid = 0;
    const uint32_t scratch = (ctx->gpr[1] - 0x8000) & ~31u, record = R32(material + 8) + 15 * valid, bits = dice(0x2000000) << 7;
    for (uint32_t i = 0; i < 11; ++i) { W16(line + 0x16 + 2 * i, static_cast<int32_t>(valid)); W16(row + 6 + 2 * i, static_cast<int32_t>(n ? dice(n) : 0)); }
    w8(record + 8, bits >> 24); w8(record + 9, (bits >> 16) & 0x80); w8(record + 10, 0);
    if (dice(3) == 0) { // moving
        w8(record + 10, 0x80); W32(record + 11, scratch);
        W16(scratch, static_cast<int32_t>(dice(5))); W16(scratch + 2, static_cast<int32_t>(dice(5))); W32(scratch + 4, dice(9));
        for (uint32_t i = 8; i < 0x60; i += 4) W32(scratch + i, std::bit_cast<uint32_t>(static_cast<float>(dice(1000)) / 500.0f));
        ++g_branches[12];
    }
    const uint32_t kind = dice(11);
    w8(how + 4, kind); W16(how + 6, static_cast<int32_t>(dice(0x10000) & (dice(2) ? 0x620B : 0x7A0B)));
    for (uint32_t i = 0x10; i < 0x14; ++i) w8(how + i, byte());
    if (dice(4) == 0) W32(how + 0x10, dice(2) ? 0 : ~0u);
    if (!solid) ctx->gpr[6] = byte();
    W32(P3(0x805CE918u) + 0x598, R32(P3(0x805CE918u) + 0x598) ^ dice(0x1000));
    W32(P3(0x8066B958u), dice(4)); // the pass
    ++g_branches[kind]; for (uint32_t i = 0; i < 12; ++i) if (words >> (3 + i) & 1) ++g_branches[16 + i];
}
bool g_fault = false; // PRIME_FAULT=1: a mistake on purpose, to see that the test finds it
#endif
bool BothWays(const char* name, CpuContext* ctx, uint32_t self, uint32_t every, uint32_t& calls) {
#if !defined(__SWITCH__)
    if ((Setting() != 2 && Setting() != 5 && Setting() != 7) || g_objects || g_particles) return false;
    // PRIME_FROM=seconds: not before that; a save while an object step runs twice asks for its file twice, which crashes the test
    static const int from = [] { const char* v = std::getenv("PRIME_FROM"); return v ? std::atoi(v) : 0; }(); static const Clock::time_point begun = Clock::now();
    if (from != 0 && Ms(begun) < from * 1000.0) return false;
    // PRIME_ONLY=name: that kind alone, every single time
    static const char* const alone = std::getenv("PRIME_ONLY");
    if (alone ? std::string(name) != alone : ++calls % every != 0) return false;
    static const bool effectsOnly0 = std::getenv("PRIME_EFFECTS") != nullptr;
    if (effectsOnly0 && std::string(name) == "effects" && R32(ctx->gpr[3] + 0x324) == 0 && calls % (4 * every)) return false; // those that carry others come first
    static const char* const only = std::getenv("PRIME_EFFECTS") ? "effects" : std::getenv("PRIME_VOICES") ? "voices" : nullptr;
    const bool effectsOnly = only != nullptr, voices = std::string(name) == "voices";
    if (only && std::string(name) != only) return false;
    struct Tally { uint32_t tests = 0, unequal = 0, mixed = 0; double mine = 0, theirs = 0; };
    static std::vector<std::pair<std::string, Tally>> all;
    size_t k = 0; while (k < all.size() && all[k].first != name) ++k;
    if (k == all.size()) all.push_back({name, {}});
    constexpr size_t kPage = 4096, kOne = Memory::kMem1Size, kTwo = Memory::kMem2CachedEnd - Memory::kMem2CachedBase;
    static std::vector<uint8_t> before(kOne + kTwo), after(kOne + kTwo);
    uint8_t* one = Memory::GetPointer(Memory::kMem1CachedBase); uint8_t* two = Memory::GetPointer(Memory::kMem2CachedBase);
    std::memcpy(before.data(), one, kOne); std::memcpy(before.data() + kOne, two, kTwo);
    static uint32_t seed = effectsOnly ? 1000003u * static_cast<uint32_t>(std::atoi(std::getenv(voices ? "PRIME_VOICES" : "PRIME_EFFECTS"))) : 0;
    const uint32_t effect = ctx->gpr[3];
    if (effectsOnly) { ++seed; if (!voices) Collect(effect); }
    // the separately loaded modules lie beyond the console's memory, with data of their own (one step unloads the Home Menu's)
    static std::vector<uint8_t> modules0(kModulesEnd - kModules), modules1(kModulesEnd - kModules);
    uint8_t* modules = Memory::GetPointer(kModules, kModulesEnd - kModules);
    std::memcpy(modules0.data(), modules, modules0.size());
    const CpuContext real = *ctx;
    if (effectsOnly) voices ? ScrambleVoices(ctx, seed) : Scramble(ctx, effect, seed);
    static const uint32_t mixes = [] { const char* v = std::getenv("PRIME_MIX"); return v ? static_cast<uint32_t>(std::atoi(v)) * 1000003u : 0u; }();
    static uint32_t mixed = mixes;
    static const bool fault = std::getenv("PRIME_FAULT") != nullptr;
    g_fault = fault;
    const bool mix = mixes != 0 && std::string(name).rfind("m:", 0) == 0;
    if (mix) MixMaterial(ctx, name, ++mixed);
    g_gxDrop = mix;
    const CpuContext start = *ctx;
    const uint32_t sound0 = g_sound;
    static bool swap = false;
    swap = !swap && Setting() == 2; // the first to run finds a cold cache: take turns
    const bool gameFirst = Setting() == 5 || Setting() == 7 || swap;
    if (Setting() == 7) Rubbish(ctx->gpr[1], 0xFFFFFFFFu);
    g_testClock = PPC_ReadTimeBase();
    static const bool tell = std::getenv("PRIME_TELL") != nullptr;
    if (tell) std::fprintf(stderr, "pass 1 %s\n", name);
    const bool drawing = std::string(name) == "surface" || std::string(name) == "room" || name[1] == ':';
    if (drawing) { g_gx.clear(); static const std::thread::id game = std::this_thread::get_id(); g_gxTrace = [](uint32_t k, uint32_t a, uint32_t b) { if (std::this_thread::get_id() == game) g_gx.insert(g_gx.end(), {k, a, b}); }; }
    g_objects = gameFirst ? 2 : 1; auto t = Clock::now(); InvokeIndirectCpu(self, ctx); double mine = Ms(t);
    const uint32_t r3 = ctx->gpr[3], sound1 = g_sound;
    const std::vector<uint32_t> gx1 = std::exchange(g_gx, {});
    std::memcpy(modules1.data(), modules, modules1.size()); std::memcpy(modules, modules0.data(), modules0.size());
    std::memcpy(after.data(), one, kOne); std::memcpy(after.data() + kOne, two, kTwo);
    for (size_t o = 0; o < kOne + kTwo; o += kPage) { uint8_t* m = o < kOne ? one + o : two + (o - kOne); if (std::memcmp(m, &before[o], kPage)) std::memcpy(m, &before[o], kPage); }
    *ctx = start;
    if (effectsOnly) { *ctx = real; voices ? ScrambleVoices(ctx, seed) : Scramble(ctx, effect, seed); }
    if (mix) { *ctx = real; const auto b = std::to_array(g_branches); MixMaterial(ctx, name, mixed); std::copy(b.begin(), b.end(), g_branches); }
    if (Setting() == 7) Rubbish(ctx->gpr[1], 0x3F800000u);
    if (tell) std::fprintf(stderr, "pass 2 %s\n", name);
    g_objects = swap ? 1 : 2; t = Clock::now(); InvokeIndirectCpu(self, ctx); double theirs = Ms(t);
    if (swap) std::swap(mine, theirs);
    g_objects = 0; g_testClock = 0; g_gxTrace = nullptr; g_gxDrop = false;
    if (tell) std::fprintf(stderr, "pass done %s\n", name);
    Tally& y = all[k].second;
    if (g_sound != sound0) { ++y.mixed; std::fprintf(stderr, "[fast] %s: the sound was mixed during this test (%u and %u blocks), not counted\n", name, sound1 - sound0, g_sound - sound1); if (!effectsOnly) return true; }
    y.mine += mine; y.theirs += theirs;
    const uint32_t sp = start.gpr[1];
    size_t bad = 0;
    if (drawing && gx1 != g_gx) { ++bad; if (y.unequal < 8) std::fprintf(stderr, "[fast] %s: %zu graphics calls against %zu\n", name, gx1.size() / 3, g_gx.size() / 3); }
    for (size_t o = 0; o < modules1.size(); o += 4) if (std::memcmp(modules + o, &modules1[o], 4)) { if (bad++ < 4 && y.unequal < 8) std::fprintf(stderr, "[fast] %s: module data at %08X differs\n", name, static_cast<unsigned>(kModules + o)); }
    const std::string kind0 = name;
    for (size_t p = 0; p < kOne + kTwo; p += kPage) {
        const uint8_t* page = p < kOne ? one + p : two + (p - kOne);
        if (std::memcmp(page, &after[p], kPage) == 0) continue;
        for (size_t o = p; o < p + kPage; o += 4) {
            const uint8_t* m = page + (o - p);
            if (std::memcmp(m, &after[o], 4) == 0) continue;
            const uint32_t a = static_cast<uint32_t>(o < kOne ? Memory::kMem1CachedBase + o : Memory::kMem2CachedBase + (o - kOne));
            if (a < sp && a >= sp - 0x10000) continue; // stack no longer in use
            if (Setting() == 7 && R32(a - 0x118) == P3(0x80596C58u)) { static uint32_t n = 0; if (++n % 200 == 1) std::fprintf(stderr, "[fast] rubbish: %u objects of that kind, the field differed %u times\n", g_rubbished, n); continue; }
            if (kind0 == "objects" && R32(a - 0x118) == P3(0x80596C58u)) { static uint32_t seen = 0; if (++seen % 50 == 1) std::fprintf(stderr, "[fast] objects: field +118 nobody fills in, %08X here, differed %u times\n", a, seen); continue; }
            if (a == sp + 4) continue; // the return address, which only the game's version saves
            if (bad++ < 6 && y.unequal < 8) { uint32_t g, h; std::memcpy(&g, m, 4); std::memcpy(&h, &after[o], 4); if (swap) std::swap(g, h); std::fprintf(stderr, "[fast] %s: %08X the game %08X, here %08X%s\n", name, a, __builtin_bswap32(g), __builtin_bswap32(h), std::string(name) == "effects" || voices ? "" : Owner(R32(start.gpr[3] + 0x28), a).c_str()); }
        }
    }
    if (std::string(name) == "near" && static_cast<int16_t>(r3) != static_cast<int16_t>(ctx->gpr[3])) { ++bad; std::fprintf(stderr, "[fast] near: result %X, the game %X\n", r3, ctx->gpr[3]); }
    if (effectsOnly) {
        std::memcpy(modules, modules0.data(), modules0.size());
        if (bad && y.unequal < 8) std::fprintf(stderr, "[fast] effects: that was seed %u, effect %08X\n", seed, effect);
        for (size_t o = 0; o < kOne + kTwo; o += kPage) { uint8_t* m = o < kOne ? one + o : two + (o - kOne); if (std::memcmp(m, &before[o], kPage)) std::memcpy(m, &before[o], kPage); }
    }
    if (std::string(name) == "effects" && r3 != ctx->gpr[3]) { ++bad; std::fprintf(stderr, "[fast] effects: result %X, the game %X\n", r3, ctx->gpr[3]); }
    const std::string kind = name;
    if ((kind == "m:solid" || kind == "m:clear" || kind == "m:clearglow") && r3 != ctx->gpr[3]) { ++bad; std::fprintf(stderr, "[fast] %s: result %X, the game %X\n", name, r3, ctx->gpr[3]); }
    y.unequal += bad != 0;
    g_callsSeen += drawing ? gx1.size() / 3 : 0;
    if (mix) {
        if (bad && y.unequal <= 8) std::fprintf(stderr, "[fast] %s: that was made-up material %u\n", name, mixed - mixes);
        for (size_t o = 0; o < kOne + kTwo; o += kPage) { uint8_t* m = o < kOne ? one + o : two + (o - kOne); if (std::memcmp(m, &before[o], kPage)) std::memcpy(m, &before[o], kPage); }
        *ctx = real;
    }
    if (drawing && (y.tests + 1) % 50 == 0) {
        std::fprintf(stderr, "[fast] %s: %zu graphics calls and bytes compared; made-up kinds", name, g_callsSeen);
        for (uint32_t i = 0; i < 28; ++i) std::fprintf(stderr, " %u", g_branches[i]);
        std::fprintf(stderr, "\n");
    }
    if (++y.tests % 50 == 0) std::fprintf(stderr, "[fast] %s: %u tests, %u differ, %u not counted; %.2f us, the game's %.2f us\n", name, y.tests, y.unequal, y.mixed, 1000 * y.mine / y.tests, 1000 * y.theirs / y.tests);
    if (effectsOnly) *ctx = real;
    return true;
#else
    (void)name; (void)ctx; (void)self; (void)every; (void)calls;
    return false;
#endif
}
} // namespace

// ---- One step of an effect (CElementGen::Update, 80357020 and 803571E8): new particles (8035822C), the loop over all of them (80357C7C), the ----
// ---- effects it carries (80359270) and the box around everything (80361260). Starting a carried effect stays the game's.                        ----
namespace {
// PC tests: which of the branches the compared effects went through
const char* const kSeen[] = {"created", "from a source", "from a point", "own numbers", "own numbers grown", "list grown", "parent matrices", "speed kept", "lines", "turned", "turned far", "moved at birth",
    "died at birth", "box while creating", "carried stepped", "carried ended", "carried started", "box of carried", "box of its own", "no box", "extra box", "warm-up", "following speed", "ended early", "speed of time", "modifiers", "0x314 bit 2", "0x398", "other kind carried"};
uint32_t g_seen[32];
inline void Seen(int n, bool yes = true) {
#if !defined(__SWITCH__)
    if (yes && g_objects == 1) ++g_seen[n];
#else
    (void)n; (void)yes;
#endif
}
struct M34 { float m[12]; };
inline void W8(uint32_t a, uint32_t v) { MemoryInline::FlatStore<uint8_t>(a, static_cast<uint8_t>(v)); }
inline uint32_t R8(uint32_t a) { return MemoryInline::FlatLoad<uint8_t>(a); }
inline double RD(uint32_t a) { return std::bit_cast<double>(static_cast<uint64_t>(R32(a)) << 32 | R32(a + 4)); }
inline void WD(uint32_t a, double v) { const uint64_t b = std::bit_cast<uint64_t>(v); W32(a, static_cast<uint32_t>(b >> 32)); W32(a + 4, static_cast<uint32_t>(b)); }
inline M34 RM(uint32_t a) { M34 r; for (uint32_t i = 0; i < 12; ++i) r.m[i] = RF(a + 4 * i); return r; }
M34 Times(const M34& a, const M34& b) { // 803DDF08, in pairs with fused steps
    M34 r;
    for (int i = 0; i < 12; i += 4) for (int c = 0; c < 4; ++c)
        r.m[i + c] = std::fmaf(a.m[i + 2], b.m[8 + c], std::fmaf(a.m[i + 1], b.m[4 + c], a.m[i] * b.m[c])) + (c == 3 ? a.m[i + 3] : 0.0f);
    return r;
}
inline V3 Turn4(const M34& m, const V3& v) {
    auto row = [&](const float* r) { return std::fmaf(r[2], v.z, r[0] * v.x) + (r[3] + r[1] * v.y); };
    return {row(m.m), row(m.m + 4), row(m.m + 8)};
}
inline V3 TurnOnly(uint32_t m, const V3& v) { // 803DDE3C: a three by four without its place
    auto row = [&](uint32_t r) { return std::fmaf(RF(r + 8), v.z, RF(r) * v.x) + (0.0f + RF(r + 4) * v.y); };
    return {row(m), row(m + 0x10), row(m + 0x20)};
}
struct Random { // 803B1544 / 803B15A0: whose dice are thrown, as a list on the stack
    uint32_t r13, slot;
    Random(CpuContext* ctx, uint32_t s, uint32_t state) : r13(ctx->gpr[13]), slot(s) {
        const uint32_t before = R32(r13 - S3(0x232C));
        W32(slot, state); W8(slot + 4, 1); W32(slot + 8, before);
        if (before) W8(before + 4, 0);
        W32(r13 - S3(0x232C), slot); W32(r13 - S3(0x2330), state);
    }
    ~Random() {
        const uint32_t before = R32(slot + 8);
        W32(r13 - S3(0x232C), before);
        if (before) W8(before + 4, 1);
        W32(r13 - S3(0x2330), before ? R32(before) : 0);
    }
};
inline void EmitterTime(uint32_t r13, uint32_t frame) { W32(r13 - S3(0x2370), frame); WF(r13 - S3(0x236C), Whole(static_cast<int32_t>(frame))); } // 803A4230
inline void LifeTime(uint32_t r13, uint32_t life) { W32(r13 - S3(0x237C), life); WF(r13 - S3(0x2378), Whole(static_cast<int32_t>(life))); } // 803A41FC
inline uint32_t OwnNumbers(uint32_t r13, uint32_t list) { // 803A41BC
    const uint32_t before = R32(r13 - S3(0x2380));
    W32(r13 - S3(0x2380), list); W32(r13 - S3(0x693C), P3(0x805CF3E0u)); W32(r13 - S3(0x6940), list ? R32(list + 0x2C) : P3(0x80587588u));
    return before;
}
inline void GrowBy(uint32_t box, const V3& p) { // 80314814
    const float v[3] = {p.x, p.y, p.z};
    for (uint32_t k = 0; k < 3; ++k) {
        const float low = RF(box + 4 * k), high = RF(box + 12 + 4 * k);
        WF(box + 4 * k, v[k] - low >= 0.0f ? low : v[k]);
        WF(box + 12 + 4 * k, v[k] - high >= 0.0f ? v[k] : high);
    }
}
inline void Around(uint32_t self, uint32_t place, float size) { // 803611C8
    const float most = RF(self + 0x37C);
    WF(self + 0x37C, size - most >= 0.0f ? size : most);
    GrowBy(self + 0x364, RV(place));
}
inline uint32_t MethodOf(uint32_t object, uint32_t slot) { return R32(R32(object) + slot); }

void Create(CpuContext* ctx, uint32_t self, int32_t count, uint32_t along) {
    if (count <= 0) return;
    const Frame frame(ctx, 0x2D0);
    const uint32_t sp = ctx->gpr[1], r13 = ctx->gpr[13];
    if (R8(r13 - S3(0x23F0)) == 0) InvokeIndirectCpu(P3(0x803567D8u), ctx);
    const int32_t most = static_cast<int32_t>(R32(self + 0xA4)), have = static_cast<int32_t>(R32(self + 0x34)), alive = static_cast<int32_t>(R32(r13 - S3(0x2400)));
    if (have >= most) return;
    int32_t n = count + have > most ? most - have : count;
    if (n + alive > 0x1000) n = 0x1000 - alive;
    const Random random(ctx, sp + 0xAC, self + 0x320);
    if (n + have > static_cast<int32_t>(R32(self + 0x38))) { Seen(5); ctx->gpr[3] = self + 0x34; ctx->gpr[4] = static_cast<uint32_t>(n + have); InvokeIndirectCpu(P3(0x80361EA0u), ctx); }
    const uint32_t f316 = R8(self + 0x316), f315 = R8(self + 0x315), f317 = R8(self + 0x317);
    if (f316 & 2) { // room for the particles' own numbers
        const int32_t each = static_cast<int32_t>(R32(self + 0x4C)), room = static_cast<int32_t>(R32(self + 0x5C));
        if (room < each * (n + static_cast<int32_t>(R32(self + 0x34)))) {
            const int32_t all = std::min(each * (n * 2) + room, static_cast<int32_t>(R32(self + 0xA4)) * each);
            if (static_cast<int32_t>(R32(self + 0x58)) != all) {
                if (all > static_cast<int32_t>(R32(self + 0x58))) {
                    Seen(4);
                    ctx->gpr[3] = self + 0x58; ctx->gpr[4] = static_cast<uint32_t>(all); InvokeIndirectCpu(P3(0x80362004u), ctx);
                    for (int32_t i = static_cast<int32_t>(R32(self + 0x58)); i < all; ++i) W32(R32(self + 0x60) + 4 * static_cast<uint32_t>(i), 0);
                }
                W32(self + 0x58, static_cast<uint32_t>(all));
            }
        }
    }
    const uint32_t desc = R32(self + 0x2C), numbers = OwnNumbers(r13, R32(desc + 0x178));
    const V3 origin = Turn4(Times(RM(self + 0x174), RM(self + 0x1E0)), RV(self + 0x108));
    WV(sp + 0xA0, origin);
    const uint32_t args[7] = {self + 0x270, self + 0x294, self + 0x210, self + 0x2B8, self + 0x240, self + 0x2DC, sp + 0xA0};
    for (uint32_t k = 0; k < 7; ++k) W32(sp + 0xB8 + 4 * k, args[k]);
    const float part = 1.0f / Whole(count);
    const V3 first = RV(along), step = {part * first.x, part * first.y, part * first.z};
    const uint32_t life = R32(desc + 0x28), strength = R32(desc + 0x44), back = R32(desc + 0x48), source = R32(desc + 0x2C), color = R32(desc + 0x24);
    for (int32_t i = 0; i < n; ++i) {
        const uint32_t at = R32(self + 0x34), p = R32(self + 0x3C) + 0x38 * at, now = R32(self + 0x88);
        W32(self + 0x34, at + 1);
        Seen(0); Seen(source ? 1 : 2); Seen(3, f316 & 2); Seen(6, R32(self + 0x30) == 1); Seen(7, f317 & 0x40); Seen(8, f315 & 4);
        W32(p, R32(sp + 0x130)); // never filled in by the game either
        for (uint32_t k = 4; k < 0x28; k += 4) W32(p + k, 0);
        W32(p + 0x2C, R32(sp + 0x15C)); W32(p + 0x30, R32(sp + 0x160));
        if (R32(self + 0x30) == 1) {
            const uint32_t to = R32(self + 0x48) + 0x24 * at;
            for (uint32_t r = 0; r < 3; ++r) for (uint32_t c = 0; c < 3; ++c) W32(to + 12 * r + 4 * c, R32(self + 0x210 + 16 * r + 4 * c));
        }
        W32(p + 0x28, now);
        LifeTime(r13, 1);
        WF(r13 - S3(0x2364), 0.0f); WF(r13 - S3(0x2360), 0.0f); W32(r13 - S3(0x2368), 0); WF(r13 - S3(0x235C), 0.0f); // 803A4264 for the first frame
        W32(r13 - S3(0x2358), p);
        if (f316 & 2) { // 803578D0
            const uint32_t list = R32(desc + 0x178), extra = R32(self + 0x60) + 4 * (at * R32(self + 0x4C));
            W32(r13 - S3(0x693C), extra);
            for (uint32_t k = 0; static_cast<int32_t>(k) < static_cast<int32_t>(R32(list + 0xC)); ++k) {
                const uint32_t one = R32(list + 0x14) + 12 * k;
                Ask(ctx, one, R32(one + 8), 8, 0, extra, 0);
            }
        }
        if (life) Ask(ctx, life, R32(life), 0x14, 0, p, 0);
        W32(p, R32(p) + now);
        WF(sp + 0xC, 0.0f); if (strength) RealAt(ctx, strength, 0, sp + 0xC);
        WF(sp + 8, 0.0f); if (back) RealAt(ctx, back, 0, sp + 8);
        const float behind = RF(sp + 8) * -1.0f, k = Whole(i);
        WF(sp + 8, behind);
        if (source) {
            Ask(ctx, source, R32(source), 0x14, now, p + 4, p + 0x1C);
            const float b = RF(sp + 8), s = RF(sp + 0xC);
            const V3 a = RV(p + 4), v = RV(p + 0x1C), d = RV(along);
            WV(p + 4, {a.x + k * (b * step.x), a.y + k * (b * step.y), a.z + k * (b * step.z)});
            WV(p + 0x1C, {v.x + s * d.x, v.y + s * d.y, v.z + s * d.z});
        } else {
            const float s = RF(sp + 0xC); const V3 d = RV(along);
            WV(p + 4, {k * (behind * step.x), k * (behind * step.y), k * (behind * step.z)});
            WV(p + 0x1C, {s * d.x, s * d.y, s * d.z});
        }
        const V3 r = TurnOnly(self + 0x210, RV(p + 4)), more = RV(self + 0x12C), place = {(r.x + origin.x) + more.x, (r.y + origin.y) + more.y, (r.z + origin.z) + more.z};
        WV(p + 4, place);
        if (!(f317 & 0x40)) WV(p + 0x1C, TurnOnly(self + 0x210, RV(p + 0x1C)));
        WV(p + 0x10, place);
        if (color) ColorAt(ctx, color, 0, p + 0x34); else W32(p + 0x34, 0xFFFFFFFFu);
        if (f315 & 4) {
            const uint32_t length = R32(desc + 0x14), width = R32(desc + 0x18);
            if (length) RealAt(ctx, length, 0, p + 0x2C); else WF(p + 0x2C, 1.0f);
            if (width) RealAt(ctx, width, 0, p + 0x30); else WF(p + 0x30, 1.0f);
        } else {
            const uint32_t turn = R32(desc + 0x4C), size = R32(desc + 0x40);
            if (turn) {
                RealAt(ctx, turn, 0, p + 0x30);
                Seen(9); Seen(10, !(std::fabs(RF(p + 0x30)) <= 180.0f));
                float a = RF(p + 0x30);
                if (!(std::fabs(a) <= 180.0f)) {
                    a = a - 360.0f * Whole(Cut(0.0027777778450399637f * a));
                    const float over = a - 180.0f, under = -180.0f - a, less = a - 360.0f;
                    a = under >= 0.0f ? 360.0f + a : a;
                    a = over >= 0.0f ? less : a;
                }
                WF(p + 0x30, a);
            } else WF(p + 0x30, 0.0f);
            if (size) RealAt(ctx, size, 0, p + 0x2C); else WF(p + 0x2C, 0.1f);
        }
        if (R8(desc + 0x36) & 1) { // 803ADF84
            const uint32_t speeds = R32(desc + 0x17C), list = R32(speeds + 0xC);
            Seen(11);
            const Frame inner(ctx, 0x20);
            for (uint32_t s = 0; static_cast<int32_t>(s) < static_cast<int32_t>(R32(speeds + 4)); ++s) if (Move(ctx, R32(list + 4 * s), sp + 0xB8, p, 0)) break;
        }
        W32(self + 0x308, R32(self + 0x308) + 1);
        if (R32(p) == 0xFFFFFFFFu) { Seen(12); W32(self + 0x34, R32(self + 0x34) - 1); continue; }
        if (f316 & 0x20) { Seen(13); Around(self, p + 4, RF(p + 0x2C)); }
        W32(r13 - S3(0x2400), R32(r13 - S3(0x2400)) + 1);
        W32(self + 0x304, R32(self + 0x304) + 1);
    }
    OwnNumbers(r13, numbers);
}
void Existing(CpuContext* ctx, uint32_t self) { // 80357C7C around the loop
    {
        const Frame frame(ctx, 0x140);
        const uint32_t sp = ctx->gpr[1];
        W32(self + 0x304, 0);
        EmitterTime(ctx->gpr[13], R32(self + 0x88));
        WV(sp + 0x24, Turn4(Times(RM(self + 0x174), RM(self + 0x1E0)), RV(self + 0x108)));
        const uint32_t args[7] = {self + 0x270, self + 0x294, self + 0x210, self + 0x2B8, self + 0x240, self + 0x2DC, sp + 0x24};
        for (uint32_t k = 0; k < 7; ++k) W32(sp + 0x30 + 4 * k, args[k]);
        ParticleLoop(ctx, self, sp);
        if (R32(self + 0x14)) { Seen(25); ctx->gpr[3] = self; InvokeIndirectCpu(P3(0x80358174u), ctx); }
    }
}
uint32_t Over(CpuContext* ctx, uint32_t e) { // 80359E80: nothing left of it
    if (MethodOf(e, 0x6C) != P3(0x80359E80u)) return Virtual(ctx, e, 0x6C, e, ctx->gpr[4], ctx->gpr[5]);
    for (uint32_t c = R32(e + 0x32C); c != R32(e + 0x32C) + 4 * R32(e + 0x324); c += 4) if (Over(ctx, R32(c)) == 0) return 0;
    return static_cast<int32_t>(R32(e + 0x310)) < static_cast<int32_t>(R32(e + 0x88)) && R32(e + 0x304) == 0;
}
uint32_t Effect(CpuContext* ctx, uint32_t self, double dt);
bool Starts(CpuContext* ctx, uint32_t self) { // whether this frame starts a carried effect
    const uint32_t desc = R32(self + 0x2C), now = R32(self + 0x88);
    if (now == R32(self + 0x9C)) return false;
    const int32_t at = static_cast<int32_t>(now), end = static_cast<int32_t>(R32(self + 0x310));
    if (R8(desc + 0xBC) && now == R32(self + 0x330)) return true;
    if (R8(desc + 0xE8) && at < end && (R8(self + 0x314) & 0x40)) {
        const int32_t from = static_cast<int32_t>(R32(self + 0x334)), every = static_cast<int32_t>(R32(self + 0x338));
        if (at >= from && (every == 0 || every == -1 || (at - from) % every == 0)) return true;
    }
    if (R32(desc + 0xF4) && at < end) {
        ctx->gpr[3] = R32(desc + 0xF4); ctx->gpr[4] = now; InvokeIndirectCpu(P3(0x803C8ADCu), ctx);
        if (R32(ctx->gpr[3]) != 0) return true;
    }
    return (R8(desc + 0xD4) && at == end) || (R8(desc + 0x104) && now == R32(self + 0x33C)) || (R8(desc + 0x118) && now == R32(self + 0x34C));
}
void Carried(CpuContext* ctx, uint32_t self, double dt) {
    if (std::fabs(dt - 0.0) < RD(P3(0x80586890u))) return;
    if (Starts(ctx, self)) { Seen(16); ctx->gpr[3] = self; ctx->fpr[1].d = dt; InvokeIndirectCpu(P3(0x80359270u), ctx); return; }
    const Frame frame(ctx, 0xB0);
    const Random random(ctx, ctx->gpr[1] + 0x68, self + 0x320);
    for (uint32_t at = R32(self + 0x32C); at != R32(self + 0x32C) + 4 * R32(self + 0x324);) {
        const uint32_t e = R32(at);
        const bool same = MethodOf(e, 0xC) == P3(0x80357020u);
        Seen(same ? 14 : 28);
        if (same) Effect(ctx, e, dt);
        else { ctx->fpr[1].d = dt; Virtual(ctx, e, 0xC, e, ctx->gpr[4], ctx->gpr[5]); }
        if (Over(ctx, e) != 1) { at += 4; continue; }
        Seen(15);
        if (e) Virtual(ctx, e, 8, e, 1, ctx->gpr[5]);
        uint32_t left = static_cast<uint32_t>(static_cast<int32_t>(at - R32(self + 0x32C)) / 4), to = R32(self + 0x32C) + 4 * left;
        for (uint32_t from = at + 4; from != R32(self + 0x32C) + 4 * R32(self + 0x324); from += 4, to += 4, ++left) W32(to, R32(from));
        W32(self + 0x324, left);
    }
    W32(self + 0x9C, R32(self + 0x88));
}
void Box(CpuContext* ctx, uint32_t self) {
    const Frame frame(ctx, 0x140);
    const uint32_t sp = ctx->gpr[1], none = P3(0x80585F88u), f316 = R8(self + 0x316), all = sp + 0xB8;
    bool any = false;
    for (uint32_t k = 0; k < 24; k += 4) W32(all + k, R32(none + k));
    if (f316 & 0x20) for (uint32_t c = R32(self + 0x32C); c != R32(self + 0x32C) + 4 * R32(self + 0x324); c += 4) {
        const uint32_t e = R32(c);
        uint32_t box = sp + 0x98;
        if (MethodOf(e, 0x70) == P3(0x80361558u)) {
            if (!(R8(e + 0x317) & 0x80) || static_cast<int32_t>(R32(e + 0x30C)) <= 0) continue;
            box = e + 0x380;
        } else {
            Virtual(ctx, e, 0x70, box, e, ctx->gpr[5]);
            if (R8(sp + 0xB0) == 0) continue;
        }
        any = true; Seen(17);
        GrowBy(all, RV(box)); GrowBy(all, RV(box + 12));
    }
    uint32_t count = R32(self + 0x304); // 8036108C
    for (uint32_t c = R32(self + 0x32C); c != R32(self + 0x32C) + 4 * R32(self + 0x324); c += 4) {
        const uint32_t e = R32(c);
        const bool same = MethodOf(e, 0x90) == P3(0x80361D00u) || Virtual(ctx, e, 0x90, e, ctx->gpr[4], ctx->gpr[5]) == 0x50415254u;
        count += same ? R32(e + 0x30C) : Virtual(ctx, e, 0x74, e, ctx->gpr[4], ctx->gpr[5]);
    }
    W32(self + 0x30C, count);
    auto own = [&] { return static_cast<int32_t>(MethodOf(self, 0x74) == P3(0x8005CF50u) ? R32(self + 0x304) : Virtual(ctx, self, 0x74, self, ctx->gpr[4], ctx->gpr[5])); };
    if (((f316 & 0x20) && own() > 0) || (f316 & 0x10)) {
        Seen(18);
        const float half = RF(self + 0x37C) * 0.5f, wide[3] = {half * RF(self + 0x138), half * RF(self + 0x13C), half * RF(self + 0x140)};
        const M34 m = Times(Times(RM(self + 0x144), RM(self + 0x240)), RM(self + 0x1B0));
        for (uint32_t r = 0; r < 3; ++r) { // 80314990
            const float* row = m.m + 4 * r;
            float low = row[3], high = row[3];
            for (uint32_t c = 0; c < 3; ++c) {
                const float a = row[c] * RF(self + 0x364 + 4 * c), b = row[c] * RF(self + 0x370 + 4 * c), d = a - b;
                low = low + (d >= 0.0f ? b : a); high = high + (d >= 0.0f ? a : b);
            }
            const float place = RF(self + 0x120 + 4 * r);
            WF(self + 0x380 + 4 * r, (low + place) - wide[r]);
            WF(self + 0x38C + 4 * r, (high + place) + wide[r]);
        }
        W8(self + 0x317, R8(self + 0x317) | 0x80);
    } else {
        Seen(19);
        for (uint32_t k = 0; k < 24; k += 4) W32(self + 0x380 + k, R32(none + k));
        W8(self + 0x317, R8(self + 0x317) & ~0x80u);
    }
    if (any) {
        GrowBy(self + 0x380, RV(all)); GrowBy(self + 0x380, RV(all + 12));
        W8(self + 0x317, R8(self + 0x317) | 0x80);
    }
}
uint32_t Steps(CpuContext* ctx, uint32_t self, double dt) { // 803571E8: as many 60ths of a second as fit
    const Frame frame(ctx, 0x160);
    const uint32_t sp = ctx->gpr[1], r13 = ctx->gpr[13], desc = R32(self + 0x2C);
    const uint64_t started = PPC_ReadTimeBase();
    const Random random(ctx, sp + 0x68, self + 0x320);
    const double tick = RD(P3(0x80586878u)), close = RD(P3(0x80586888u));
    double more = std::fabs(dt - tick) < close ? tick : dt, now = tick * static_cast<double>(static_cast<int32_t>(R32(self + 0x88)));
    EmitterTime(r13, R32(self + 0x88));
    const uint32_t numbers = OwnNumbers(r13, R32(desc + 0x178));
    if (R32(desc + 8)) {
        Seen(24);
        WF(sp + 0x10, 1.0f);
        RealAt(ctx, R32(desc + 8), static_cast<int32_t>(R32(self + 0x88)), sp + 0x10);
        more = more * static_cast<double>(RF(sp + 0x10));
        more = 0.0 < more ? more : 0.0;
    }
    WD(self + 0x90, RD(self + 0x90) + more);
    uint32_t steps = 0;
    while (now < RD(self + 0x90) && !(std::fabs(now - RD(self + 0x90)) < close)) {
        for (uint32_t k = 0; k < 12; k += 4) { W32(self + 0x364 + k, 0x7F7FFFFFu); W32(self + 0x370 + k, 0xFF7FFFFFu); }
        W32(self + 0x37C, 0);
        EmitterTime(r13, R32(self + 0x88));
        W32(r13 - S3(0x2374), self + 0xB4);
        if (const uint32_t v = R32(desc + 0x30)) Ask(ctx, v, R32(v), 0x14, R32(self + 0x88), self + 0xB4, 0);
        Existing(ctx, self);
        LifeTime(r13, R32(self + 0x310));
        if (static_cast<int32_t>(R32(self + 0x88)) < static_cast<int32_t>(R32(self + 0x310)) && (R8(self + 0x314) & 0x40)) {
            const uint32_t rate = R32(desc + 0x20);
            WF(sp + 0xC, 0.0f);
            Ask(ctx, rate, R32(rate), 0x14, R32(self + 0x88), sp + 0xC, 0);
            if (ctx->gpr[3] != 0) { Seen(23); W32(self + 0x34, 0); OwnNumbers(r13, numbers); return 1; }
            const float n = RF(sp + 0xC) * RF(self + 0xB0), sum = RF(self + 0xA0) + (0.0f < n ? n : 0.0f);
            const int32_t born = Cut(static_cast<float>(std::floor(static_cast<double>(sum))));
            WF(self + 0xA0, sum - Whole(born));
            if (const uint32_t v = R32(desc + 0x1C)) Ask(ctx, v, R32(v), 0x14, R32(self + 0x88), self + 0xA4, 0);
            Create(ctx, self, born, self + 0x114);
        }
        if (R8(self + 0x314) & 2) { Seen(26); ctx->gpr[3] = self; InvokeIndirectCpu(P3(0x80358BFCu), ctx); }
        if (R32(self + 0x398)) { Seen(27); ctx->gpr[3] = self; InvokeIndirectCpu(P3(0x803577C4u), ctx); }
        Carried(ctx, self, tick);
        now = now + tick;
        ++steps;
        W32(self + 0x88, R32(self + 0x88) + 1);
        W8(self + 0x314, R8(self + 0x314) & ~0x20u);
    }
    if (std::fabs(now - RD(self + 0x90)) < close) {
        WD(self + 0x90, now); WF(self + 0x98, 1.0f);
    } else {
        Carried(ctx, self, more - tick * static_cast<double>(static_cast<int32_t>(steps)));
        WF(self + 0x98, 1.0f - static_cast<float>((now - RD(self + 0x90)) / tick));
    }
    if (R8(self + 0x316) & 0x10) {
        Seen(20);
        WF(sp + 8, 0.0f);
        if (const uint32_t v = R32(desc + 0x74)) RealAt(ctx, v, static_cast<int32_t>(R32(self + 0x88)), sp + 8);
        WV(sp + 0x5C, RV(P3(0x80587940u)));
        if (const uint32_t v = R32(desc + 0x78)) Ask(ctx, v, R32(v), 0x14, R32(self + 0x88), sp + 0x5C, 0);
        const V3 o = Turn4(Times(RM(self + 0x174), RM(self + 0x1E0)), RV(self + 0x108)), r = TurnOnly(self + 0x210, RV(sp + 0x5C)), t = RV(self + 0x12C);
        WV(sp + 0x5C, {(r.x + o.x) + t.x, (r.y + o.y) + t.y, (r.z + o.z) + t.z});
        Around(self, sp + 0x5C, 2.0f * RF(sp + 8));
    }
    Box(ctx, self);
    WF(self + 0x35C, static_cast<float>(static_cast<int64_t>(PPC_ReadTimeBase() - started)) * RF(P3(0x805CF4C8u)));
    W32(r13 - S3(0x23F8), R32(r13 - S3(0x23F8)) + R32(self + 0x34));
    OwnNumbers(r13, numbers);
    return 0;
}
uint32_t Effect(CpuContext* ctx, uint32_t self, double dt) { // 80357020
    const Frame frame(ctx, 0x50);
    const uint32_t sp = ctx->gpr[1], r13 = ctx->gpr[13];
    if (dt > RD(P3(0x80586870u))) {
        if (R8(self + 0x104)) {
            Seen(22);
            const float per = 1.0f / static_cast<float>(dt);
            const V3 to = RV(self + 0x108), from = RV(self + 0xF8);
            const float t = 0.016666667535901070f;
            WV(self + 0x114, {(per * (to.x - from.x)) * t, (per * (to.y - from.y)) * t, (per * (to.z - from.z)) * t});
        }
        for (uint32_t k = 0; k < 12; k += 4) W32(self + 0xF8 + k, R32(self + 0x108 + k));
        if (R8(self + 0x104) == 0) W8(self + 0x104, 1);
    }
    W32(sp + 0x24, 0x50415254u); W32(sp + 0x28, self); W32(sp + 0x2C, R32(r13 - S3(0x2354)));
    W32(r13 - S3(0x2354), sp + 0x24);
    const uint32_t warm = R32(R32(self + 0x2C) + 4);
    if (warm && !(R8(self + 0x315) & 1)) {
        W32(sp + 8, 0); Seen(21);
        Ask(ctx, warm, R32(warm), 0x14, R32(self + 0x88), sp + 8, 0);
        Steps(ctx, self, RD(P3(0x80586878u)) * static_cast<double>(static_cast<int32_t>(R32(sp + 8))));
        W8(self + 0x315, R8(self + 0x315) | 1);
    }
    const uint32_t ended = Steps(ctx, self, dt);
    W32(r13 - S3(0x2354), R32(sp + 0x2C));
    return ended;
}
} // namespace
extern "C" bool Prime3_Effect(CpuContext* ctx, uint32_t self) {
    static uint32_t calls = 0;
#if !defined(__SWITCH__)
    static const uint32_t every = [] { const char* v = std::getenv("PRIME_EFFECTS"); return v ? static_cast<uint32_t>(std::atoi(v)) : 60u; }();
    if (BothWays("effects", ctx, self, every, calls)) {
        static uint32_t tests = 0;
        if (++tests % 50 == 0) { std::string line = "[fast] effects seen:"; for (int i = 0; i < 29; ++i) line += std::string(" ") + kSeen[i] + "=" + std::to_string(g_seen[i]) + (i < 28 ? "," : ""); std::fprintf(stderr, "%s\n", line.c_str()); }
        if (!std::getenv("PRIME_EFFECTS")) return true;
    }
#endif
    if (!ObjectsOn()) return false;
    ctx->gpr[3] = Effect(ctx, ctx->gpr[3], ctx->fpr[1].d);
    return true;
}

// ---- The voices of the sound library, handed to the mixer for every block (AXSyncPBs 804C0020, one voice 804BFAD0). ----
namespace {
void HandOver(uint32_t r13, uint32_t voice, uint32_t blocks) { // what has changed goes to the mixer's block, how far it has come comes back
    W32(r13 - S3(0x1F08), R32(r13 - S3(0x1F08)) + 1);
    const uint32_t f = R32(voice + 0x1C);
    uint8_t* const to = Memory::GetPointer(blocks + 0x140 * R32(voice + 0x18)); uint8_t* const from = Memory::GetPointer(voice + 0x28);
    auto give = [&](uint32_t at, auto n) { std::memcpy(to + at, from + at, n()); };
    auto take = [&](uint32_t at, auto n) { std::memcpy(from + at, to + at, n()); };
#define BYTES(n) [] { return static_cast<size_t>(n); }
    if (f == 0) { take(0x10, BYTES(2)); take(0x6A, BYTES(2)); take(0x7A, BYTES(4)); return; }
    if (f & P3(0x80000000u)) { give(0, BYTES(0x140)); return; }
    if (f & 1) give(8, BYTES(4));
    if (f & 2) give(0xC, BYTES(4));
    if (f & 4) give(0x10, BYTES(2)); else take(0x10, BYTES(2));
    if (f & 8) give(0x12, BYTES(2));
    if (f & 0x10) give(0x14, BYTES(0x30));
    if (f & 0x40) give(0x4E, BYTES(4));
    else if (f & 0x20) { give(0x44, BYTES(0xE)); std::memset(Memory::GetPointer(R32(voice + 0x24)), 0, 0x40); }
    if (f & 0x80) give(0x52, BYTES(0x18));
    if (f & 0x200) { take(0x6A, BYTES(2)); give(0x6C, BYTES(2)); } else if (f & 0x100) give(0x6A, BYTES(4));
    if (f & 0x7800) {
        if (f & 0x800) give(0x6E, BYTES(2));
        if (f & 0x1000) give(0x72, BYTES(4));
        if (f & 0x2000) give(0x76, BYTES(4));
        if (f & 0x4000) give(0x7A, BYTES(4)); else take(0x7A, BYTES(4));
    } else if (f & 0x400) give(0x6E, BYTES(0x10)); else take(0x7A, BYTES(4));
    if (f & 0x8000) give(0x7E, BYTES(0x28));
    if (f & 0x20000) give(0xA6, BYTES(4)); else if (f & 0x10000) give(0xA6, BYTES(0xE));
    if (f & 0x40000) give(0xB4, BYTES(6));
    if (f & 0x100000) give(0xBE, BYTES(4)); else if (f & 0x80000) give(0xBA, BYTES(8));
    if (f & 0x400000) give(0xCC, BYTES(0xA)); else if (f & 0x200000) give(0xC2, BYTES(0x14));
    if (f & 0x800000) give(0xD6, BYTES(2));
    if (f & 0x1000000) give(0xD8, BYTES(2));
    if (f & 0x2000000) give(0xDA, BYTES(0x20));
    if (f & 0x4000000) give(0xFA, BYTES(0x10));
    if (f & 0x8000000) give(0x10A, BYTES(0xA));
    if (f & 0x20000000) give(0x118, BYTES(4)); else if (f & 0x40000000) give(0x11E, BYTES(0xA)); else if (f & 0x10000000) give(0x114, BYTES(0x14));
#undef BYTES
}
uint32_t VoiceCost(uint32_t v) { // the time the console's sound chip would need for it
    auto h = [&](uint32_t at) { return static_cast<uint32_t>(MemoryInline::FlatLoad<uint16_t>(v + at)); };
    uint32_t cost = 0x183;
    if (h(0xE2)) cost += 0x135;
    if (h(0xEA)) cost += 0x400;
    if (h(0x6C) == 1) cost += 0x1B;
    const uint32_t kind = h(0x30), pitch = (((h(0xCE) << 16 | h(0xD0)) << 9) + 0x8000u) >> 16;
    cost += kind == 0 ? pitch + 0x619 : kind == 1 ? pitch + 0x5BA : 0x25D;
    const uint32_t mix = R32(v + 0x34);
    for (int turn : {13, 2, 8, 18}) cost += R32(P3(0x805A2800u) + (std::rotl(mix, turn) & 0x7C));
    if (h(0xFE) == 1) {
        cost += 0x265;
        if (h(0x13C) == 1) cost += 0x76; else if (h(0x13C) == 2) cost += 0x342;
        const uint32_t m = h(0x100);
        for (int turn : {30, 2, 20, 22, 24, 26, 28, 0}) cost += R32(P3(0x805A2880u) + (std::rotl(m, turn) & 0xC));
    }
    return cost;
}
void SyncVoices(CpuContext* ctx, uint32_t used) {
    const Frame frame(ctx, 0x30);
    const uint32_t r13 = ctx->gpr[13], blocks = R32(r13 - S3(0x1F18)), count = R32(r13 - S3(0x1F0C)), most = R32(r13 - S3(0x1F00));
    auto call = [&](uint32_t f, uint32_t r3, uint32_t r4) { ctx->gpr[3] = r3; ctx->gpr[4] = r4; InvokeIndirectCpu(f, ctx); };
    auto h = [](uint32_t a) { return static_cast<uint32_t>(MemoryInline::FlatLoad<uint16_t>(a)); };
    W32(r13 - S3(0x1F08), 0);
    // The game invalidates and flushes the processor's cache for these blocks. Here that only tells the graphics side of new contents; it never reads them.
    uint32_t cost = R32(r13 - S3(0x1FBC)) + 0x258 * count + used + 0x20;
    for (uint32_t rank = 31; rank != 0; --rank) for (uint32_t v = R32(P3(0x805DBA18u) + 4 * rank), next; v != 0; v = next) {
        next = R32(v);
        if (next) Fetch(next);
        const uint32_t block = blocks + 0x140 * R32(v + 0x18);
        if (h(v + 0x6C) == 1) cost += 0x81;
        if (R32(v + 0x20)) call(P3(0x804BF95Cu), block, 0);
        if (h(v + 0x38) != 1) HandOver(r13, v, blocks);
        else {
            cost += VoiceCost(v);
            if (most > cost) HandOver(r13, v, blocks);
            else { // too much for the chip: this one falls silent
                if (h(block + 0x10) == 1) call(P3(0x804BF95Cu), block, 0);
                W16(v + 0x38, 0); W16(block + 0x10, 0);
                W32(v + 8, R32(r13 - S3(0x2018))); W32(r13 - S3(0x2018), v); // 804BD9A8
            }
        }
        W32(v + 0x1C, 0); W32(v + 0x20, 0);
    }
    W32(r13 - S3(0x1F04), cost);
    for (uint32_t v = R32(P3(0x805DBA18u)); v != 0; v = R32(v)) { // the free ones
        const uint32_t block = blocks + 0x140 * R32(v + 0x18);
        if (R32(v + 0x20)) call(P3(0x804BF95Cu), block, 0);
        W32(v + 0x20, 0); W16(block + 0x10, 0);
    }
}
} // namespace
extern "C" bool Prime3_SyncVoices(CpuContext* ctx, uint32_t self) {
    static uint32_t calls = 0;
#if !defined(__SWITCH__)
    static const uint32_t every = [] { const char* v = std::getenv("PRIME_VOICES"); return v ? static_cast<uint32_t>(std::atoi(v)) : 100u; }();
    if (BothWays("voices", ctx, self, every, calls) && !std::getenv("PRIME_VOICES")) return true;
#endif
#if !defined(__SWITCH__)
    static const bool turns = std::getenv("PRIME_TURNS") != nullptr; // both versions by turns in ordinary play, for their times
    if (turns && g_objects == 0) {
        static uint32_t n = 0; static double times[2];
        const int which = ++n & 1;
        g_objects = 1 + which;
        const auto t = Clock::now(); InvokeIndirectCpu(self, ctx); times[which] += Ms(t);
        g_objects = 0;
        if (n % 4000 == 0) std::fprintf(stderr, "[fast] voices by turns: %.3f us, the game's %.3f us\n", 2000 * times[0] / n, 2000 * times[1] / n);
        return true;
    }
#endif
    if (!ObjectsOn()) return false;
    SyncVoices(ctx, ctx->gpr[3]);
    return true;
}

// ---- One surface of a model (8034F01C and the short ways through 8034CED4): the same material as the surface before, or the same shader ----
// ---- with other textures. A new shader stays the game's.                                                                             ----
extern "C" void GX__CallDisplayList_80172f64(uint32_t list, uint32_t bytes);
extern "C" void GX__LoadTexObj_80170f2c(uint32_t object, uint32_t map);
void GxCallDisplayLists(const uint32_t* lists, uint32_t count); // gx/gx_dl.cpp
namespace {
constexpr uint32_t kDrawState = P3(0x805CE918u); // what the game last told the graphics chip
uint32_t g_lists[2]; // lists of rooms and the surfaces in them
uint32_t g_drawn[5]; // not wanted, same material, same shader, new shader, textures the game had to look after
inline uint32_t R16(uint32_t a) { return MemoryInline::FlatLoad<uint16_t>(a); }
// Surfaces that follow each other without a change in between go to the drawing thread together.
struct Bundle {
    uint32_t lists[2 * 64], count = 0;
    void Add(uint32_t list, uint32_t bytes) { lists[2 * count] = list; lists[2 * count + 1] = bytes; if (++count == 64) Send(); }
    void Send() { if (count) { GxCallDisplayLists(lists, count); count = 0; } }
};
inline bool DrawingOn() { return g_objects == 1 || (g_objects == 0 && (Setting() == 6 ? g_turn : Mode() != 0)); }
void Flush(CpuContext* ctx);
void DrawList(CpuContext* ctx, uint32_t surface, Bundle* bundle) { // 8036FAF8
    const uint32_t list = surface + ((R32(surface + 0x1C) + 0x4F) & ~31u), bytes = R32(surface + 0x10) & 0x7FFFFFFFu;
    if (bundle) {
        if ((R8(kDrawState + 0x80) | R8(kDrawState + 0x81)) == 0) { bundle->Add(list, bytes); return; }
        bundle->Send();
    }
    auto call = [&](uint32_t f) { InvokeIndirectCpu(f, ctx); };
    if (R8(kDrawState + 0x81)) Flush(ctx);
    GX__CallDisplayList_80172f64(list, bytes);
    if (R8(kDrawState + 0x80)) { ctx->gpr[3] = P3(0x8059DEA0u); ctx->gpr[4] = 0x39; ctx->gpr[5] = 1; call(P3(0x804D6550u)); }
}
void Textures(CpuContext* ctx, uint32_t model, uint32_t material) { // 8034E3D4
    const uint32_t at = R32(model + 0x3C) + 0x1E * material, flags = R16(at + 4), r13 = ctx->gpr[13];
    if (!(flags & 1)) { // not all of them are loaded yet
        ++g_drawn[4];
        ctx->gpr[3] = model + 0x30; ctx->gpr[4] = material;
        InvokeIndirectCpu(P3(0x8034E3D4u), ctx);
        return;
    }
    const uint32_t first = R32(model + 0x44) + 8 * R16(at + 2), textures = R32(model + 0x34), bound = R32(r13 - S3(0x68D8));
    for (uint32_t i = 0; i < flags >> 1; ++i) {
        const int32_t t = RS16(first + 8 * i);
        if (t == -1) break;
        const uint32_t texture = R32(textures + 0xC * t + 8);
        if (R32(bound + 4 * i) == texture + 1) continue;
        const uint32_t state = R8(texture + 0xA);
        if ((state & 0x10) || ((state & 0x40) && R32(texture + 0x44) != 1)) {
            ++g_drawn[4];
            ctx->gpr[3] = texture; ctx->gpr[4] = i; ctx->gpr[5] = 1;
            InvokeIndirectCpu(P3(0x803F11E4u), ctx);
            continue;
        }
        GX__LoadTexObj_80170f2c(texture + 0x24, i);
        W32(bound + 4 * i, texture + 1);
        W32(texture + 0x4C, R32(r13 - S3(0x2214)));
        W32(r13 - S3(0x2218), R32(r13 - S3(0x2218)) + 1);
    }
}
// Rows of copies: see Prime3_RowAdd below. While a row is drawn, the steps that set up a material note here which texture coordinates use
// a matrix made from the model's own (moving textures of kind 0: reflections by the direction of the surface).
void NoteReflection(uint32_t coord, bool own, uint32_t slot, bool strange);
bool g_benchReflect = false; // PRIME_ROW_REFLECT=1: the bench turns every moving texture into a reflection
uint32_t g_benchForced = 0;
bool Surface(CpuContext* ctx, uint32_t model, uint32_t surface, uint32_t how, Bundle* bundle = nullptr) {
    const uint32_t r13 = ctx->gpr[13], own = R32(surface + 0xC);
    if ((R32(R32(model + 0x28) + 0x3C * own + 0x10) >> 15) & R32(r13 - S3(0x69B0))) { ++g_drawn[0]; return true; }
    uint32_t material = own;
    if (const uint32_t set = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(R8(how + 5)))); set != 0) { // 8034FE58
        const uint32_t sets = (R32(model + 0x7C) >> 15) & 0xFF;
        if (sets == 0) return false;
        material += (set < sets ? set : sets - 1) * (R32(model + 0x2C) / sets);
    }
    const uint32_t last = R32(r13 - S3(0x69D4)), flags = R16(how + 6);
    if (R8(r13 - S3(0x69D8)) == 0 || R32(r13 - S3(0x2460)) != model) { ++g_drawn[3]; return false; }
    if (last == material) {
        ++g_drawn[1];
        if (!(flags & 0x1000)) { const Frame frame(ctx, 0x80); DrawList(ctx, surface, bundle); }
        return true;
    }
    const uint32_t shader = R32(r13 - S3(0x69D0));
    if (last == ~0u || shader == ~0u || static_cast<int32_t>(shader) != RS16(R32(model + 0x3C) + 0x1E * material)) { ++g_drawn[3]; return false; }
    ++g_drawn[2];
    const Frame frame(ctx, 0x80);
    if (!(flags & 4)) { if (bundle) bundle->Send(); Textures(ctx, model, material); }
    if (!(flags & 0x1000)) DrawList(ctx, surface, bundle);
    W32(r13 - S3(0x69D4), material);
    return true;
}
} // namespace
extern "C" bool Prime3_Surface(CpuContext* ctx, uint32_t self) {
    static uint32_t calls = 0;
#if !defined(__SWITCH__)
    static const uint32_t every = [] { const char* v = std::getenv("PRIME_SURFACE"); return v ? static_cast<uint32_t>(std::atoi(v)) : 100003u; }();
    if (BothWays("surface", ctx, self, every, calls)) return true;
    static uint32_t n = 0;
    static const bool callers = std::getenv("PRIME_CALLERS") != nullptr; // who draws surfaces one by one (by return address)
    if (callers) {
        static std::vector<std::pair<uint32_t, uint32_t>> who;
        size_t k = 0; while (k < who.size() && who[k].first != ctx->lr) ++k;
        if (k == who.size()) who.push_back({ctx->lr, 0});
        ++who[k].second;
        if ((n + 1) % 50000 == 0) { std::fprintf(stderr, "[fast] callers after %u (lists: %u, surfaces in them %u):", n + 1, g_lists[0], g_lists[1]); for (auto& [a, c] : who) std::fprintf(stderr, " %08X %u", a, c); std::fprintf(stderr, "\n"); }
    }
    if (++n % 1000000 == 0) std::fprintf(stderr, "[fast] surfaces: %u, not wanted %u, same material %u, same shader %u, new shader %u; textures left to the game %u\n", n, g_drawn[0], g_drawn[1], g_drawn[2], g_drawn[3], g_drawn[4]);
#endif
    if (!DrawingOn()) return false;
    return Surface(ctx, ctx->gpr[3], R32(ctx->gpr[4]), ctx->gpr[5]);
}
// The rest of a room's list of surfaces (4 bytes each: surface, light set) that belong to one light set: the inner loops of 80481DD4,
// 80482000 and 804824C0. false: the game's own loop goes on.
extern "C" bool Prime3_SurfaceList(CpuContext* ctx, uint32_t sp, uint32_t at, uint32_t end, uint32_t room, uint32_t area, uint32_t set, uint32_t model, uint32_t how) {
    if (!DrawingOn()) return false;
    ctx->gpr[1] = sp;
    {
        const Frame frame(ctx, 0x40);
        const uint32_t sets = R32(area + 0x20), table = R32(room + 0x70), materials = R32(model + 0x28), slot = ctx->gpr[1] + 8;
        auto surfaceAt = [&](uint32_t p) { return table + 4 * R16(p); };
        Bundle bundle;
        ++g_lists[0]; g_lists[1] += (end - at) / 4;
        for (; at != end; at += 4) {
            const uint32_t left = (end - at) / 4;
            if (left > 8) Fetch(surfaceAt(at + 32));
            if (left > 5) Fetch(R32(surfaceAt(at + 20)) + 8);
            if (left > 3) Fetch(materials + 0x3C * R32(R32(surfaceAt(at + 12)) + 0xC) + 0x10);
            if (R8(sets + R16(at + 2)) != set) continue;
            const uint32_t surface = R32(surfaceAt(at));
            if (Surface(ctx, model, surface, how, &bundle)) continue;
            bundle.Send();
            W32(slot, surface);
            ctx->gpr[3] = how; ctx->gpr[4] = slot; ctx->gpr[5] = model;
            InvokeIndirectCpu(P3(0x8034CED4u), ctx);
        }
        bundle.Send();
    }
    return true;
}
extern "C" bool Prime3_Room(CpuContext* ctx, uint32_t self) { // PC test only: a whole room with every surface in it
#if !defined(__SWITCH__)
    static uint32_t calls = 0;
    static const uint32_t every = [] { const char* v = std::getenv("PRIME_ROOM"); return v ? static_cast<uint32_t>(std::atoi(v)) : 211u; }();
    return BothWays("room", ctx, self, every, calls);
#else
    (void)ctx; (void)self;
    return false;
#endif
}

// ---- Setting up a new material (the shader kinds 80349438, 80349F00 and 8034AA3C, called by 8034CED4): the steps that write the colour ----
// ---- stages into the game's own copy of the chip's state (kDrawState) and the flush that sends what changed (8036F4D0).               ----
extern "C" {
void GX__SetTevOrder_8017214c(uint32_t, uint32_t, uint32_t, uint32_t);
void GX__SetTexCoordGen2_8016e37c(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
void GX__SetNumTexGens_8016e5a4(uint32_t);
void GX__SetNumChans_8017054c(uint32_t);
void GX__SetChanCtrl_80170570(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
void GX__SetNumIndStages_80171b38(uint32_t);
void GX__SetTevDirect_80171b58(uint32_t);
void GX__SetTevColor_80171e10(uint32_t, uint32_t);
void GX__SetAlphaCompare_80172088(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
void GX__SetNumTevStages_801722a8(uint32_t);
void GX__SetZMode_80172824(uint32_t, uint32_t, uint32_t);
void GX__SetZCompLoc_80172858(uint32_t);
void GX__SetDstAlpha_8017295c(uint32_t, uint32_t);
void GX_HLE_FIFO_WriteBurst(const uint8_t* data, uint32_t sizeBytes);
}
namespace {
constexpr uint32_t kD = kDrawState, kEnv = kD + 0x498, kRegs = kD + 0x598, kScaled = P3(0x805CE308u), kPasses = P3(0x805CFD40u), kGx = P3(0x80676080u);
inline void Changed(uint32_t at, uint32_t mask, uint32_t reg, uint32_t v) { // 80370138, 80370190
    if (R32(at) == v) return;
    W32(at, v);
    const uint32_t bits = R32(mask), bit = 1u << reg;
    if (bits & bit) return;
    W32(mask, bits | bit);
    W32(at + 4, R32(kD + 0x698)); W32(kD + 0x698, at);
    W8(kD + 0x81, R8(kD + 0x81) | 0x20);
}
inline void Env(uint32_t reg, uint32_t keep, uint32_t v) { const uint32_t at = kEnv + 8 * reg; Changed(at, kD + 0x490, reg, (R32(at) & keep) | v); }
inline void Reg(uint32_t reg, uint32_t v) { Changed(kRegs + 8 * reg, kD + 0x494, reg, v); }
inline void ColourIn(uint32_t stage, uint32_t v) { Env(stage, 0xFFFF0000u, v); }
inline void AlphaIn(uint32_t stage, uint32_t v) { Env(stage + 16, 0xFFFF000Fu, v); }
inline void ColourOp(uint32_t stage, uint32_t v) { Env(stage, 0xFF00FFFFu, v << 16); }
inline void AlphaOp(uint32_t stage, uint32_t v) { Env(stage + 16, 0xFF00FFFFu, v << 16); }
inline void Plain(uint32_t stage) { ColourOp(stage, 8); AlphaOp(stage, 8); } // 8036FA08
inline void Order(uint32_t stage, uint32_t coord, uint32_t map, uint32_t colour) { // 80370298
    const uint32_t v = (coord & 0xFF) | ((colour << 8) & 0xFF00) | ((map << 16) & 0x1FF0000), at = kD + 0x98 + 8 * stage;
    if (R32(at) == v) return;
    W32(at, v);
    GX__SetTevOrder_8017214c(stage, coord, map, colour);
    W8(kD + 0x81, R8(kD + 0x81) | 1);
    const uint32_t shift = 2 * stage;
    if (shift < 32) W32(kD + 0x8C, (R32(kD + 0x8C) & ~(3u << shift)) | (R8(P3(0x80586ED8u) + (colour & 15)) << shift));
}
inline void Coord(uint32_t coord, uint32_t key, uint32_t func, uint32_t source, uint32_t matrix, uint32_t normal, uint32_t post) {
    const uint32_t at = kD + 0x114 + 4 * coord;
    if (R32(at) == key) return;
    W32(at, key);
    GX__SetTexCoordGen2_8016e37c(coord, func, source, matrix, normal, post);
}
inline void ConstantColour(uint32_t k, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    Reg(2 * k + 1, ((0xE0 + 2 * k) << 24) | 0x800000u | (a << 12) | r);
    Reg(2 * k + 2, ((0xE1 + 2 * k) << 24) | 0x800000u | (g << 12) | b);
}
inline void ConstantChoice(uint32_t stage, uint32_t shift, uint32_t v) {
    const uint32_t reg = (stage >> 1) + 9;
    shift += (stage & 1) * 10;
    Reg(reg, (R32(kRegs + 8 * reg) & ~(0x1Fu << shift)) | (v << shift));
}
inline void ChooseColour(uint32_t stage, uint32_t v) { ConstantChoice(stage, 4, v); }
inline void ChooseAlpha(uint32_t stage, uint32_t v) { ConstantChoice(stage, 9, v); }
inline uint32_t Eighth(uint32_t alpha) { return R32(P3(0x80586678u) + 4 * (alpha >> 5)); }
inline void AlphaTest() { // 8036FC7C with "always"
    const uint32_t always = R32(P3(0x8066FE80u));
    if (R32(kD + 0x134) == always) return;
    GX__SetAlphaCompare_80172088(7, 0, 1, 7, 0);
    W32(kD + 0x134, always);
    GX__SetZCompLoc_80172858(1);
}
inline void Depth(uint32_t how, uint32_t test, uint32_t func, uint32_t write) { // 80349370
    const uint32_t f = R16(how + 6);
    if (f & 0x2203) {
        if (f & 1) func = 7;
        if (f & 0x200) func = f & 8 ? 6 : 2;
        if (f & 2) write = 0; else if (f & 0x2000) write = 1;
    }
    const uint32_t v = ((func << 2) | test | (write << 1)) & 0xFF;
    if (R8(kD + 0x87) == v) return;
    W8(kD + 0x87, v);
    GX__SetZMode_80172824(test, func, write);
}
void Blend(CpuContext* ctx, uint32_t v) {
    const uint32_t old = R32(kRegs), now = (old & 0xFF00001Cu) | v;
    if (now == old) return;
    if (R8(kD + 0x88) != 0 && (old & 0x8E3) != (now & 0x8E3)) { ctx->gpr[3] = now; InvokeIndirectCpu(P3(0x80370090u), ctx); }
    Reg(0, now);
}
inline void AlphaWrite(uint32_t on) { Reg(0, (R32(kRegs) & ~0x10u) | (on ? 0x10 : 0)); } // 8036E134
inline void FixedAlpha(uint32_t on, uint32_t alpha) { // 8036FC0C
    if (!on) {
        if (R8(kD + 0x14C) == 0) return;
        W8(kD + 0x14C, 0);
        GX__SetDstAlpha_8017295c(0, 0);
        return;
    }
    if (R8(kD + 0x14C) != 0 && R8(kD + 0x14D) == alpha) return;
    W8(kD + 0x14D, alpha); W8(kD + 0x14C, 1);
    GX__SetDstAlpha_8017295c(on & 0xFF, alpha);
}
// What a kind of drawing pass does to the picture's alpha: three bytes each (writes it, writes a fixed one, which)
inline bool Current(uint32_t pass) { return R32(P3(0x8066B958u)) == pass; }
inline void PassKeep(uint32_t pass) { // 803EB0D0
    const uint32_t at = kPasses + 3 * pass;
    if (R8(at) == 0) return;
    W8(at, 0);
    if (Current(pass)) AlphaWrite(0);
}
inline void PassFixed(uint32_t pass, uint32_t alpha) { // 803EB04C
    const uint32_t at = kPasses + 3 * pass;
    W8(at + 1, 1); W8(at + 2, alpha);
    if (Current(pass)) { FixedAlpha(1, alpha); if (R8(at) == 0) AlphaWrite(1); }
    W8(at, 1);
}
inline void PassWrite(uint32_t pass) { // 803EAFC8
    const uint32_t at = kPasses + 3 * pass;
    W8(at + 1, 0);
    if (Current(pass)) { FixedAlpha(0, 0); if (R8(at) == 0) AlphaWrite(1); }
    W8(at, 1);
}
inline void PassSave(uint32_t pass, uint32_t to) { const uint32_t at = kPasses + 3 * pass; for (uint32_t i = 0; i < 3; ++i) W8(to + i, R8(at + i)); if (R8(to + 4) == 0) W8(to + 4, 1); }
inline void PassRestore(uint32_t pass, uint32_t from) { // 803EB124
    if (R8(from + 4) == 0) return;
    const uint32_t at = kPasses + 3 * pass;
    if (Current(pass)) { if (R8(from) != R8(at)) AlphaWrite(R8(from)); FixedAlpha(R8(from + 1), R8(from + 2)); }
    for (uint32_t i = 0; i < 3; ++i) W8(at + i, R8(from + i));
    W8(from + 4, 0);
}
void Flush(CpuContext* ctx) { // 8036F4D0
    uint32_t f = R8(kD + 0x81);
    if (f & 0x41) {
        if (f & 1) {
            const uint32_t used = R32(kD + 0x8C) & R32(kD + 0x90), channels = used & 0xAAAAAAAAu ? 2 : used != 0;
            if (R8(kD + 0x82) != channels) { GX__SetNumChans_8017054c(channels); W8(kD + 0x82, channels); f |= 0x80; W8(kD + 0x81, f); }
        }
        if (R8(kD + 0x84) + R8(kD + 0x82) == 0) W8(kD + 0x84, 1);
        const uint32_t coords = R8(kD + 0x84);
        if (R8(kD + 0x83) != coords) { W8(kD + 0x83, coords); GX__SetNumTexGens_8016e5a4(coords); }
    }
    if (f & 0x1E) {
        for (uint32_t i = 0; i < 4; ++i) {
            if (!(f & (2u << i))) continue;
            f |= 0x80; W8(kD + 0x81, f);
            const uint32_t c = R16(kD + 0x5E + 2 * i), on = c & 1, lights = (c >> 3) & 0xFF;
            GX__SetChanCtrl_80170570(i, on, (c >> 1) & 1, (c >> 2) & 1, lights, (c >> 11) & 3, (c >> 13) & 3);
            W8(kD + 0x66 + i, on ? R8(P3(0x805CF090u) + lights) : 0);
            W16(kD + 0x56 + 2 * i, static_cast<int32_t>(R16(kD + 0x5E + 2 * i)));
        }
    }
    if (f & 0x20) {
        uint8_t out[5 * 64];
        uint32_t n = 0;
        for (uint32_t at = R32(kD + 0x698); at != 0; at = R32(at + 4)) {
            out[n] = 0x61; std::memcpy(out + n + 1, MKW_FLAT_GUEST_BASE + at, 4); n += 5;
            if (n == sizeof(out)) { GX_HLE_FIFO_WriteBurst(out, n); n = 0; }
        }
        if (n) GX_HLE_FIFO_WriteBurst(out, n);
        W16(R32(kGx) + 2, 0);
        W32(kD + 0x698, 0); W32(kD + 0x490, 0); W32(kD + 0x494, 0);
        ctx->gpr[3] = R32(kRegs);
        InvokeIndirectCpu(P3(0x804D201Cu), ctx);
    }
    if (f & 0x80) {
        const uint32_t channels = R8(kD + 0x82);
        auto lit = [&](uint32_t i) { return R8(kD + 0x66 + i); };
        if (channels == 0) W8(kD + 0x80, 0);
        else if (channels <= 2) W8(kD + 0x80, (channels == 1 ? lit(0) + lit(2) : lit(0) + lit(1) + lit(2) + lit(3)) > 8);
    }
    W8(kD + 0x81, 0);
}

struct Stages { // the game's record on its stack while a material is set up
    CpuContext* ctx; uint32_t at; // `at`: where the game keeps it
    uint32_t stage = 0, coord = 0, normals = 0x1E, posts = 0x40, coords = 0, maps = 0, last = 0xFF, sampled = 0, k = 0, alphaKept = 0, alphaUsed = 0;
    uint32_t material = 0, index = 0, textures = 0; // the model's materials, which one, its textures
    uint32_t line = 0, bits = 0, word = 0;
    Stages(CpuContext* c, uint32_t a) : ctx(c), at(a) {}
    void Of(uint32_t m, uint32_t i, uint32_t t) { material = m; index = i; textures = t; line = R32(m + 0x10) + 0x3C * i; word = R32(line + 0x10); bits = word >> 3; }
    void Load() {
        stage = R32(at); coord = R32(at + 4); normals = R32(at + 8); posts = R32(at + 0xC); coords = R32(at + 0x10); maps = R32(at + 0x14); last = R32(at + 0x18); sampled = R32(at + 0x1C);
        k = R8(at + 0x20); alphaKept = R8(at + 0x21); alphaUsed = R8(at + 0x22);
    }
    void Store() const {
        W32(at, stage); W32(at + 4, coord); W32(at + 8, normals); W32(at + 0xC, posts); W32(at + 0x10, coords); W32(at + 0x14, maps); W32(at + 0x18, last); W32(at + 0x1C, sampled);
        W8(at + 0x20, k); W8(at + 0x21, alphaKept); W8(at + 0x22, alphaUsed);
    }
    uint32_t TextureWord(uint32_t field) const { return R32(R32(material + 8) + 15 * R16(line + field) + 8); }
    void NextConstant() { k = (k + 1) & 0xFF; }
    void Count() { // 8034E54C
        const uint32_t row = R32(textures + 0xC) + 0x1E * index, n = R16(row + 4) >> 1, first = R32(textures + 0x14) + 8 * R16(row + 2);
        uint32_t i = 0;
        for (; i < n; ++i) {
            const int32_t source = RS16(first + 8 * i + 4);
            if (source == -1) break;
            const uint32_t s = static_cast<uint32_t>(source);
            Coord(i, ((s << 4) & 0x1F0) | 1 | 0x1E8000 | 0x2800, 1, s, 0x3C, 0, 0x7D);
        }
        coord = i;
        for (i = 0; i < n && RS16(first + 8 * i) != -1; ++i) {}
        coords = i;
    }
    void Scale(uint32_t s, uint32_t v) { // 80343B78
        v &= 3;
        if (v == 3) return;
        Env(s + 16, 0xFFFFFFF0u, (v + 1) << 2);
        Scaled(s);
    }
    static void Scaled(uint32_t s) {
        const uint32_t mask = R32(kScaled), bit = s < 32 ? 1u << s : 0;
        if (mask & bit) return;
        W32(kScaled, mask | bit);
        const uint32_t n = R32(kScaled + 4);
        W32(kScaled + 8 + 4 * n, s); W32(kScaled + 4, n + 1);
    }
    void Sample(uint32_t slot, uint32_t colour) { // 80343F1C
        const uint32_t entry = R32(textures + 0x14) + 8 * R16(R32(textures + 0xC) + 0x1E * index + 2 * slot + 6);
        const uint32_t map = static_cast<uint32_t>(RS16(entry + 2)), texture = R32(material + 8) + 15 * R16(line + 2 * slot + 0x16), w = R32(texture + 8);
        uint32_t c;
        if ((w >> 15) & 0xFF) { // moving
            const uint32_t moves = R32(texture + 0xB), kind = R16(moves), way = R16(moves + 2);
            const uint32_t was = R32(moves + 4);
            const bool forced = g_benchReflect && kind != 3 && (way == 1 || way == 3);
            if (forced) { W32(moves + 4, 0); ++g_benchForced; }
            ctx->gpr[3] = moves + 4; ctx->gpr[4] = normals; ctx->gpr[5] = posts;
            InvokeIndirectCpu(P3(0x80343814u), ctx);
            if (kind == 3) {
                Coord(coord, ((posts - 0x40) << 15) & 0x1F8000, 0, 0, 0, 0, posts);
                posts += 3;
            } else {
                const uint32_t source = kind == 2 ? ((w >> 23) & 15) + 4 : kind == 0 ? 0 : kind == 1 ? 1 : 4;
                const uint32_t key = (source << 4) & 0x1F0, third = ((normals / 3) << 9) & 0x3E00, post = ((posts - 0x40) << 15) & 0x1F8000;
                if (way == 0) Coord(coord, key | 0x1EA800, 0, source, 0x3C, 0, 0x7D);
                else if (way == 1) { Coord(coord, key | 0x1E8000 | third, 0, source, normals, 0, 0x7D); normals += 3; }
                else if (way == 2) { Coord(coord, key | 0x6800 | post, 0, source, 0x3C, 1, posts); posts += 3; }
                else if (way == 3) { Coord(coord, key | 0x4000 | post | third, 0, source, normals, 1, posts); normals += 3; posts += 3; }
            }
            const uint32_t what = R32(moves + 4);
            NoteReflection(coord, what == 0 && kind != 3 && (way == 1 || way == 3), normals - 3, what == 1 || (what == 0 && (kind == 3 || !(way == 1 || way == 3))));
            if (forced) W32(moves + 4, was);
            c = coord++;
        } else c = static_cast<uint32_t>(RS16(entry + 6));
        Order(stage, c, map, colour);
        if (stage < 32) sampled |= 1u << stage;
    }
    uint32_t First(uint32_t keep) { // 803447A0
        const bool lightmap = bits & 1;
        if (!lightmap && ((word >> 15) & 0x2C) != 4) return 0;
        const uint32_t r13 = ctx->gpr[13], colour = R32(line + 0x38);
        if (R32(r13 - S3(0x2448)) != colour) {
            W32(r13 - S3(0x2448), colour);
            const Frame frame(ctx, 0x30);
            for (uint32_t i = 0; i < 4; ++i) W8(ctx->gpr[1] + 0xC + i, R8(r13 - S3(0x2448) + i) * R8(r13 - S3(0x244C) + i) / 255);
            GX__SetTevColor_80171e10(2, ctx->gpr[1] + 0xC);
        }
        const uint32_t s = stage;
        if (lightmap) {
            ColourIn(s, 0xF84A); ColourOp(s, 0x48);
            if (keep) { AlphaIn(s, 0xFFE0); ChooseAlpha(s, 0); AlphaOp(s, 8); }
            else if (!(bits & 2)) { alphaKept = 1; alphaUsed = 1; AlphaIn(s, 0xFFF0); AlphaOp(s, 8); }
            else {
                alphaKept = 1;
                const uint32_t a = R8(line + 0x2F);
                AlphaOp(s, 8);
                if (a == 0) AlphaIn(s, 0xFFD0);
                else if (a == 0xFF) AlphaIn(s, 0xF150);
                else {
                    const uint32_t rest = line & 0xFF; // the game leaves the colour unset
                    ConstantColour(k, rest, rest, rest, (a | 0x1F) * R8(r13 - S3(0x244C) + 3) / 255 & 0xFF);
                    ChooseAlpha(s, k + 0x1C);
                    NextConstant();
                    AlphaIn(s, 0xF350);
                }
                alphaUsed = 1;
            }
            Sample(0, 4);
        } else {
            ColourOp(s, 0x48); AlphaOp(s, 8); ColourIn(s, 0xF4EA);
            AlphaIn(s, keep ? 0xFFE0 : 0xFFF0);
            ChooseColour(s, 5); ChooseAlpha(s, 0);
            Order(s, 0xFF, 0xFF, 4);
            alphaUsed = 1;
        }
        ++stage;
        return 1;
    }
    uint32_t Second(uint32_t first) { // 80344C44
        if (!first || !(bits & 2)) return 0;
        Scale(stage, TextureWord(0x18) >> 27);
        Plain(stage);
        ColourIn(stage, 0xFFF0); AlphaIn(stage, 0xE270);
        Sample(1, 0xFF);
        ++stage;
        return 1;
    }
    uint32_t Opacity(uint32_t first) { // 80344D3C
        if (!first) { alphaKept = 1; return 0; }
        const bool wanted = alphaKept == 0;
        uint32_t done = 0;
        if (bits & 0x200) {
            Scale(stage, TextureWord(0x28) >> 27);
            Plain(stage);
            ColourIn(stage, 0xFFF0);
            const uint32_t colour = alphaUsed ? 0xFF : 4;
            AlphaIn(stage, 0xE270);
            Sample(9, colour);
            ++stage; done = 1;
        }
        if (!wanted) return done;
        const uint32_t a = R8(line + 0x2F);
        if (a != 0xFF) {
            Plain(stage);
            ColourIn(stage, 0xFFF0);
            if (a == 0) { AlphaIn(stage, 0xFFF0); Order(stage, 0xFF, 0xFF, 0xFF); }
            else {
                const uint32_t from = alphaUsed ? 0 : 5;
                ChooseAlpha(stage, Eighth(a));
                AlphaIn(stage, (from << 10) | 0xE370);
                Order(stage, 0xFF, 0xFF, from ? 0xFF : 4);
                alphaUsed = 1;
            }
            ++stage; done = 1;
        }
        alphaKept = 1;
        return done;
    }
    bool AlphaFromColour() { AlphaIn(stage, ((alphaUsed ? 0u : 5u) << 4) | 0xFF80); const bool fresh = alphaUsed == 0; alphaUsed = 1; return fresh; }
    void Base(uint32_t faded, uint32_t alpha, uint32_t first) { // 80345200
        bool fresh = false;
        ColourIn(stage, ((first ? 2u : 10u) << 8) | 0xF08F);
        ColourOp(stage, first ? 0x18 : 8);
        if (!faded) fresh = AlphaFromColour();
        else if (alpha == 0xFF) AlphaIn(stage, 0xFFC0);
        else {
            ConstantColour(k, at & 0xFF, 0, 0, alpha & 0xFF); // the game leaves the colour unset
            ChooseAlpha(stage, k + 0x1C);
            AlphaIn(stage, 0xF370);
            NextConstant();
        }
        AlphaOp(stage, 8);
        Sample(2, fresh || !first ? 4 : 0xFF);
        ++stage;
    }
    void BaseColour(uint32_t faded, uint32_t alpha, uint32_t first) { // 803468F4
        bool fresh = false;
        ConstantColour(k, R8(line + 0x34), R8(line + 0x35), R8(line + 0x36), alpha & 0xFF);
        ChooseColour(stage, k + 0xC);
        ColourIn(stage, ((first ? 2u : 10u) << 8) | 0xF0EF);
        ColourOp(stage, 0x18);
        if (faded) { ChooseAlpha(stage, k + 0x1C); AlphaIn(stage, 0xFFE0); }
        else fresh = AlphaFromColour();
        AlphaOp(stage, 8);
        Order(stage, 0xFF, 0xFF, fresh || !first ? 4 : 0xFF);
        NextConstant();
        ++stage;
    }
    uint32_t Cutout() { // 80346384
        if (!(bits & 8)) return 0;
        const uint32_t w = TextureWord(0x1C);
        AlphaIn(stage, w >> 27 & 0x10 ? 0x1E70 : 0xE270);
        ColourIn(stage, 0xFFF0);
        Plain(stage);
        Sample(3, 0xFF);
        Scale(stage, w >> 27);
        ++stage;
        return 1;
    }
    uint32_t SpecularAlpha() { // 80346650
        if (!((word >> 15) & 0x400) || !(bits & 0x40)) return 0;
        ColourIn(stage, 0xFFF0); AlphaIn(stage, 0xE270);
        Plain(stage);
        Sample(6, 0xFF);
        Env(stage + 16, 0xFFFFFFF0u, 4);
        Scaled(stage);
        ++stage;
        return 1;
    }
    uint32_t Specular(uint32_t source, uint32_t first) { // 803481FC
        if (!(bits & 0x40) || ((word >> 15) & 0x400)) return 0;
        uint32_t from = 0xC;
        if (bits & 0x1A0) {
            const uint32_t c = (first ? 2u : 10u) << 8;
            ColourOp(stage, 0xC8); AlphaOp(stage, 0xC8);
            if (bits & 0x20) { ColourIn(stage, 0xFFF8); AlphaIn(stage, 0xFFF0); Sample(5, 0xFF); }
            else if (bits & 0x80) { ColourIn(stage, c | 0xF08F); AlphaIn(stage, 0xFFF0); Sample(7, first ? 0xFF : 4); }
            else { ColourIn(stage, c | 0xF098); AlphaIn(stage, 0xFFF0); Sample(8, first ? 0xFF : 4); }
            ++stage;
            from = 6;
        }
        ColourIn(stage, 0xF800 | source | (from << 4)); AlphaIn(stage, 0xFF80);
        Plain(stage);
        Sample(6, 0xFF);
        ++stage;
        return 1;
    }
    void Constant(uint32_t a) { // 80346D50
        ColourIn(stage, 0xFFF0);
        ChooseAlpha(stage, Eighth(a));
        AlphaIn(stage, 0xDF80);
        Alone();
    }
    void Alone() {
        Plain(stage);
        uint32_t none = 0xFF;
#if !defined(__SWITCH__)
        if (g_fault) none = 4;
#endif
        Order(stage, 0xFF, 0xFF, none);
        ++stage;
    }
    uint32_t Glow(uint32_t how) { // 803475F4
        const uint32_t a = R8(line + 0x30);
        if (!(bits & 0x10)) { if (a == 0) return 0; Constant(a); return 1; }
        const uint32_t w = TextureWord(0x1E);
        if ((w >> 27 & 8) && (R16(how + 6) & 0x4000)) {
            const uint32_t c = R32(P3(0x8066FEB4u));
            ConstantColour(k, c >> 24, c >> 16 & 0xFF, c >> 8 & 0xFF, c & 0xFF);
            NextConstant();
            ChooseColour(stage, k - 1 + 0xC);
        } else ChooseColour(stage, 0);
        ColourIn(stage, 0xFE80);
        Plain(stage);
        Sample(4, 0xFF);
        if (w >> 27 & 4) {
            Scale(stage, w >> 27);
            ChooseAlpha(stage, Eighth(R8(line + 0x31)));
            AlphaIn(stage, 0xF300);
            ++stage;
            if (a) Constant(a);
        } else {
            if (a) { ChooseAlpha(stage, Eighth(a)); AlphaIn(stage, 0xDF80); } else AlphaIn(stage, 0xFF80);
            ++stage;
        }
        return 1;
    }
    uint32_t Hidden() { // 803474FC
        if (!(bits & 0x400)) return 0;
        ColourIn(stage, 0xFFF0);
        Plain(stage);
        Sample(10, 0xFF);
        Scale(stage, TextureWord(0x2A) >> 27);
        AlphaIn(stage, 0x9F80);
        ++stage;
        return 1;
    }
    void SecondGlow(uint32_t how) { // 80347FE8
        const uint32_t kind = R8(how + 4);
        if (kind == 2 || kind == 0) { ChooseColour(stage, 0); ChooseAlpha(stage, 0); }
        else {
            ConstantColour(k, R8(how + 0x10), R8(how + 0x11), R8(how + 0x12), R8(how + 0x13));
            ChooseColour(stage, k + 0xC); ChooseAlpha(stage, k + 0x1C);
            NextConstant();
        }
        ColourIn(stage, 0xFE8F); AlphaIn(stage, 0xFFE0);
        Plain(stage);
        Sample(4, 0xFF);
        ++stage;
    }
    void Tint(uint32_t c, bool colour, bool alpha, uint32_t in, uint32_t alphaIn) {
        ConstantColour(k, c >> 24, c >> 16 & 0xFF, c >> 8 & 0xFF, c & 0xFF);
        if (colour) ChooseColour(stage, k + 0xC);
        if (alpha) ChooseAlpha(stage, k + 0x1C);
        NextConstant();
        ColourIn(stage, in); AlphaIn(stage, alphaIn);
        Alone();
    }
    void Fade(uint32_t a) { // 803473B8
        ConstantColour(k, 0, 0, 0, a);
        ChooseAlpha(stage, k + 0x1C);
        ColourIn(stage, 0xFFF0); AlphaIn(stage, 0xF870);
        Alone();
    }
    void Theirs(uint32_t f, uint32_t colour) { // a rare step of the game's, with a colour
        Store();
        const Frame frame(ctx, 0x20);
        W32(ctx->gpr[1] + 8, colour);
        ctx->gpr[3] = at; ctx->gpr[4] = ctx->gpr[1] + 8;
        InvokeIndirectCpu(f, ctx);
        Load();
    }
    void Finish() { // 80343AAC
        const uint32_t f = R32(P3(0x8066B8A4u));
        if (f != P3(0x80343AACu)) { Store(); ctx->gpr[3] = at; ctx->gpr[12] = f; InvokeIndirectCpu(f, ctx); return; }
        const uint32_t stages = stage & 0xFF;
        if (R8(kD + 0x85) != stages) {
            const uint32_t gx = R32(kGx);
            W32(gx + 0x5FC, R32(gx + 0x5FC) | 1);
            W8(kD + 0x85, stages);
            W8(kD + 0x81, R8(kD + 0x81) | 1);
            W32(kD + 0x90, (2 * stages < 32 ? 1u << (2 * stages) : 0u) - 1);
            GX__SetNumTevStages_801722a8(stages);
        }
        W8(kD + 0x84, coord);
        W8(kD + 0x81, (R8(kD + 0x81) & ~0x40u) | ((coord & 0xFF) != R8(kD + 0x83) ? 0x40 : 0));
        const uint32_t indirect = maps & 0xFF;
        if (R8(kD + 0x86) != indirect) { W8(kD + 0x86, indirect); GX__SetNumIndStages_80171b38(indirect); }
    }
};
void Leftovers(CpuContext* ctx) { // 80343898: what the material before switched on
    const uint32_t single = R32(P3(0x8066B894u));
    auto noIndirect = [] { if (R8(kD + 0x86) != 0) { W8(kD + 0x86, 0); GX__SetNumIndStages_80171b38(0); } };
    auto direct = [](uint32_t s) { if (R32(kD + 0x94 + 8 * s) != 0) { W32(kD + 0x94 + 8 * s, 0); GX__SetTevDirect_80171b58(s); } };
    if (single != ~0u) { noIndirect(); direct(single); W32(P3(0x8066B894u), ~0u); }
    if (R32(kScaled) != 0) {
        W32(kScaled, 0);
        for (int32_t i = 0; i < static_cast<int32_t>(R32(kScaled + 4)); ++i) Env(R32(kScaled + 8 + 4 * i) + 16, 0xFFFFFFF0u, 0);
        W32(kScaled + 4, 0);
    }
    constexpr uint32_t kBent = P3(0x805CE360u);
    if (R32(kBent) != 0) {
        W32(kBent, 0);
        for (int32_t i = 0; i < static_cast<int32_t>(R32(kBent + 4)); ++i) direct(R32(kBent + 8 + 4 * i));
        W32(kBent + 4, 0);
        noIndirect();
    }
    if (R8(P3(0x8066FE05u)) != 0) { AlphaTest(); W8(P3(0x8066FE05u), 0); }
    PassRestore(0, P3(0x805CE3B8u)); PassRestore(3, P3(0x805CE3D0u)); PassRestore(2, P3(0x805CE3E8u));
    (void)ctx;
}
constexpr uint32_t kPass2 = P3(0x805CE3E8u);
inline bool MaterialsOn() { return g_objects == 0 && Setting() == 8 ? g_turn : DrawingOn(); }
uint32_t Solid(CpuContext* ctx, uint32_t material, uint32_t surface, uint32_t index, uint32_t how, uint32_t textures) { // 8034AA3C
    const Frame frame(ctx, 0x70);
    Stages s(ctx, ctx->gpr[1] + 0x20);
    PassWrite(0);
    s.Of(material, index, textures);
    if ((s.word >> 15) & 0x4000) { PassSave(2, kPass2); PassFixed(2, 0); }
    s.Count();
    const uint32_t first = s.First(0);
    s.Second(first);
    s.Opacity(first);
    if (s.bits & 4) s.Base(0, 0xFF, first); else s.BaseColour(0, 0xFF, first);
    s.Specular(0, first);
    s.Glow(how);
    s.Hidden();
    const uint32_t colour = R32(how + 0x10);
    switch (R8(how + 4)) {
    case 1: case 10: if (colour != ~0u) s.Tint(colour, true, true, 0xF0EF, 0xE370); break; // 80348A54
    case 2: if (colour != 0) s.Tint(colour, true, true, 0xFCE0, 0xDF80); break; // 80348628
    case 4: s.Tint(colour, true, true, 0xFE0F, 0xF870); break; // 80346E50
    case 5: s.Theirs(P3(0x80348D2Cu), colour); break;
    case 6: s.Theirs(P3(0x80348D2Cu), (R32(P3(0x80674F50u)) & ~0xFFu) | (colour & 0xFF)); break;
    case 7: s.Fade(((colour & 0xFF) - 0x80) << 1 & 0xFE); break;
    case 8: s.Theirs(P3(0x80346FD4u), colour); break;
    default: break;
    }
    Depth(how, 1, 3, 1);
    AlphaTest();
    Blend(ctx, 0x101);
    s.Finish();
    if (!(R16(how + 6) & 0x1000)) DrawList(ctx, surface, nullptr);
    return 1;
}
uint32_t Clear(CpuContext* ctx, uint32_t material, uint32_t surface, uint32_t index, uint32_t alpha, uint32_t how, uint32_t textures) { // 80349438
    const Frame frame(ctx, 0x60);
    Stages s(ctx, ctx->gpr[1] + 0x14);
    s.Of(material, index, textures);
    if ((s.word >> 15) & 0x4000) { PassSave(2, kPass2); PassKeep(2); }
    s.Count();
    const uint32_t first = s.First(1);
    if (s.bits & 4) s.Base(1, alpha, first); else s.BaseColour(1, alpha, first);
    s.Cutout();
    s.SpecularAlpha();
    s.Specular(0, first);
    const uint32_t colour = R32(how + 0x10);
    switch (R8(how + 4)) {
    case 2: if (colour & ~0xFFu) s.Tint(colour, true, false, 0xFCE0, 0xFF80); break; // 803484DC
    case 1: case 4: case 10: if ((colour & ~0xFFu) != 0xFFFFFF00u) s.Tint(colour, true, false, 0xF0EF, 0xFF80); break; // 80348900
    case 8: s.Theirs(P3(0x80346FD4u), colour); break;
    default: break;
    }
    Depth(how, 1, 3, 0);
    AlphaTest();
    Blend(ctx, 0x4A1);
    s.Finish();
    PassKeep(0);
    if (!(R16(how + 6) & 0x1000)) DrawList(ctx, surface, nullptr);
    return 1;
}
uint32_t ClearGlow(CpuContext* ctx, uint32_t material, uint32_t surface, uint32_t index, uint32_t alpha, uint32_t how, uint32_t textures) { // 80349F00
    const Frame frame(ctx, 0x50);
    const uint32_t passes = Clear(ctx, material, surface, index, alpha, how, textures);
    if (R16(how + 6) & 0x1800) return passes;
    Stages s(ctx, ctx->gpr[1] + 0xC);
    s.Of(material, index, textures);
    if ((s.word >> 15) & 0x4000) { PassSave(2, kPass2); PassKeep(2); }
    s.Count();
    s.SecondGlow(how);
    Depth(how, 1, 3, 0);
    AlphaTest();
    Blend(ctx, 0x421);
    s.Finish();
    DrawList(ctx, surface, nullptr);
    return passes + 1;
}
bool TestStep([[maybe_unused]] const char* name, [[maybe_unused]] CpuContext* ctx, [[maybe_unused]] uint32_t self, [[maybe_unused]] uint32_t more) {
#if !defined(__SWITCH__)
    static uint32_t calls[16];
    static const uint32_t every = [] { const char* v = std::getenv("PRIME_MATERIAL"); return v ? static_cast<uint32_t>(std::atoi(v)) : 4001u; }();
    static const bool mix = std::getenv("PRIME_MIX") != nullptr;
    for (int i = 0; mix && i < 7; ++i) BothWays(name, ctx, self, 1, calls[more & 15]);
    return BothWays(name, ctx, self, std::max(1u, every / more), calls[more & 15]);
#else
    return false;
#endif
}
} // namespace
extern "C" bool Prime3_Solid(CpuContext* ctx, uint32_t self) {
    if (TestStep("m:solid", ctx, self, 9)) return true;
    if (!MaterialsOn()) return false;
    const auto& r = ctx->gpr;
    ctx->gpr[3] = Solid(ctx, r[3], R32(r[4]), r[5], r[6], r[7]);
    return true;
}
extern "C" bool Prime3_Clear(CpuContext* ctx, uint32_t self) {
    if (TestStep("m:clear", ctx, self, 10)) return true;
    if (!MaterialsOn()) return false;
    const auto& r = ctx->gpr;
    ctx->gpr[3] = Clear(ctx, r[3], R32(r[4]), r[5], r[6], r[7], r[8]);
    return true;
}
extern "C" bool Prime3_ClearGlow(CpuContext* ctx, uint32_t self) {
    if (TestStep("m:clearglow", ctx, self, 11)) return true;
    if (!MaterialsOn()) return false;
    const auto& r = ctx->gpr;
    ctx->gpr[3] = ClearGlow(ctx, r[3], R32(r[4]), r[5], r[6], r[7], r[8]);
    return true;
}
extern "C" bool Prime3_Leftovers(CpuContext* ctx, uint32_t self) {
    if (TestStep("m:leftovers", ctx, self, 8)) return true;
    if (!MaterialsOn()) return false;
    Leftovers(ctx);
    return true;
}
extern "C" bool Prime3_Flush(CpuContext* ctx, uint32_t self) {
    if (TestStep("m:flush", ctx, self, 7)) return true;
    if (!MaterialsOn()) return false;
    Flush(ctx);
    return true;
}
extern "C" bool Prime3_Textures(CpuContext* ctx, uint32_t) { // 8034E3D4; its result is not used
    const uint32_t textures = ctx->gpr[3], material = ctx->gpr[4];
    if (!MaterialsOn() || !(R16(R32(textures + 0xC) + 0x1E * material + 4) & 1)) return false;
    Textures(ctx, textures - 0x30, material);
    return true;
}
// The single steps, for the shader kinds that stay the game's.
extern "C" bool Prime3_Step(CpuContext* ctx, uint32_t self) {
    if (TestStep("m:step", ctx, self, 6)) return true;
    if (!MaterialsOn()) return false;
    const auto r = ctx->gpr;
    Stages s(ctx, r[3]);
    s.Load();
    uint32_t result = r[3];
    switch (self) {
    case P3(0x803447A0u): s.Of(r[5], r[6], r[7]); result = s.First(r[4]); break;
    case P3(0x80344C44u): s.Of(r[5], r[6], r[7]); result = s.Second(r[4]); break;
    case P3(0x80344D3Cu): s.Of(r[5], r[6], r[7]); result = s.Opacity(r[4]); break;
    case P3(0x80345200u): s.Of(r[7], r[8], r[9]); s.Base(r[4], r[5], r[6]); break;
    case P3(0x80346384u): s.Of(r[4], r[5], r[6]); result = s.Cutout(); break;
    case P3(0x803481FCu): s.Of(r[6], r[7], r[8]); result = s.Specular(r[4], r[5]); break;
    case P3(0x803475F4u): s.Of(r[4], r[5], r[7]); result = s.Glow(r[6]); break;
    case P3(0x803474FCu): s.Of(r[4], r[5], r[6]); result = s.Hidden(); break;
    case P3(0x80343F1Cu): s.Of(r[4], r[5], r[7]); s.Sample(r[6], r[8]); break;
    default: return false;
    }
    s.Store();
    ctx->gpr[3] = result;
    return true;
}

extern "C" bool Prime3_WalkObjects(CpuContext* ctx, uint32_t self) {
    static uint32_t calls = 0;
    if (BothWays("objects", ctx, self, 5, calls)) return true;
    return ObjectsOn() && WalkObjects(ctx);
}
extern "C" bool Prime3_TouchObjects(CpuContext* ctx, uint32_t self) {
    static uint32_t calls = 0;
    if (BothWays("touch", ctx, self, 10, calls)) return true;
    return ObjectsOn() && TouchObjects(ctx);
}
extern "C" bool Prime3_Near(CpuContext* ctx, uint32_t self) {
    static uint32_t calls = 0;
    if (BothWays("near", ctx, self, 200, calls)) return true;
    if (!ObjectsOn()) return false;
    ctx->gpr[3] = Near(ctx, ctx->gpr[3], ctx->gpr[4], ctx->gpr[5], ctx->gpr[6]);
    return true;
}

// The walk over all objects (entries of 8 bytes: object +4, next +8): fetches the one four further on early; its flags at +0x38 are the
// first thing the game reads and mostly not in the cache. Changes nothing.
extern "C" void Prime3_Ahead(uint32_t list, uint32_t at) {
    if (Mode() == 0) return;
    int32_t id = static_cast<int16_t>(at);
    for (int i = 0; i < 4; ++i) {
        if (id < 0 || id >= 2048) return;
        id = RS16(list + 8 * static_cast<uint32_t>(id) + 8);
    }
    if (id < 0 || id >= 2048) return;
    const uint32_t object = R32(list + 8 * static_cast<uint32_t>(id) + 4);
    if (object) { Fetch(object); Fetch(object + 0x38); }
}

// The level's surfaces to draw (4 bytes each: surface, key). The game goes from the model's table to the surface and from there to its
// list of triangles, a wait for the memory at each; all three are fetched some entries ahead, and the surface's
// line in the table of materials (8034F01C looks there first). Changes nothing.
extern "C" void Prime3_Surfaces(uint32_t at, uint32_t end, uint32_t model, uint32_t materials) {
    if (Mode() == 0) return;
    const uint32_t table = R32(model + 0x70);
    auto slot = [&](uint32_t ahead) { return table + 4 * static_cast<uint32_t>(static_cast<uint16_t>(RS16(at + 4 * ahead))); };
    const uint32_t left = (end - at) / 4;
    if (left > 8) Fetch(slot(8));
    if (left > 5) Fetch(R32(slot(5)) + 8);
    if (left > 3) Fetch(R32(materials + 0x28) + 0x3C * R32(R32(slot(3)) + 0xC) + 0x10);
    if (left > 2) { const uint32_t s = R32(slot(2)); if (s) Fetch(s + ((R32(s + 0x1C) + 0x4F) & ~31u)); }
}

// ---- Copies of one small model (the loop of 8036090C, CElementGen::RenderModels): the ice spikes of the Rundas fight are up to 660 copies   ----
// ---- of one model, each drawn with three materials. The game sets everything up again for every copy, though only the matrices differ.     ----
// ---- Here the loop only collects the copies' places; after it the game's own code draws the model once, and every list of triangles it      ----
// ---- calls is drawn for all copies (GX__CallDisplayList, AuroraRow). First all copies with one material, then all with the next.          ----
// perf.cfg `rows` (PC: PRIME_ROWS): 1 on (default), 0 off, 3 by turns of 60 pictures. PC: PRIME_ROWS_CHECK=1 compares (command_processor.cpp).
struct AuroraRow;
extern "C" {
AuroraRow* AuroraRowCreate(uint32_t count);
float* AuroraRowData(AuroraRow* row);
void AuroraRowRelease(AuroraRow* row);
}
extern AuroraRow* g_gxRow; // gx/gx_dl.cpp
extern uint32_t g_gxRowCoords, g_gxRowSlots[8];
namespace {
constexpr uint32_t kModelMatrix = P3(0x805CFDD0u), kViewMatrix = P3(0x805CFDA0u), kChipView = P3(0x805D0250u);
uint32_t g_rowPicture = 0;
int RowMode() {
#if defined(__SWITCH__)
    static const int mode = [] { const int v = kartpad_opt("rows", 1); std::fprintf(stderr, "[rows] copies of small models together: %s\n", v == 0 ? "off" : v == 3 ? "by turns" : "on"); return v; }();
#else
    static const int mode = [] { const char* v = std::getenv("PRIME_ROWS"); return v ? std::atoi(v) : 1; }();
#endif
    return mode;
}
bool RowsOn() { return DrawingOn() && MaterialsOn() && (RowMode() == 3 ? (g_rowPicture / 60) % 2 == 1 : RowMode() != 0); }
bool RowsCheck() {
#if !defined(__SWITCH__)
    static const bool on = std::getenv("PRIME_ROWS_CHECK") != nullptr;
    return on;
#else
    return false;
#endif
}
struct CopyPlace { float m[12]; };
std::vector<CopyPlace> g_places;
uint32_t RowLeast() { // fewer copies are not worth it
#if !defined(__SWITCH__)
    static const uint32_t least = [] { const char* v = std::getenv("PRIME_ROWS_LEAST"); return v ? static_cast<uint32_t>(std::atoi(v)) : 4u; }();
    return least;
#else
    return 4;
#endif
}
bool g_rowRefused = false, g_rowStrange = false;
uint32_t g_benchModel = 0; // the bench: the model the game draws now, and those seen to reflect
std::vector<uint32_t> g_reflecting;
std::vector<uint32_t> g_strange; // models whose moving textures need more than that
void NoteReflection(uint32_t coord, bool own, uint32_t slot, bool strange) {
    if (own && g_benchModel && std::find(g_reflecting.begin(), g_reflecting.end(), g_benchModel) == g_reflecting.end()) {
        g_reflecting.push_back(g_benchModel);
        std::fprintf(stderr, "[rows] bench: model %08X reflects (number %zu)\n", g_benchModel, g_reflecting.size());
    }
    if (g_gxRow == nullptr || coord >= 8) return;
    if (own) { g_gxRowCoords |= 1u << coord; g_gxRowSlots[coord] = slot; } else g_gxRowCoords &= ~(1u << coord);
    g_rowStrange |= strange;
}
inline void ReadPlace(uint32_t a, float* m) { for (uint32_t i = 0; i < 12; ++i) m[i] = RF(a + 4 * i); }
inline void Times(const float* a, const float* b, float* out) { // 3x4
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) out[4 * r + c] = a[4 * r] * b[c] + a[4 * r + 1] * b[4 + c] + a[4 * r + 2] * b[8 + c] + (c == 3 ? a[4 * r + 3] : 0.0f);
}
// The position matrix (view times place), the normal matrix (its inverse, turned over) and the reflection matrix (80342D58) of each copy.
AuroraRow* MakeRow(const std::vector<CopyPlace>& places) {
    float view[12], camera[12], back[12] = {};
    ReadPlace(kChipView, view);
    ReadPlace(kViewMatrix, camera);
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) back[4 * r + c] = camera[4 * c + r];
    AuroraRow* row = AuroraRowCreate(static_cast<uint32_t>(places.size()));
    float* out = AuroraRowData(row);
    for (const CopyPlace& p : places) {
        Times(view, p.m, out);
        const float* m = out;
        float* n = out + 12;
        n[0] = m[5] * m[10] - m[6] * m[9]; n[1] = m[6] * m[8] - m[4] * m[10]; n[2] = m[4] * m[9] - m[5] * m[8];
        n[4] = m[2] * m[9] - m[1] * m[10]; n[5] = m[0] * m[10] - m[2] * m[8]; n[6] = m[1] * m[8] - m[0] * m[9];
        n[8] = m[1] * m[6] - m[2] * m[5]; n[9] = m[2] * m[4] - m[0] * m[6]; n[10] = m[0] * m[5] - m[1] * m[4];
        const float d = m[0] * n[0] + m[1] * n[1] + m[2] * n[2], f = d != 0.0f ? 1.0f / d : 0.0f;
        for (int i = 0; i < 12; ++i) n[i] = i % 4 == 3 ? 0.0f : n[i] * f;
        Times(back, p.m, out + 24);
        out[27] = out[31] = out[35] = 0.0f;
        out += 36;
    }
    return row;
}
inline void WritePlace(uint32_t a, const float* m) { for (uint32_t i = 0; i < 12; ++i) W32(a + 4 * i, std::bit_cast<uint32_t>(m[i])); }
// Draws the collected copies; `draw` lets the game draw one with the place that is set. False: this model cannot be drawn so.
template <class F> void DrawPlaces(CpuContext* ctx, uint32_t model, uint32_t scratch, F&& draw) {
    const auto place = [&](const CopyPlace& p) { WritePlace(scratch, p.m); ctx->gpr[3] = scratch; InvokeIndirectCpu(P3(0x803E7C40u), ctx); };
    const bool known = std::find(g_strange.begin(), g_strange.end(), model) != g_strange.end();
    const bool row = g_places.size() >= RowLeast() && !known;
    if (!row || RowsCheck()) for (const CopyPlace& p : g_places) { place(p); draw(); }
    if (row) {
        place(g_places[0]);
        g_gxRowCoords = 0;
        g_rowStrange = false;
        AuroraRow* const made = MakeRow(g_places);
        g_gxRow = made;
        draw();
        g_gxRow = nullptr;
        AuroraRowRelease(made);
        if (g_rowStrange) {
            if (g_strange.size() >= 64) g_strange.clear();
            g_strange.push_back(model);
            std::fprintf(stderr, "[rows] model %08X stays with the game\n", model);
        }
    }
    g_places.clear();
}
} // namespace
// In the loop, when the copy's place is worked out (80360F94). self: the effect, frame: the game's record on its stack.
void DrawEffectRow(CpuContext* ctx, uint32_t self, uint32_t frame);
extern "C" bool Prime3_RowAdd(CpuContext* ctx, uint32_t sp, uint32_t self, uint32_t frame, uint32_t sorted) {
    if (g_rowRefused || !RowsOn()) return false;
    const uint32_t desc = R32(self + 0x2C);
    static uint32_t colour = 0;
    if (g_places.empty()) {
        if (sorted || (R8(desc + 0x35) & 0x80) || (R32(desc + 0x50) && R32(desc + 0x54)) || R32(self + 0x34) < RowLeast()) { g_rowRefused = true; return false; }
        colour = R32(frame + 0x28);
    } else if (R32(frame + 0x28) != colour) { // copies with colours of their own: the game goes on alone
        ctx->gpr[1] = sp;
        const uint32_t now = R32(frame + 0x28);
        W32(frame + 0x28, colour);

        DrawEffectRow(ctx, self, frame);
        W32(frame + 0x28, now);
        g_rowRefused = true;
        return false;
    }
    float whole[12], own[12], scale[12], part[12];
    ReadPlace(self + 0x144, whole); ReadPlace(frame + 0x220, own); ReadPlace(self + 0x1B0, scale);
    Times(whole, own, part);
    Times(part, scale, g_places.emplace_back().m);
    return true;
}
void DrawEffectRow(CpuContext* ctx, uint32_t self, uint32_t frame) {
    const uint32_t model = R32(R32(self + 0x2C) + 0x84);
    DrawPlaces(ctx, model, frame + 0x130, [&] {
        ctx->gpr[3] = self; ctx->gpr[4] = frame + 0x310; ctx->gpr[5] = frame + 0x28; ctx->gpr[6] = R32(self + 0x3C);
        InvokeIndirectCpu(P3(0x8035FE2Cu), ctx);
    });
}
extern "C" void Prime3_RowEnd(CpuContext* ctx, uint32_t sp, uint32_t self, uint32_t frame) { // after the loop (8036100C)
    g_rowRefused = false;
    if (g_places.empty()) return;
    ctx->gpr[1] = sp;
#if !defined(__SWITCH__)
    if (RowsCheck()) {
        static std::vector<uint32_t> seen;
        const uint32_t desc = R32(self + 0x2C);
        if (std::find(seen.begin(), seen.end(), desc) == seen.end() && seen.size() < 40) { seen.push_back(desc); std::fprintf(stderr, "[rows] effect %08X: %zu copies of %08X\n", desc, g_places.size(), R32(desc + 0x84)); }
    }
#endif
    DrawEffectRow(ctx, self, frame);
}
extern "C" void Prime3_RowPicture() { ++g_rowPicture; }
// Test, PRIME_ROW_BENCH=n (perf.cfg rows_bench): n stretched and turned copies of a model of the picture (8034FB44; the one PRIME_ROW_MODEL counts to), drawn as a row or, with
// PRIME_ROWS=0, one by one.
static int BenchOption([[maybe_unused]] const char* key, [[maybe_unused]] const char* name, int fallback) {
#if defined(__SWITCH__)
    return kartpad_opt(key, fallback);
#else
    const char* v = std::getenv(name);
    return v ? std::atoi(v) : fallback;
#endif
}
extern "C" void Prime3_RowBench([[maybe_unused]] CpuContext* ctx) {
    static const int copies = BenchOption("rows_bench", "PRIME_ROW_BENCH", 0);
    static const int which = BenchOption("rows_bench_model", "PRIME_ROW_MODEL", -1);
    static const bool reflect = BenchOption("rows_bench_reflect", "PRIME_ROW_REFLECT", 0) != 0;
    static uint32_t picture = 0;
    static int at = 0;
    static bool busy = false;
    if (copies == 0 || busy) return;
    if (picture != g_rowPicture) { picture = g_rowPicture; at = 0; }
    g_benchModel = ctx->gpr[3];
    if (which == -2) { // the reflecting ones, one after the other
        if (g_reflecting.empty() || at != 0 || ctx->gpr[3] != g_reflecting[g_rowPicture / 120 % g_reflecting.size()]) return;
        at = 1;
    } else if (at++ != (which >= 0 ? which : static_cast<int>(g_rowPicture / 40 % 40))) return; // -1: one after the other
    busy = true;
    g_benchReflect = reflect;
    g_benchForced = 0;
    const uint32_t model = ctx->gpr[3], how = ctx->gpr[4];
    {
        const Frame frame(ctx, 0x90);
        const uint32_t scratch = ctx->gpr[1] + 0x20;
        CopyPlace here;
        ReadPlace(kModelMatrix, here.m);
        float camera[12];
        ReadPlace(kViewMatrix, camera);
        for (int i = 0; i < copies; ++i) {
            const float a = i * 0.7f, s = std::sin(a), c = std::cos(a), x = 0.3f + 0.05f * (i % 7), y = 0.3f + 0.06f * (i % 5);
            CopyPlace p = {{c * x, -s * x, 0, 0, s * x, c * x, 0, 0, 0, 0, y, 0}};
            const float off[3] = {(i % 20 - 9.5f) * 0.45f, 6.0f, (i / 20 - copies / 40.0f) * 0.45f}; // before the camera: right, ahead, up
            for (int r = 0; r < 3; ++r) p.m[4 * r + 3] = camera[4 * r] * off[0] + camera[4 * r + 1] * off[1] + camera[4 * r + 2] * off[2] + camera[4 * r + 3];
            g_places.push_back(p);
        }
        const auto draw = [&] { InvokeIndirectCpu(P3(0x8034D400u), ctx); ctx->gpr[3] = model; ctx->gpr[4] = how; InvokeIndirectCpu(P3(0x8034FB44u), ctx); };
        if (RowsOn()) DrawPlaces(ctx, model, scratch, draw);
        else { for (const CopyPlace& p : g_places) { WritePlace(scratch, p.m); ctx->gpr[3] = scratch; InvokeIndirectCpu(P3(0x803E7C40u), ctx); draw(); } g_places.clear(); }
        WritePlace(scratch, here.m); ctx->gpr[3] = scratch; InvokeIndirectCpu(P3(0x803E7C40u), ctx);
    }
    ctx->gpr[3] = model; ctx->gpr[4] = how;
    static int told = 0;
    if (g_benchForced && told++ % 60 == 0) std::fprintf(stderr, "[rows] bench: model %u with %u reflections\n", g_rowPicture / 40 % 40, g_benchForced);
    g_benchReflect = false;
    busy = false;
}

// Once per picture, with the game's own work. Turns of 60 pictures in the order off, on, on, off, so that a scene that slowly gets
// heavier counts for both the same; each such four gives one difference. The first pictures of a turn and loading do not count.
void DVD_HLE_Picture(); // storage/dvd.cpp
extern "C" void Prime3_FastPicture(double workMs) {
    DVD_HLE_Picture();
    Prime3_RowPicture();
    if (Setting() != 3 && Setting() != 6 && Setting() != 8) return;
    constexpr int kTurn = 60;
    static int at = 0;
    static double sum[2] = {};
    static int count[2] = {};
    struct Class { const char* name; std::vector<double> gain; double off = 0; };
    static Class classes[2] = {{"light", {}, 0}, {"heavy", {}, 0}};
    if (at % kTurn >= 3 && workMs < 60.0) { sum[g_turn] += workMs; ++count[g_turn]; }
    if (++at == 4 * kTurn) {
        if (count[0] > 90 && count[1] > 90) {
            const double off = sum[0] / count[0], on = sum[1] / count[1];
#if defined(__SWITCH__)
            constexpr double kMenus = 4.0;
#else
            constexpr double kMenus = 1.0;
#endif
            if (off > kMenus) {
                Class& c = classes[off > 24.0];
                c.gain.push_back(off - on);
                c.off += off;
                if (c.gain.size() % 5 == 0) {
                    std::vector<double> s = c.gain;
                    std::sort(s.begin(), s.end());
                    const size_t n = s.size();
                    std::fprintf(stderr, "[fast] %s scenes, %zu comparisons: without %.2f ms of game work, gain in the middle %.2f ms (a quarter below %.2f, a quarter above %.2f)\n",
                                 c.name, n, c.off / n, s[n / 2], s[n / 4], s[3 * n / 4]);
                }
            }
        }
        at = 0;
        sum[0] = sum[1] = 0;
        count[0] = count[1] = 0;
    }
    const int turn = at / kTurn;
    g_turn = turn == 1 || turn == 2;
}

// CTexture::UnLock (803F225C) flushes the texture's memory. The actor morph (RSO_ScriptActorMorph: Gandrayda changing shape) copies the
// screen into a texture and unlocks it, though the processor wrote nothing. A flush over a copy counts as new contents
// (InvalidateEfbCopyDestinationsForRange): the copy was dropped and raw memory shown, a screen full of static. So the first unlock right after
// a copy into the same texture does not flush. The Mii faces had the same fault (os_cache.cpp).
bool TakeLastCopyTexDest(uint32_t addr); // gx_copy.cpp
extern "C" bool Prime3_UnLock(uint32_t texture) {
#if !defined(__SWITCH__)
    static const bool off = std::getenv("PRIME_MORPH_OLD") != nullptr;
    if (off) return false;
#endif
    if (!TakeLastCopyTexDest(R32(texture + 0x48))) return false;
    MemoryInline::FlatStore<uint8_t>(texture + 0xA, static_cast<uint8_t>((R8(texture + 0xA) & ~0x80u) | 0x10u));
    static int told = 0;
    if (told < 3) { ++told; std::fprintf(stderr, "[copy] texture at %08X keeps its picture of the screen\n", texture); }
    return true;
}

// ---- Animated bodies: reading the bones' turns and places from an animation, and the matrices they are drawn with. ----
namespace {
inline bool BodiesOn() { return DrawingOn(); }
struct Turn { float w, x, y, z; };
// PC only, PRIME_BODIES=1: which kinds have come up (the pose: turns, places, sizes, each with all bones or some; curved turns; parts of 0-3 bones; seen straight, turned, flat)
enum Kinds { kAll, kSome, kCurved, kStraight, kPlaces, kPlacesSome, kSizes, kSizesSome, kPart0, kPart1, kPart2, kPart3, kPlain, kTurned, kFlat, kOther, kSubset, kEnd };
inline void Met([[maybe_unused]] int kind) {
#if !defined(__SWITCH__)
    static const bool on = std::getenv("PRIME_BODIES") != nullptr;
    static uint32_t met[kEnd], n = 0;
    if (!on) return;
    ++met[kind];
    if (++n % 50000 == 0) { std::string line = "[bodies]"; static const char* const names[] = {"turns", "turns-some", "curved", "straight", "places", "places-some", "sizes", "sizes-some", "part0", "part1", "part2", "part3", "plain", "turned", "flat", "other", "subset"};
        for (int i = 0; i < kEnd; ++i) line += std::string(" ") + names[i] + "=" + std::to_string(met[i]); std::fprintf(stderr, "%s\n", line.c_str()); }
#endif
}
inline float Root(float v) { return v > 0.0f ? static_cast<float>(std::sqrt(static_cast<double>(v))) : 0.0f; } // 803F53E8
inline Turn Unpack(uint32_t at) { // the head of 80340344: four 16 bit numbers, the lowest bit of the first is the sign of w
    const int32_t a = RS16(at);
    const float x = 3.0518509447574615e-05f * static_cast<float>(RS16(at + 2)), y = 3.0518509447574615e-05f * static_cast<float>(RS16(at + 4)),
        z = 3.0518509447574615e-05f * static_cast<float>(RS16(at + 6));
    const float xx = x * x, yy = y * y, zz = z * z;
    const float two = xx + yy, three = zz + two, rest = 1.0f - three;
    const float root = Root(rest >= 0.0f ? rest : 0.0f), fine = 7.62939453125e-06f * static_cast<float>(a), w = root * (a & 1 ? -1.0f : 1.0f);
    return {w + fine, x, y, z};
}
Turn Between(const Turn& a, const Turn& b, double at) { // 803160BC
    const float px = a.x * b.x, py = a.y * b.y, pz = a.z * b.z, pw = a.w * b.w;
    const float s0 = px + py, s1 = pz + s0, dot = s1 + pw, size = std::fabs(dot);
    float from, to;
    Met(size < 0.875f ? kCurved : kStraight);
    if (size < 0.875f) {
        const float angle = static_cast<float>(std::acos(static_cast<double>(size)));
        const double whole = std::sin(static_cast<double>(angle));
        const float second = static_cast<float>(std::sin(at * static_cast<double>(angle))), left = static_cast<float>(1.0 - at);
        const float first = static_cast<float>(std::sin(static_cast<double>(left) * static_cast<double>(angle)));
        const double over = 1.0 / whole;
        from = static_cast<float>(static_cast<double>(first) * over); to = static_cast<float>(static_cast<double>(second) * over);
    } else { from = static_cast<float>(1.0 - at); to = static_cast<float>(at); }
    const float side = to * (dot >= 0.0f ? 1.0f : -1.0f);
    const float aw = from * a.w, ax = from * a.x, ay = from * a.y, az = from * a.z, bw = side * b.w, bx = side * b.x, by = side * b.y, bz = side * b.z;
    const float w = aw + bw, x = ax + bx, y = ay + by, z = az + bz;
    const float ww = w * w, xx = x * x, yy = y * y, zz = z * z;
    const float n0 = ww + xx, n1 = yy + n0, n = zz + n1;
    const float guess = static_cast<float>(PPC_Frsqrte(static_cast<double>(n)));
    const float h0 = 0.5f * n, h1 = h0 * guess, h2 = guess * h1, h3 = 1.5f - h2, by1 = guess * h3;
    return {w * by1, x * by1, y * by1, z * by1};
}
inline void Put(uint32_t to, const Turn& q) { WF(to, q.w); WF(to + 4, q.x); WF(to + 8, q.y); WF(to + 12, q.z); }
inline void Place(uint32_t to, uint32_t a, uint32_t b, float at, float unit, float quant) { // 8034075C
    const float rest = 1.0f - at;
    for (uint32_t i = 0; i < 3; ++i) {
        const float ka = static_cast<float>(RS16(a + 2 * i)) * quant, kb = static_cast<float>(RS16(b + 2 * i)) * quant;
        const float va = ka * unit, vb = kb * unit, pa = va * rest, pb = vb * at;
        WF(to + 4 * i, pa + pb);
    }
}
inline void Copy(uint32_t to, uint32_t from, uint32_t words) { for (uint32_t i = 0; i < words; ++i) W32(to + 4 * i, R32(from + 4 * i)); }
// One row of the output of 80508C34 / 803F2F60: a pair of numbers takes the same path as a single one there.
inline float Fused(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
bool Bone(uint32_t entry, uint32_t pose, float* m) { // 803F3008, the mixed matrix of one part of the skin
    const uint32_t kind = R32(entry), bones = R32(pose + 8);
    Met(kind >= 1 && kind <= 3 ? kPart0 + static_cast<int>(kind) : kPart0);
    static constexpr uint32_t kPlace = 0x3C;
    const auto bone = [&](uint32_t at) { return bones + 0x48u * R8(entry + at); };
    if (kind == 1) {
        const uint32_t a = bone(4);
        for (uint32_t r = 0; r < 3; ++r) { for (uint32_t c = 0; c < 3; ++c) m[4 * r + c] = RF(a + 12 * r + 4 * c); m[4 * r + 3] = RF(a + kPlace + 4 * r); }
    } else if (kind == 2) {
        const uint32_t a = bone(4), b = bone(0xC); const float wa = RF(entry + 8), wb = RF(entry + 0x10);
        for (uint32_t r = 0; r < 3; ++r) for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t o = c < 3 ? 12 * r + 4 * c : kPlace + 4 * r;
            const float first = RF(a + o) * wa;
            m[4 * r + c] = Fused(RF(b + o), wb, first);
        }
    } else if (kind == 3) {
        const uint32_t a = bone(4), b = bone(0xC), d = bone(0x14); const float wa = RF(entry + 8), wb = RF(entry + 0x10), wd = RF(entry + 0x18);
        for (uint32_t r = 0; r < 3; ++r) for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t o = c < 3 ? 12 * r + 4 * c : kPlace + 4 * r;
            const float x = RF(a + o) * wa, y = RF(b + o) * wb, z = RF(d + o) * wd, two = x + y;
            m[4 * r + c] = two + z;
        }
    } else {
        for (uint32_t i = 0; i < 12; ++i) m[i] = RF(P3(0x805878C8u) + 4 * i);
    }
    return true;
}
void Onto(const float* a, const float* m, float zero, float one, float* out) { // 80508C34
    for (uint32_t r = 0; r < 3; ++r) for (uint32_t c = 0; c < 4; ++c) {
        float v = m[c] * a[4 * r];
        v = Fused(m[4 + c], a[4 * r + 1], v);
        v = Fused(m[8 + c], a[4 * r + 2], v);
        if (c >= 2) v = Fused(c == 2 ? zero : one, a[4 * r + 3], v);
        out[4 * r + c] = v;
    }
}
bool Turned(const float* m, float* out) { // 80508D00: for the directions of light; false if the matrix is flat
    const float &a0 = m[0], &a1 = m[1], &a2 = m[2], &b0 = m[4], &b1 = m[5], &b2 = m[6], &c0 = m[8], &c1 = m[9], &c2 = m[10];
    const auto minus = [](float x, float y, float u, float v) { const float p = u * v; return __builtin_fmaf(x, y, -p); }; // x*y - u*v
    const float t[9] = {minus(b1, c2, c1, b2), minus(b2, c0, c2, b0), minus(b0, c1, b1, c0),
        minus(c1, a2, a1, c2), minus(c2, a0, a2, c0), minus(a1, c0, a0, c1),
        minus(a1, b2, b1, a2), minus(a2, b0, b2, a0), minus(a0, b1, a1, b0)};
    float det = a0 * t[0]; det = Fused(b0, t[3], det); det = Fused(c0, t[6], det);
    Met(det == 0.0f ? kFlat : kTurned);
    if (det == 0.0f) return false;
    const float guess = static_cast<float>(PPC_Fres(static_cast<double>(det))), twice = guess + guess, square = guess * guess;
    const float over = -__builtin_fmaf(det, square, -twice);
    for (uint32_t i = 0; i < 9; ++i) out[i] = t[i] * over;
    return true;
}
} // namespace

// 80341AE4, once its time within the two frames is known: all bones of a body. True: done.
extern "C" bool Prime3_Pose(CpuContext* ctx, uint32_t self, uint32_t out, uint32_t rest, double at) {
    if (!BodiesOn()) return false;
    if (R32(self + 0xBC) != P3(0x80340344u)) { Met(kOther); return false; }
    const uint32_t head = R32(self + 0x3C), has = R32(head + 4);
    const bool sizes = (has & 4) != 0, places = sizes || (has & 2) != 0;
    const uint32_t gqr = ctx->gqr[5];
    if (places && ((gqr >> 16) & 7) != 7) return false; // signed 16 bit numbers only
    const int32_t shift = static_cast<int32_t>((gqr >> 24) << 26) >> 26;
    const float quant = std::ldexp(1.0f, -shift);
    ctx->gqr[6] = 0x0F070F07u;
    if (places) MemoryInline::FlatStore<uint8_t>(out + 0xC, static_cast<uint8_t>(R8(out + 0xC) | (sizes ? 0xC0 : 0x40)));
    const bool some = (R8(out + 0xC) & 0x20) != 0; // only the bones asked for
    Met((sizes ? kSizes : places ? kPlaces : kAll) + (some ? 1 : 0));
    uint32_t flags = R32(self + 0x50), a = R32(self + 0x84), b = R32(self + 0x90);
    uint32_t turn = R32(out + 0x10), place = R32(out + 0x14), size = R32(out + 0x18), seen = R32(out + 0x1C);
    const uint32_t stride = R32(out + 0x20), count = R8(self + 0x4D);
    const uint32_t nTurn = 2 * R8(P3(0x80675490u)), nPlace = 2 * R8(P3(0x80675491u)), nSize = 2 * R8(P3(0x80675492u));
    const uint32_t wanted = R32(self + 0xC8 + 4), wantedCount = R8(self + 0xC8 + 1);
    uint32_t still = places && !some ? R32(rest + 0x48) : 0;
    const float time = static_cast<float>(at), unit = places ? RF(head + 0xC) : 0.0f, unit2 = sizes ? RF(head + 0x10) : 0.0f;
    for (uint32_t i = 0; i < count; ++i, ++flags) {
        const uint8_t kind = R8(flags);
        const uint32_t is = wanted == 0 ? 1u : i < wantedCount ? (R8(wanted + i) != 0 ? 1u : 0u) : 0u;
        const bool work = !some || is != 0;
        if (kind & 1) {
            if (work) Put(turn, Between(Unpack(a), Unpack(b), at));
            a += nTurn; b += nTurn;
        } else Copy(turn, P3(0x805876B8u), 4);
        turn += stride;
        if (places) {
            if (kind & 2) {
                if (work || sizes) Place(place, a, b, time, unit, quant);
                a += nPlace; b += nPlace;
            } else Copy(place, some ? P3(0x80587940u) : still, 3);
            still += 12; place += stride;
        }
        if (sizes) {
            if (kind & 4) {
                if (work) Place(size, a, b, time, unit2, quant);
                a += nSize; b += nSize;
            } else Copy(size, P3(0x80587994u), 3);
            size += stride;
        }
        W32(seen, is); seen += stride;
    }
    return true;
}
extern "C" bool Prime3_PoseTest([[maybe_unused]] CpuContext* ctx, [[maybe_unused]] uint32_t self) {
#if !defined(__SWITCH__)
    static uint32_t calls = 0;
    return BothWays("pose", ctx, self, 201, calls);
#else
    return false;
#endif
}
// 803EE664: the matrices of all parts of the skin (r3 the skin, r4 the pose, r5 where to, r6 how many, r7 which).
extern "C" bool Prime3_SkinPlaces(CpuContext* ctx, [[maybe_unused]] uint32_t self) {
#if !defined(__SWITCH__)
    static uint32_t calls = 0;
    if (BothWays("bones", ctx, self, 201, calls)) return true;
#endif
    if (!BodiesOn()) return false;
    const auto& r = ctx->gpr;
    const uint32_t entries = R32(r[3] + 0xC), count = r[6]; const bool all = count == R32(r[3] + 4);
    if (!all) Met(kSubset);
    float m[12];
    for (uint32_t i = 0; static_cast<int32_t>(i) < static_cast<int32_t>(count); ++i) {
        Bone(entries + 0x1Cu * (all ? i : R8(r[7] + i)), r[4], m);
        for (uint32_t k = 0; k < 12; ++k) WF(r[5] + 0x30 * i + 4 * k, m[k]);
    }
    if (static_cast<int32_t>(count) > 0 && (count & 1)) for (uint32_t k = 0; k < 16; k += 4) W32(r[5] + 0x30 * count + k, 0); // the game clears whole lines of 32 bytes
    return true;
}
// 803F02B4: the same as seen from the camera, with the turn for the light (r4 the matrices, r5 where to, r6 no stretching, r7 which, r8 how many).
extern "C" bool Prime3_SkinSeen(CpuContext* ctx, [[maybe_unused]] uint32_t self) {
#if !defined(__SWITCH__)
    static uint32_t calls = 0;
    if (BothWays("seen", ctx, self, 201, calls)) return true;
#endif
    if (!BodiesOn()) return false;
    const auto& r = ctx->gpr;
    const uint32_t count = r[8] == R32(r[7]) ? r[8] : R32(R32(r[3] + 0x14) + 4);
    if (static_cast<int32_t>(count) <= 0) return true;
    float view[12], m[12], seen[12], turned[9];
    for (uint32_t k = 0; k < 12; ++k) view[k] = RF(P3(0x805D01F0u) + 4 * k);
    const float zero = RF(P3(0x8066BD48u)), one = RF(P3(0x8066BD4Cu));
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t to = r[5] + 0x60 * i;
        for (uint32_t k = 0; k < 12; ++k) m[k] = RF(r[4] + 0x30 * i + 4 * k);
        Onto(view, m, zero, one, seen);
        for (uint32_t k = 0; k < 12; ++k) WF(to + 4 * k, seen[k]);
        if (r[6] != 0) { Met(kPlain); for (uint32_t k = 0; k < 9; ++k) turned[k] = seen[k + k / 3]; }
        else if (!Turned(seen, turned)) std::fill(std::begin(turned), std::end(turned), 0.0f);
        for (uint32_t k = 0; k < 9; ++k) WF(to + 0x30 + 4 * k, turned[k]);
        for (uint32_t k = 0x54; k < 0x60; k += 4) W32(to + k, 0);
    }
    GxNotifyGuestRamDmaWrite(r[5], 0x60 * count);
    return true;
}
// 803EE9F8: hands up to ten of them to the graphics processor (r3 the skin's groups, r4 the group, r5 which).
extern "C" bool Prime3_SkinLoad(CpuContext* ctx, [[maybe_unused]] uint32_t self) {
#if !defined(__SWITCH__)
    static uint32_t calls = 0;
    if (BothWays("b:load", ctx, self, 201, calls)) return true;
#endif
    if (!BodiesOn()) return false;
    const auto& r = ctx->gpr;
    const int32_t first = static_cast<int32_t>(r[4] * 10), end = std::min(first + 10, static_cast<int32_t>(R32(r[3] + 0x10)));
    const uint32_t list = R32(r[3] + 0x18);
    uint16_t which[10]; uint8_t slot[10]; uint32_t n = 0;
    for (int32_t i = first; i < end; ++i) {
        const int32_t at = RS16(list + 2 * i);
        if (at == -1) continue;
        which[n] = static_cast<uint16_t>(r[5] != 0 ? R8(r[5] + at) : at); slot[n++] = static_cast<uint8_t>(3 * (i - first));
    }
    return n == 0 || GxLoadMatrixSet(which, slot, n);
}

// PC only: PRIME_FILTER=type,shape,rrggbbaa[,amount] puts that camera filter (8004791C) over every picture. Shape 7 = static, 14 = static that
// dissolves. Shape 107: copies the screen into a texture, unlocks it as the actor morph does, and draws it back.
extern "C" bool Prime3_FilterTest(CpuContext* ctx, uint32_t self) {
#if !defined(__SWITCH__)
    static int type = 0, shape = 0; static uint32_t colour = 0; static double amount = 0.5;
    static const bool on = [] {
        const char* v = std::getenv("PRIME_FILTER");
        return v && std::sscanf(v, "%d,%d,%x,%lf", &type, &shape, &colour, &amount) >= 3;
    }();
    static bool inside = false, loading = false;
    if (!on) return false;
    const uint32_t wide = R32(P3(0x8059FD58u)) / 2, high = R32(P3(0x8059FD5Cu)) / 2, spare = R32(P3(0x8066FFE8u));
    if (self == P3(0x803E99E8u)) { // the filter loads its picture
        if (!inside || loading || shape != 107) return false;
        ctx->gpr[3] = wide; ctx->gpr[4] = high; ctx->gpr[5] = 5; ctx->gpr[6] = spare;
        loading = true; InvokeIndirectCpu(self, ctx); loading = false;
        return true;
    }
    if (inside || ctx->lr != P3(0x80047898u) || ctx->gpr[3] != 0) return false; // an unused camera filter
    const CpuContext kept = *ctx;
    ctx->gpr[1] -= 0x100; W32(ctx->gpr[1], kept.gpr[1]); const uint32_t at = ctx->gpr[1] + 0x20;
    inside = true;
    if (shape == 107) {
        const uint32_t texture = at + 0x20;
        for (uint32_t i = 0; i < 0x60; i += 4) W32(texture + i, 0);
        W32(texture + 0xC, wide * high * 2); W32(texture + 0x48, spare);
        ctx->gpr[3] = 0; ctx->gpr[4] = 1; ctx->gpr[5] = 1; ctx->gpr[6] = spare; ctx->gpr[7] = 5; ctx->gpr[8] = 0;
        InvokeIndirectCpu(P3(0x80480DE0u), ctx);
        ctx->gpr[3] = texture; InvokeIndirectCpu(P3(0x803F225Cu), ctx);
    }
    W32(at, colour);
    ctx->gpr[3] = type; ctx->gpr[4] = shape % 100; ctx->gpr[5] = at; ctx->gpr[6] = 0; ctx->fpr[1].d = amount; ctx->fpr[2].d = amount;
    InvokeIndirectCpu(self, ctx); inside = false;
    *ctx = kept;
    return true;
#else
    (void)ctx; (void)self; return false;
#endif
}
