// Sampling profiler for the game thread, with the result as text in the log (switch/prof.py reads it).
// A thread on another core stops the game thread some 700 times a second, notes where it is, and lets it go on.
// While it is stopped nothing here may take a lock or allocate: the game may hold any of them.
// The folder on the card: the Trilogy's, or prime3 for the standalone Prime 3 (switch/gen_runtime.py).
#ifndef PRIME_FOLDER
#define PRIME_FOLDER "primetrilogy"
#endif
#include "prof_switch.h"

#include <switch.h>

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <string>
#include <thread>

extern "C" char _start[];
extern "C" int g_gxFrameCount;
namespace GuestFlat { extern __attribute__((visibility("hidden"))) uint8_t* gFlatGuestBase; }

unsigned CpuHz();
namespace {
// How long this program's code is: the four programs differ, and reading behind the end is a crash.
u32 TextEnd() {
    static const u32 end = [] {
        MemoryInfo info{};
        u32 page = 0;
        return R_SUCCEEDED(svcQueryMemory(&info, &page, reinterpret_cast<u64>(_start))) ? static_cast<u32>(info.addr + info.size - reinterpret_cast<u64>(_start)) : 0u;
    }();
    return end;
}
constexpr u32 kSlots = 1u << 17;
// The level is recorded in four blocks, at the normal and the raised processor speed in turn, so that a scene
// that gets heavier or lighter with time does not favour either.
constexpr u32 kBlock = 25000, kBlocks = 4;
constexpr u32 kFastHz = 1785000000; // the system's own speed for short loading boosts
struct Slot { u32 pc, lr, n; };
struct Phase { Slot slot[kSlots]; u32 samples, lost; };
Phase g_phase[3]; // 0 other, 1 level at the normal speed, 2 level at the raised speed
struct Chain { u32 pc; u32 at[10]; };
constexpr u32 kChains = 6000;
Chain g_chain[kChains];
u32 g_chains = 0;
std::atomic<int> g_level{0};
std::atomic<int> g_percent{0};
double g_threshold = 25.0; // ms: the menus stay below 18 on the console, Norion is at 35 and more

bool IsReturnAddress(u64 value, u32* out) {
    const u64 off = value - reinterpret_cast<u64>(_start);
    if (off < 4 || off >= TextEnd() || (off & 3)) return false;
    u32 insn;
    std::memcpy(&insn, _start + off - 4, 4);
    if ((insn & 0xFC000000) != 0x94000000 && (insn & 0xFFFFFC1F) != 0xD63F0000) return false;
    *out = static_cast<u32>(off);
    return true;
}

void Add(Phase& p, u32 pc, u32 lr) {
    ++p.samples;
    u32 i = (pc * 2654435761u ^ lr * 40503u) >> 15 & (kSlots - 1);
    for (int tries = 0; tries < 64; ++tries, i = (i + 1) & (kSlots - 1)) {
        Slot& s = p.slot[i];
        if (s.n == 0) { s = {pc, lr, 1}; return; }
        if (s.pc == pc && s.lr == lr) { ++s.n; return; }
    }
    ++p.lost;
}

void Dump(const char* which) {
    static char line[4096];
    std::printf("[prof] begin %s\n", which);
    for (int k = 0; k < 3; ++k) {
        const Phase& p = g_phase[k];
        std::printf("[prof] phase %s samples %u lost %u\n", k == 2 ? "fast" : k ? "level" : "other", p.samples, p.lost);
        int n = 0;
        for (u32 i = 0; i < kSlots; ++i) {
            const Slot& s = p.slot[i];
            if (s.n == 0 || (k == 0 && s.n < 2)) continue;
            n += std::snprintf(line + n, sizeof line - n, "%x:%x:%x ", s.pc >> 2, s.lr >> 2, s.n);
            if (n > 3900) { std::printf("[p%d] %s\n", k, line); n = 0; }
        }
        if (n) std::printf("[p%d] %s\n", k, line);
    }
    for (u32 c = 0; c < g_chains; ++c) {
        int n = std::snprintf(line, sizeof line, "%x", g_chain[c].pc >> 2);
        for (const u32 a : g_chain[c].at) if (a) n += std::snprintf(line + n, sizeof line - n, " %x", a >> 2);
        std::printf("[pc] %s\n", line);
    }
    std::printf("[prof] end %s\n", which);
    std::fflush(stdout);
}


// Times the blocks and changes the speed between them. Returns false when the last one is done.
struct Blocks {
    u32 index = 0, samples = 0, normalHz = 0, frames0 = 0, resets = 0;
    bool started = false;
    u64 t0 = 0;
    bool Fast() const { return index & 1; }
    void Begin() { samples = 0; frames0 = static_cast<u32>(g_gxFrameCount); t0 = armGetSystemTick(); }
    bool Sample() {
        if (!started) { started = true; normalHz = CpuHz(); if (normalHz == 0) normalHz = 1020000000; Begin(); }
        // The system may put its own speed back, for example when the console is docked.
        if (Fast() && samples % 1000 == 999 && CpuHz() != kFastHz) { ++resets; SetCpuHz(kFastHz); }
        if (++samples < kBlock) return true;
        const double ms = armTicksToNs(armGetSystemTick() - t0) / 1e6;
        const u32 frames = static_cast<u32>(g_gxFrameCount) - frames0;
        std::printf("[speed] block %u at %u MHz: %u frames, %.2f ms per frame\n", index, CpuHz() / 1'000'000, frames, frames ? ms / frames : 0);
        ++index;
        SetCpuHz(Fast() && index < kBlocks ? kFastHz : normalHz);
        Begin();
        if (index < kBlocks) return true;
        std::printf("[speed] back at %u MHz, speed was reset %u times\n", CpuHz() / 1'000'000, resets);
        return false;
    }
};

void Sampler(Handle game) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 1u << 2);
    ThreadContext ctx;
    u64 stack[256];
    u32 tick = 0, failed = 0;
    Blocks blocks;
    double worstUs = 0, sumUs = 0;
    for (;;) {
        svcSleepThread(1'380'000 + (tick * 7919 % 97) * 1000); // a little uneven, so it cannot beat with the frame rate
        const u64 t0 = armGetSystemTick();
        if (R_FAILED(svcSetThreadActivity(game, ThreadActivity_Paused))) { if (++failed > 1000) return; continue; }
        const Result rc = svcGetThreadContext3(&ctx, game);
        const bool chain = R_SUCCEEDED(rc) && (tick & 7) == 0 && g_level.load(std::memory_order_relaxed) && g_chains < kChains;
        if (chain) std::memcpy(stack, reinterpret_cast<const void*>(ctx.sp), sizeof stack);
        svcSetThreadActivity(game, ThreadActivity_Runnable);
        const double us = armTicksToNs(armGetSystemTick() - t0) / 1e3;
        ++tick;
        sumUs += us;
        if (us > worstUs) worstUs = us;
        if (R_FAILED(rc)) { if (++failed == 1) std::printf("[prof] svcGetThreadContext3: 0x%x\n", rc); continue; }
        const u64 pc = ctx.pc.x - reinterpret_cast<u64>(_start);
        const u64 lr = ctx.lr - reinterpret_cast<u64>(_start);
        const bool level = g_level.load(std::memory_order_relaxed) != 0;
        Phase& p = g_phase[!level ? 0 : blocks.Fast() ? 2 : 1];
        Add(p, pc < TextEnd() ? static_cast<u32>(pc) : 0xFFFFFFFCu, lr < TextEnd() ? static_cast<u32>(lr) : 0);
        if (chain) {
            Chain& c = g_chain[g_chains++];
            c.pc = pc < TextEnd() ? static_cast<u32>(pc) : 0;
            int n = 0;
            u32 at;
            if (IsReturnAddress(ctx.lr, &at)) c.at[n++] = at;
            for (const u64 v : stack) if (n < 10 && IsReturnAddress(v, &at)) c.at[n++] = at;
        }
        if (!level) continue;
        const u32 before = blocks.index;
        const bool more = blocks.Sample();
        g_percent = static_cast<int>((static_cast<u64>(blocks.index) * kBlock + blocks.samples) * 99 / (kBlock * kBlocks));
        if (more && before == 0 && blocks.index == 1) Dump("early");
        if (!more) {
            std::printf("[prof] %u stops, %.1f us each, longest %.1f us, %u failed\n", tick, sumUs / tick, worstUs, failed);
            Dump("final");
            g_percent = 100;
            return;
        }
    }
}

