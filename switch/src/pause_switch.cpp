// Finds out what long frames are made of. While frames arrive this only looks at a counter. Once a frame takes longer
// than perf.cfg `pause_ms` (100; 0: off) the named threads are stopped for an instant every few milliseconds to note
// where they are, until the frame is done; then the "[pause]" lines go to the log (switch/pause.py reads them).
// While a thread is stopped nothing here may take a lock or allocate: it may hold any of them.
#include <switch.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <thread>

extern "C" char _start[];
extern "C" int g_gxFrameCount;
extern "C" int kartpad_opt(const char* key, int fallback);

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
struct Watched { const char* name; Handle handle; u64 top; };
std::array<Watched, 8> g_threads{};
std::atomic<u32> g_used{0}, g_ready{0};

constexpr int kDeep = 14, kMost = 90;
struct Sample { u32 at[kDeep]; u32 n; };
Sample g_samples[8][kMost];
int g_count[8];

bool IsReturnAddress(u64 value, u32* out) {
    const u64 off = value - reinterpret_cast<u64>(_start);
    if (off < 4 || off >= TextEnd() || (off & 3)) return false;
    u32 insn;
    std::memcpy(&insn, _start + off - 4, 4);
    if ((insn & 0xFC000000) != 0x94000000 && (insn & 0xFFFFFC1F) != 0xD63F0000) return false;
    *out = static_cast<u32>(off);
    return true;
}

void Look(u32 i) {
    static u64 stack[384];
    const Watched& t = g_threads[i];
    if (R_FAILED(svcSetThreadActivity(t.handle, ThreadActivity_Paused))) return;
    ThreadContext ctx;
    const Result rc = svcGetThreadContext3(&ctx, t.handle);
    size_t words = 0;
    if (R_SUCCEEDED(rc) && ctx.sp < t.top) {
        words = std::min<size_t>((t.top - ctx.sp) / 8, 384);
        std::memcpy(stack, reinterpret_cast<const void*>(ctx.sp), words * 8);
    }
    svcSetThreadActivity(t.handle, ThreadActivity_Runnable);
    if (R_FAILED(rc)) return;
    Sample s{};
    const u64 pc = ctx.pc.x - reinterpret_cast<u64>(_start);
    s.at[0] = pc < TextEnd() ? static_cast<u32>(pc) : 0;
    int n = 1;
    u32 at;
    if (IsReturnAddress(ctx.lr, &at)) s.at[n++] = at;
    for (size_t w = 0; w < words && n < kDeep; ++w) if (IsReturnAddress(stack[w], &at)) s.at[n++] = at;
    for (int k = 0; k < g_count[i]; ++k)
        if (std::memcmp(g_samples[i][k].at, s.at, sizeof s.at) == 0) { ++g_samples[i][k].n; return; }
    if (g_count[i] < kMost) { s.n = 1; g_samples[i][g_count[i]++] = s; }
}

void Watch(int limitMs) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 1u << 2);
    const volatile int* frames = &g_gxFrameCount;
    const u64 start = armGetSystemTick();
    u64 since = start;
    int last = *frames, reports = 0;
    u32 looks = 0;
    for (;;) {
        svcSleepThread(looks ? 5'000'000 : 10'000'000);
        const int now = *frames;
        const u64 tick = armGetSystemTick();
        const double ms = armTicksToNs(tick - since) / 1e6;
        if (now == last) {
            if (ms < limitMs || now < 2) continue;
            const u32 threads = g_used.load();
            if (looks++ < 400) for (u32 i = 0; i < threads && i < g_threads.size(); ++i) if (g_ready.load() >> i & 1) Look(i);
            continue;
        }
        if (looks) {
            std::printf("[pause] at %.1f s: %.0f ms, frame %d, %u looks\n", armTicksToNs(since - start) / 1e9, ms, now, looks);
            for (u32 i = 0; i < g_threads.size(); ++i) {
                for (int k = 0; k < g_count[i]; ++k) {
                    char line[256];
                    int n = std::snprintf(line, sizeof line, "[pause] %s|%u", g_threads[i].name, g_samples[i][k].n);
                    for (const u32 a : g_samples[i][k].at) if (a || n < 0) n += std::snprintf(line + n, sizeof line - n, " %x", a >> 2);
                    std::printf("%s\n", line);
                }
                g_count[i] = 0;
            }
            looks = 0;
            if (++reports == 60) { std::printf("[pause] enough\n"); return; }
        }
        last = now;
        since = armGetSystemTick();
    }
}
}

