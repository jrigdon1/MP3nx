// Recorder for "could drawing run beside the next game step?" (PC only, linked by switch/overlap_pc.py).
// Side A = the drawing pass 0x800D7358. Side B = everything the game thread runs until the next one (the step 0x802EBAF4 included).
// The translated code calls __sanitizer_cov_load/storeN before every access. Per 4-byte word of MEM1/MEM2:
//  R  A read it (before writing it itself), B changed its value: A side by side with B could see either.
//  W  A changed it, B read it (before writing it): B needs A's result.
//  X  both wrote it, nothing read across: shared scratch.
// Not seen: accesses by the runtime's own C++ (apart from memcpy/memmove/memset). The stack below the main loop is left out.
#include <windows.h>
#include <intrin.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>
#include <algorithm>
#include "guest_abi/flat_memory.h"
namespace GuestFlat { static uint8_t* const gFlatGuestBase = reinterpret_cast<uint8_t*>(kFixedFlatGuestBase); }
extern "C" IMAGE_DOS_HEADER __ImageBase;
static constexpr uint32_t kMem1 = 0x2000000, kWords = (kMem1 + 0x8000000) / 4;
static uint32_t *aR, *aW, *bR, *bW, *aRs, *aWs, *aOld;
static int g_phase = 0; // 0 off, 1 drawing, 2 step, 3 rest
static DWORD g_thread = 0;
static uint32_t g_epoch = 0, g_sp = 0, g_pictures = 0;
static bool g_on = false;
static double g_from = 60, g_for = 25;
static ULONGLONG g_t0 = GetTickCount64();
struct Cand { uint32_t w, old, site; int phase; };
static std::vector<Cand> g_cand;
struct Agg { uint64_t words = 0; uint32_t pictures = 0, last = 0, lo = ~0u, hi = 0, example = 0; };
static std::map<std::tuple<char, int, uint32_t, uint32_t>, Agg> g_agg;
static uint64_t g_aReads, g_aWrites, g_bWrites, g_bReads;
static std::vector<uint32_t> g_perPicture; // words of kind R and W in each picture