// Nanoseconds per dependent read. 8192 cache lines (512 KB, so they fit the 2 MB cache), one per 4 KB page or all
// side by side: the difference between the two is the price of looking up pages. Only reads, so it also works on
// the program and on the game's memory. The line within the page is chosen so that the reads spread over the cache.
double Walk(const u8* base, u32 count, bool spread) {
    u32 p = 1;
    auto pass = [&](u32 n) {
        for (u32 i = 0; i < n; ++i) {
            const u8* at = spread ? base + (static_cast<size_t>(p) << 12) + ((p >> 5 & 63) << 6) : base + (static_cast<size_t>(p) << 6);
            const u32 v = *reinterpret_cast<const volatile u32*>(at);
            p = (p * 5 + 3) & (count - 1);
            __asm__ volatile("eor %w0, %w0, %w1\n eor %w0, %w0, %w1" : "+r"(p) : "r"(v));
        }
    };
    pass(count * 2);
    const u64 t0 = armGetSystemTick();
    pass(300000);
    return static_cast<double>(armTicksToNs(armGetSystemTick() - t0)) / 300000;
}

void Walks(const char* name, const u8* base) {
    std::printf("[speed] reads in %s, ns side by side/one per page:", name);
    for (const u32 n : {32u, 512u, 1024u, 2048u, 4096u}) std::printf(" %u: %.1f/%.1f", n, Walk(base, n, false), Walk(base, n, true));
    std::printf("\n");
}
}