// perf.cfg `draw_prof` 1: where the game and the drawing threads (gx-worker, fifo, render) spend their processor time. Each is stopped
// for an instant about 300 times a second; every 20 seconds (`draw_prof N`: N) and when the game is closed the counts go to the log as "[dp]" lines
// (switch/drawprof.py reads them), eight times at most. Only for measuring: off by default.
namespace {
constexpr u32 kDrawSlots = 1u << 15; // the game thread is spread over some 3000 functions
struct DrawSlot { u32 pc, lr, n; };
DrawSlot g_drawSlots[4][kDrawSlots];

// The game thread's call chains: its own time is spread over thousands of functions, so who called them matters.
// One look in five, room for a whole minute (until 2026-12-28 one in four and 1500: only the first 20 s of a report).
constexpr u32 kChainDepth = 24, kChainMost = 3800;
u32 g_chains[kChainMost][kChainDepth];
std::atomic<bool> g_drawProfEnd{false}, g_drawProfRuns{false};

void DrawProfile(int seconds) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 0b101);
    constexpr const char* kNames[4] = {"gx-worker", "fifo", "render", "game"};
    static char line[1024];
    static u64 stack[512];
    const volatile int* frames = &g_gxFrameCount;
    u32 looks = 0, tick = 0, chains = 0, pictures = 0, slow = 0;
    int reports = 0, last = *frames;
    u64 since = armGetSystemTick(), frameAt = since;
    int first = last;
    for (;;) {
        svcSleepThread(3'100'000 + (++tick * 7919 % 97) * 4000); // uneven, so it cannot beat with the frame rate
        ++looks;
        if (const int now = *frames; now != last) {
            const u64 t = armGetSystemTick();
            if (armTicksToNs(t - frameAt) > 42'000'000ull) ++slow; // more than two retraces
            ++pictures;
            frameAt = t;
            last = now;
        }
        for (u32 i = 0; i < g_threads.size(); ++i) {
            if (!(g_ready.load() >> i & 1)) continue;
            int which = -1;
            for (int k = 0; k < 4; ++k) if (std::strcmp(g_threads[i].name, kNames[k]) == 0) which = k;
            if (which < 0 || R_FAILED(svcSetThreadActivity(g_threads[i].handle, ThreadActivity_Paused))) continue;
            ThreadContext ctx;
            const Result rc = svcGetThreadContext3(&ctx, g_threads[i].handle);
            size_t words = 0;
            if (R_SUCCEEDED(rc) && which == 3 && tick * 7 % 31 < 6 && chains < kChainMost && ctx.sp < g_threads[i].top) {
                words = std::min<size_t>((g_threads[i].top - ctx.sp) / 8, 512);
                std::memcpy(stack, reinterpret_cast<const void*>(ctx.sp), words * 8);
            }
            svcSetThreadActivity(g_threads[i].handle, ThreadActivity_Runnable);
            if (R_FAILED(rc)) continue;
            const u64 at = ctx.pc.x - reinterpret_cast<u64>(_start), from = ctx.lr - reinterpret_cast<u64>(_start);
            const u32 pc = at < TextEnd() ? static_cast<u32>(at) : 0, lr = from < TextEnd() ? static_cast<u32>(from) : 0;
            u32 slot = (pc * 2654435761u ^ lr * 40503u) >> 17;
            for (int tries = 0; tries < 64; ++tries, slot = (slot + 1) & (kDrawSlots - 1)) {
                DrawSlot& d = g_drawSlots[which][slot];
                if (d.n == 0) d = {pc, lr, 0};
                if (d.pc == pc && d.lr == lr) { ++d.n; break; }
            }
            if (words != 0) {
                u32* c = g_chains[chains++];
                std::memset(c, 0, sizeof g_chains[0]);
                u32 n = 0, ret;
                c[n++] = pc;
                if (IsReturnAddress(ctx.lr, &ret)) c[n++] = ret;
                for (size_t w = 0; w < words && n < kChainDepth; ++w) if (IsReturnAddress(stack[w], &ret)) c[n++] = ret;
            }
        }
        const bool end = g_drawProfEnd.load();
        const u64 ns = armTicksToNs(armGetSystemTick() - since);
        if (!end && ns < static_cast<u64>(seconds) * 1'000'000'000ull) continue;
        // Only stretches where one picture in ten or more came late are written out (all of them with `draw_prof N`).
        const bool write = seconds != 20 || (slow * 10 >= pictures && pictures > 60);
        std::printf("[dp] %s, %u looks, %u of %u pictures late, %.0f s, pictures %d-%d, %u chains\n", write ? "begin" : "skipped", looks, slow, pictures, ns / 1e9, first, last, chains);
        for (int k = 0; k < 4; ++k) {
            int n = 0;
            for (DrawSlot& d : g_drawSlots[k]) {
                if (write && d.n != 0) n += std::snprintf(line + n, sizeof line - n, " %x:%x:%x", d.pc >> 2, d.lr >> 2, d.n);
                d = {};
                if (n > 900) { std::printf("[dp] %d%s\n", k, line); n = 0; }
            }
            if (n) std::printf("[dp] %d%s\n", k, line);
        }
        for (u32 c = 0; write && c < chains; ++c) {
            int n = 0;
            for (const u32 a : g_chains[c]) if (a) n += std::snprintf(line + n, sizeof line - n, " %x", a >> 2);
            std::printf("[dc]%s\n", line);
        }
        if (write) std::printf("[dp] end\n");
        looks = chains = pictures = slow = 0;
        if (write) ++reports;
        if (end || reports == 8) { g_drawProfRuns = false; return; }
        since = frameAt = armGetSystemTick();
        first = last = *frames;
    }
}
}

// Called by a thread that should be watched; it has to live as long as the game. `name` is kept.
extern "C" void prime_switch_watch_me(const char* name) {
    const u32 i = g_used.fetch_add(1);
    if (i >= g_threads.size()) return;
    MemoryInfo info{};
    u32 page;
    svcQueryMemory(&info, &page, reinterpret_cast<u64>(&info));
    g_threads[i] = {name, threadGetCurHandle(), info.addr + info.size};
    g_ready.fetch_or(1u << i);
}

void PauseWatchStart() {
    const int ms = kartpad_opt("pause_ms", 100);
    if (ms > 0) std::thread(Watch, ms).detach();
    if (const int s = kartpad_opt("draw_prof", 0); s > 0) { g_drawProfRuns = true; std::thread(DrawProfile, s == 1 ? 20 : s).detach(); }
}

// The game is being closed: let the recorder write what it has (half a second at most).
void DrawProfileFinish() {
    if (!g_drawProfRuns) return;
    g_drawProfEnd = true;
    for (int i = 0; i < 50 && g_drawProfRuns; ++i) svcSleepThread(10'000'000);
}