static inline uint32_t Word(const void* p) {
    const uint64_t off = static_cast<const uint8_t*>(p) - GuestFlat::gFlatGuestBase;
    if (off >> 32) return ~0u;
    const uint32_t a = static_cast<uint32_t>(off), m = a & 0x3FFFFFFFu;
    if (a < 0x80000000u || a >= 0xE0000000u) return ~0u;
    if (m < kMem1) return m / 4;
    if (m >= 0x10000000u && m < 0x18000000u) return (m - 0x10000000u + kMem1) / 4;
    return ~0u;
}
static inline uint32_t Addr(uint32_t w) { w *= 4; return w < kMem1 ? 0x80000000u + w : 0x90000000u + (w - kMem1); }
static inline uint32_t Value(uint32_t w) { uint32_t v; __builtin_memcpy(&v, GuestFlat::gFlatGuestBase + Addr(w), 4); return v; }
static inline bool OwnStack(uint32_t w) { const uint32_t a = Addr(w); return a < g_sp && a >= g_sp - 0x10000u; }
static uint32_t Site(void* r) { return static_cast<uint32_t>(static_cast<uint8_t*>(r) - reinterpret_cast<uint8_t*>(&__ImageBase)); }
static uint32_t g_shared = 0;
// distinct 4 KB pages and 64-byte lines written per picture by each side (0 = drawing, 1 = the rest), and over the whole recording
static uint32_t *g_page[2], *g_line[2]; static uint64_t g_pages[2], g_lines[2], g_everPages[2];
static inline void Spread(int side, uint32_t w) {
    if (g_page[side][w >> 10] != g_epoch) { g_everPages[side] += g_page[side][w >> 10] == 0; g_page[side][w >> 10] = g_epoch; ++g_pages[side]; }
    if (g_line[side][w >> 4] != g_epoch) { g_line[side][w >> 4] = g_epoch; ++g_lines[side]; }
}
static void Add(char kind, int phase, uint32_t a, uint32_t b, uint32_t w) {
    Agg& g = g_agg[{kind, phase, a, b}];
    ++g.words; if (g.last != g_epoch) { g.last = g_epoch; ++g.pictures; }
    const uint32_t x = Addr(w); g.lo = std::min(g.lo, x); g.hi = std::max(g.hi, x); g.example = x;
    if (kind != 'X') ++g_shared;
}
static inline void Load(uint32_t w, void* r) {
    if (g_phase == 1) {
        if (aR[w] != g_epoch && aW[w] != g_epoch && !OwnStack(w)) { aR[w] = g_epoch; aRs[w] = Site(r); ++g_aReads; }
    } else if (bR[w] != g_epoch && bW[w] != g_epoch && !OwnStack(w)) {
        bR[w] = g_epoch; ++g_bReads;
        if (aW[w] == g_epoch && Value(w) != aOld[w]) Add('W', g_phase, aWs[w], Site(r), w);
    }
}
static inline void Store(uint32_t w, void* r) {
    if (g_phase == 1) {
        if (aW[w] != g_epoch && !OwnStack(w)) { aW[w] = g_epoch; aWs[w] = Site(r); aOld[w] = Value(w); ++g_aWrites; Spread(0, w); }
    } else if (bW[w] != g_epoch && !OwnStack(w)) {
        bW[w] = g_epoch; ++g_bWrites; Spread(1, w);
        if (aR[w] == g_epoch) g_cand.push_back({w, Value(w), Site(r), g_phase});
        else if (aW[w] == g_epoch && bR[w] != g_epoch) Add('X', g_phase, aWs[w], Site(r), w);
    }
}
template <bool W> static inline void Touch(const void* p, size_t n, void* r) {
    if (!g_on || g_phase == 0 || __readgsdword(0x48) != g_thread || n == 0) return;
    const uint32_t first = Word(p);
    if (first == ~0u) return;
    const uint32_t last = Word(static_cast<const uint8_t*>(p) + n - 1);
    if (last == ~0u) return;
    for (uint32_t w = first; w <= last; ++w) if constexpr (W) Store(w, r); else Load(w, r);
}
static void Report(bool final) {
    FILE* f = std::fopen("overlap.txt", "w");
    if (!f) return;
    std::fprintf(f, "# pictures %u final %d; words per picture: drawing reads %llu writes %llu, the rest reads %llu writes %llu\n", g_pictures, final,
                 g_aReads / g_pictures, g_aWrites / g_pictures, g_bReads / g_pictures, g_bWrites / g_pictures);
    for (int i = 0; i < 2; ++i) std::fprintf(f, "# %s writes per picture to %llu pages, %llu lines of 64 bytes; %llu pages over the whole recording\n",
        i ? "the rest" : "drawing", g_pages[i] / g_pictures, g_lines[i] / g_pictures, g_everPages[i]);
    auto v = g_perPicture; std::sort(v.begin(), v.end());
    std::fprintf(f, "# shared words (R and W) per picture: least %u, middle %u, most %u\n", v.front(), v[v.size() / 2], v.back());
    for (const auto& [k, g] : g_agg)
        std::fprintf(f, "%c %d %x %x %llu %u %x %x %x\n", std::get<0>(k), std::get<1>(k), std::get<2>(k), std::get<3>(k),
                     static_cast<unsigned long long>(g.words), g.pictures, g.lo, g.hi, g.example);
    std::fclose(f);
}
extern "C" void overlap_enter(int phase, uint32_t sp, int* before) {
    *before = g_phase;
    if (phase == 1) {
        const double t = (GetTickCount64() - g_t0) / 1000.0;
        if (g_on) { // the picture before is complete
            for (const Cand& c : g_cand) if (Value(c.w) != c.old) Add('R', c.phase, aRs[c.w], c.site, c.w);
            g_cand.clear();
            g_perPicture.push_back(g_shared); g_shared = 0; ++g_pictures;
            const bool done = t > g_from + g_for;
            if (done || g_pictures % 60 == 0) Report(done);
            if (done) { g_on = false; g_phase = 0; std::printf("[overlap] done, %u pictures\n", g_pictures); std::fflush(stdout); }
        } else if (g_pictures == 0) {
            if (g_thread == 0) {
                if (const char* e = std::getenv("OVERLAP_FROM")) g_from = std::atof(e);
                if (const char* e = std::getenv("OVERLAP_FOR")) g_for = std::atof(e);
                g_thread = GetCurrentThreadId();
            }
            if (t > g_from) {
                for (uint32_t** p : {&aR, &aW, &bR, &bW, &aRs, &aWs, &aOld})
                    *p = static_cast<uint32_t*>(VirtualAlloc(nullptr, size_t(kWords) * 4, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
                for (int i = 0; i < 2; ++i) { g_page[i] = static_cast<uint32_t*>(std::calloc(kWords >> 10, 4)); g_line[i] = static_cast<uint32_t*>(std::calloc(kWords >> 4, 4)); }
                g_on = aOld != nullptr; std::printf("[overlap] recording: %d\n", g_on); std::fflush(stdout);
            }
        }
        ++g_epoch; g_sp = sp;
    }
    if (g_on) g_phase = phase;
}
extern "C" void overlap_leave(int before, int phase) { g_phase = g_on ? (phase == 1 ? 3 : before) : 0; }
#define HOOK(n) extern "C" void __sanitizer_cov_load##n(void* p) { Touch<false>(p, n, __builtin_return_address(0)); } \
                extern "C" void __sanitizer_cov_store##n(void* p) { Touch<true>(p, n, __builtin_return_address(0)); }
HOOK(1) HOOK(2) HOOK(4) HOOK(8) HOOK(16)
extern "C" {
void* __real_memcpy(void*, const void*, size_t); void* __real_memmove(void*, const void*, size_t); void* __real_memset(void*, int, size_t);
void* __wrap_memcpy(void* d, const void* s, size_t n) { if (g_on) { Touch<false>(s, n, __builtin_return_address(0)); Touch<true>(d, n, __builtin_return_address(0)); } return __real_memcpy(d, s, n); }
void* __wrap_memmove(void* d, const void* s, size_t n) { if (g_on) { Touch<false>(s, n, __builtin_return_address(0)); Touch<true>(d, n, __builtin_return_address(0)); } return __real_memmove(d, s, n); }
void* __wrap_memset(void* d, int c, size_t n) { if (g_on) Touch<true>(d, n, __builtin_return_address(0)); return __real_memset(d, c, n); }
}
