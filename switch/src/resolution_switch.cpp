// Picture size: 1280x720, with smaller steps for scenes the graphics chip cannot draw in time.
// At 30 fps: 720, 630, 540 (limit 33.3 ms). With 60 fps unlocked (prime_switch_picture_sixty): 720, 675, 630, limit 16.7 ms, and
// only while the graphics chip is what makes pictures late: when the game itself needs longer, a smaller picture gains nothing.
// Aurora asks for the size (window.cpp); the deko3d layer reports each frame's GPU time (timing_read).
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <iterator>

extern "C" int kartpad_opt(const char* key, int fallback);
namespace aurora::window { void request_frame_buffer_resize(); }

namespace {
constexpr uint32_t kLines[] = {720, 675, 630, 540};
constexpr int kSteps = 4;
constexpr double kDownMs = 32.0;  // a 30 fps frame is 33.3 ms
constexpr double kUpMs = 30.0;
constexpr int kDownFrames = 3;    // more slow frames than quick ones, by this many: a step down
constexpr double kDownMs60 = 16.4, kUpMs60 = 15.8;
constexpr int kDownFrames60 = 12, kUpWait60 = 300;
constexpr int kSettle = 12;       // frames still drawn at the old size, or rebuilding copies

std::atomic<uint32_t> g_lines{0};
std::atomic<bool> g_sixty{false};
std::atomic<float> g_gameMs{0.0f};    // 60 fps: the game's own recent time per picture
std::atomic<float> g_recentMs{0.0f};  // the GPU's recent time per frame
// Below: only the thread that reads the GPU times.
int g_step = 0, g_slow = 0, g_settle = 0, g_calm = 0, g_upWait = 60, g_sinceUp = 1 << 20;
int g_unfit = 0;  // frames that would not fit at the next larger size
uint32_t g_frames[kSteps]{}, g_changes = 0, g_over = 0, g_over60 = 0, g_total = 0;
bool g_was60 = false;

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

// Prime 3 tells for every picture whether 60 fps is unlocked and how long its own work took.
extern "C" void prime_switch_picture_sixty(int on, float workMs) {
    if (workMs < 100) g_gameMs.store(g_gameMs.load(std::memory_order_relaxed) * 0.9f + workMs * 0.1f, std::memory_order_relaxed);
    g_sixty.store(on != 0, std::memory_order_relaxed);
}

extern "C" float prime_switch_gpu_ms() { return g_recentMs.load(std::memory_order_relaxed); }

extern "C" void prime_switch_gpu_frame(uint64_t ns) {
    const double ms = double(ns) / 1e6;
    ++g_frames[g_step];
    if (ms > 33.3) ++g_over;
    if (ms > 16.7) ++g_over60;
    if (ms < 100) g_recentMs.store(g_recentMs.load(std::memory_order_relaxed) * 0.95f + float(ms) * 0.05f, std::memory_order_relaxed);
    if (++g_total == 900) {
        std::printf("[picture] last 900 frames: 720 lines %u, 675 lines %u, 630 lines %u, 540 lines %u; %u size changes, GPU over 33 ms in %u, over 16.7 ms in %u\n",
                    g_frames[0], g_frames[1], g_frames[2], g_frames[3], g_changes, g_over, g_over60);
        std::fill(std::begin(g_frames), std::end(g_frames), 0);
        g_total = g_changes = g_over = g_over60 = 0;
    }
    if (Fixed()) return;
    static const int cycle = kartpad_opt("lines_cycle", 0);  // test: the next size every N frames
    if (cycle > 0) {
        if (++g_calm >= cycle) Change((g_step + 1) % kSteps);
        return;
    }
    const bool sixty = g_sixty.load(std::memory_order_relaxed);
    if (sixty != g_was60) {
        g_was60 = sixty;
        g_slow = g_calm = g_unfit = 0;
        g_upWait = sixty ? kUpWait60 : 60;
    }
    const double game = g_gameMs.load(std::memory_order_relaxed);
    const double downMs = sixty ? std::max(kDownMs60, game + 0.5) : kDownMs, upMs = sixty ? std::max(kUpMs60, game - 0.5) : kUpMs;
    const int downFrames = sixty ? kDownFrames60 : kDownFrames, firstWait = sixty ? kUpWait60 : 60;
    // 675 is a step for 60 fps alone; 540 one for 30 alone.
    const int down = sixty ? (g_step < 2 ? g_step + 1 : g_step) : (g_step == 0 ? 2 : std::min(g_step + 1, kSteps - 1));
    const int up = !sixty && g_step == 2 ? 0 : g_step - 1;
    if (g_sinceUp < 1 << 20) ++g_sinceUp;
    if (g_settle > 0) { --g_settle; return; }
    if (ms > 100) return;  // loading or a pause, not a heavy scene
    g_slow = ms > downMs ? g_slow + 1 : std::max(g_slow - 1, 0);
    if (g_slow >= downFrames && down != g_step) {
        // A step up that did not last: wait longer before the next try, so the picture does not flicker between sizes.
        g_upWait = g_sinceUp < 2 * firstWait ? std::min(g_upWait * 2, 30 * firstWait) : firstWait;
        Change(down);
        return;
    }
    if (g_step == 0) return;
    // About a quarter of the cost does not follow the pixel count (vertices, shadow maps).
    if (ms * (0.25 + 0.75 * Pixels(up) / Pixels(g_step)) > upMs) ++g_unfit;
    if (++g_calm < g_upWait) return;
    const bool fits = g_unfit * 20 <= g_calm;  // at most 1 in 20
    g_calm = g_unfit = 0;
    if (fits) { g_sinceUp = 0; Change(up); }
}