bool SetCpuHz(unsigned hz) {
    ClkrstSession s;
    if (R_FAILED(clkrstInitialize())) return false;
    Result rc = clkrstOpenSession(&s, PcvModuleId_CpuBus, 3);
    if (R_SUCCEEDED(rc)) { rc = clkrstSetClockRate(&s, hz); clkrstCloseSession(&s); }
    clkrstExit();
    if (R_FAILED(rc)) std::printf("[speed] could not set %u MHz: 0x%x\n", hz / 1'000'000, rc);
    return R_SUCCEEDED(rc);
}

unsigned CpuHz() { return ModuleHz(PcvModuleId_CpuBus); }

unsigned ModuleHz(int module) {
    u32 hz = 0;
    ClkrstSession s;
    if (R_SUCCEEDED(clkrstInitialize())) {
        if (R_SUCCEEDED(clkrstOpenSession(&s, static_cast<PcvModuleId>(module), 3))) { clkrstGetClockRate(&s, &hz); clkrstCloseSession(&s); }
        clkrstExit();
    }
    return hz;
}

void ProfSpeedChecks() {
    u64 n = 20'000'000;
    u64 t0 = armGetSystemTick();
    __asm__ volatile("1: subs %0, %0, #1\n b.ne 1b" : "+r"(n) : : "cc");
    const double loop = armTicksToNs(armGetSystemTick() - t0) / 2e7;
    double d = 1.1;
    n = 10'000'000;
    t0 = armGetSystemTick();
    __asm__ volatile("1: fcvt s0, %d1\n fcvt %d1, s0\n subs %0, %0, #1\n b.ne 1b" : "+r"(n), "+w"(d) : : "cc", "v0");
    const double convert = armTicksToNs(armGetSystemTick() - t0) / 1e7;
    std::printf("[speed] %s, processor %u MHz, loop step %.2f ns, two conversions %.2f ns\n",
                appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld", CpuHz() / 1'000'000, loop, convert);
    constexpr size_t size = 32 << 20;
    u8* heap = static_cast<u8*>(memalign(0x200000, size));
    Handle shared = 0;
    u8* view = nullptr;
    if (R_SUCCEEDED(svcCreateSharedMemory(&shared, size, Perm_Rw, Perm_Rw))) {
        virtmemLock();
        view = static_cast<u8*>(virtmemFindAslr(size + 0x200000, 0x1000));
        view = reinterpret_cast<u8*>((reinterpret_cast<u64>(view) + 0x1FFFFF) & ~0x1FFFFFull);
        if (R_FAILED(svcMapSharedMemory(shared, view, size, Perm_Rw))) view = nullptr;
        virtmemUnlock();
    }
    if (heap) { std::memset(heap, 1, size); Walks("heap", heap); }
    if (view) { std::memset(view, 1, size); Walks("shared memory", view); }
    Walks("program", reinterpret_cast<const u8*>(_start));
    if (view) svcUnmapSharedMemory(shared, view, size);
    if (shared) svcCloseHandle(shared);
    free(heap);
}

void ProfStart(unsigned gameThread) {
    if (FILE* f = std::fopen("/switch/" PRIME_FOLDER "/prof_ms.txt", "r")) { // test aid for the emulator, whose times differ
        std::fscanf(f, "%lf", &g_threshold);
        std::fclose(f);
    }
    std::thread(Sampler, static_cast<Handle>(gameThread)).detach();
}
void ProfWindow(double cpuMs) {
    if (cpuMs > g_threshold) g_level = 1; // stays set: at the raised speed the level can be as quick as a menu
    static bool walked = false;
    if (g_level && !walked) { // on the game thread, in the memory the game really uses
        walked = true;
        Walks("game memory 1", GuestFlat::gFlatGuestBase + 0x80000000u);
        Walks("game memory 2", GuestFlat::gFlatGuestBase + 0x90000000u);
    }
    std::printf("[speed] processor %u MHz, samples as %s\n", CpuHz() / 1'000'000, g_level ? "level" : "other");
}
int ProfPercent() { return g_percent; }
