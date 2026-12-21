// Picture size: 1280x720, with two smaller steps for scenes the graphics chip cannot draw in time.
// Aurora asks for the size (window.cpp); the deko3d layer reports each frame's GPU time (timing_read).
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <iterator>

extern "C" int kartpad_opt(const char* key, int fallback);
namespace aurora::window { void request_frame_buffer_resize(); }

namespace {
constexpr uint32_t kLines[] = {720, 630, 540};
constexpr int kSteps = 3;
constexpr double kDownMs = 32.0;  // a 30 fps frame is 33.3 ms
constexpr double kUpMs = 30.0;
constexpr int kDownFrames = 3;    // more slow frames than quick ones, by this many: a step down
constexpr int kSettle = 12;       // frames still drawn at the old size, or rebuilding copies

std::atomic<uint32_t> g_lines{0};
std::atomic<float> g_recentMs{0.0f};  // the GPU's recent time per frame
// Below: only the thread that reads the GPU times.
int g_step = 0, g_slow = 0, g_settle = 0, g_calm = 0, g_upWait = 60, g_sinceUp = 1 << 20;
int g_unfit = 0;  // frames that would not fit at the next larger size
uint32_t g_frames[kSteps]{}, g_changes = 0, g_over = 0, g_total = 0;

double Pixels(int step) { return double(kLines[step]) * kLines[step]; }

void Change(int step) {
    g_step = step;
    g_lines.store(kLines[step], std::memory_order_release);
    g_slow = g_calm = 0;
    g_unfit = 0;
    g_settle = kSettle;
    ++g_changes;
    aurora::window::request_frame_buffer_resize();
}

// perf.cfg "lines N" (448..720): a fixed size, no steps.
int Fixed() {
    static const int lines = [] { const int n = kartpad_opt("lines", 0); return n == 0 ? 0 : std::clamp(n, 448, 720); }();
    return lines;
}
}

extern "C" uint32_t prime_switch_picture_lines() {
    if (const int n = Fixed()) return uint32_t(n);
    const uint32_t n = g_lines.load(std::memory_order_acquire);
    return n ? n : kLines[0];
}

extern "C" float prime_switch_gpu_ms() { return g_recentMs.load(std::memory_order_relaxed); }

extern "C" void prime_switch_gpu_frame(uint64_t ns) {
    const double ms = double(ns) / 1e6;
    ++g_frames[g_step];
    if (ms > 33.3) ++g_over;
    if (ms < 100) g_recentMs.store(g_recentMs.load(std::memory_order_relaxed) * 0.95f + float(ms) * 0.05f, std::memory_order_relaxed);
    if (++g_total == 900) {
        std::printf("[picture] last 900 frames: 720 lines %u, 630 lines %u, 540 lines %u; %u size changes, GPU over 33 ms in %u\n",
                    g_frames[0], g_frames[1], g_frames[2], g_changes, g_over);
        std::fill(std::begin(g_frames), std::end(g_frames), 0);
        g_total = g_changes = g_over = 0;
    }
    if (Fixed()) return;
    static const int cycle = kartpad_opt("lines_cycle", 0);  // test: the next size every N frames
    if (cycle > 0) {
        if (++g_calm >= cycle) Change((g_step + 1) % kSteps);
        return;
    }
    if (g_sinceUp < 1 << 20) ++g_sinceUp;
    if (g_settle > 0) { --g_settle; return; }
    if (ms > 100) return;  // loading or a pause, not a heavy scene
    g_slow = ms > kDownMs ? g_slow + 1 : std::max(g_slow - 1, 0);
    if (g_slow >= kDownFrames && g_step + 1 < kSteps) {
        // A step up that did not last: wait longer before the next try, so the picture does not flicker between sizes.
        g_upWait = g_sinceUp < 120 ? std::min(g_upWait * 2, 1800) : 60;
        Change(g_step + 1);
        return;
    }
    if (g_step == 0) return;
    // About a quarter of the cost does not follow the pixel count (vertices, shadow maps).
    if (ms * (0.25 + 0.75 * Pixels(g_step - 1) / Pixels(g_step)) > kUpMs) ++g_unfit;
    if (++g_calm < g_upWait) return;
    const bool fits = g_unfit * 20 <= g_calm;  // at most 1 in 20
    g_calm = g_unfit = 0;
    if (fits) { g_sinceUp = 0; Change(g_step - 1); }
}
