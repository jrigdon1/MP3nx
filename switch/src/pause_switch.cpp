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
constexpr u32 kTextEnd = 0x4800000;
struct Watched { const char* name; Handle handle; u64 top; };
std::array<Watched, 8> g_threads{};
std::atomic<u32> g_used{0}, g_ready{0};

constexpr int kDeep = 14, kMost = 90;
struct Sample { u32 at[kDeep]; u32 n; };
Sample g_samples[8][kMost];
int g_count[8];

bool IsReturnAddress(u64 value, u32* out) {
    const u64 off = value - reinterpret_cast<u64>(_start);
    if (off < 4 || off >= kTextEnd || (off & 3)) return false;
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
    s.at[0] = pc < kTextEnd ? static_cast<u32>(pc) : 0;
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
}
