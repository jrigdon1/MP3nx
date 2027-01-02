// Prime 3-only OS and WPAD natives: SDK functions Prime 3 calls that Mario Kart never does.
//
// OSProtectRange (0x804E450C, OSMemory.c): the game guards a 1 KB block with control 0 (no access) at boot
// (0x802EAEA0). It writes the memory-interface protection registers at 0xCC004000 + 4*channel, which the
// runtime does not emulate (the write faults), so the native does nothing. Memory protection only ever traps
// bugs; nothing in a working game depends on it.
//
// WPAD: at boot the game calls WPADInit and then spins on WPADGetStatus until it reads 3
// (setup done), with no delay in the loop (0x804D9894..0x804D98A0). On hardware, alarm and IPC interrupts move
// the Bluetooth stack forward during the spin; here they are only serviced at fixed points (the decrementer
// write, GKI_delay), none of which the loop reaches. Mario Kart never spins like this, so it has no such native.
//
// WPADGetStatus (0x805395F0): returns the signed byte at 0x80644BE0 + 0x708 (read with interrupts off).
// This native returns the same value, and while it is not 3 it services due alarms first (as GKI_delay does)
// and sleeps briefly, so a spin lets the host clock and the Bluetooth module advance.
#define RECOMP_GAME_NATIVE_SOURCE 1
#if !defined(RECOMP_GAME_PRIME3)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif
extern "C" void Prime3_FastPicture(double workMs); // runtime/src/hle/prime3_fast.cpp
#include "port_menu.h"
#include <set>
#include <array>
#include <atomic>
#include <random>
#include <chrono>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <thread>
#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "hle_stubs.h"
#include "isa/ppc_isa_int.h"
#include "memory.h"
#include "ppc_runtime.h"
#include "runtime_log.h"

namespace {
constexpr uint32_t kWpadStatus = 0x80644BE0 + 0x708;
constexpr int32_t kWpadStateSetup = 3;

int32_t ReadWpadStatus() {
    return static_cast<int8_t>(Memory::Read8(kWpadStatus));
}
} // namespace

extern "C" uint32_t P3_WPADGetStatus() {
    int32_t status = ReadWpadStatus();
    if (status != kWpadStateSetup) {
        OS_HLE_ProcessAlarms(32);
        std::this_thread::sleep_for(std::chrono::microseconds(500));
        status = ReadWpadStatus();
    }
    return static_cast<uint32_t>(status);
}

extern "C" void P3_OSProtectRange(uint32_t channel, uint32_t address, uint32_t size, uint32_t control) {
    static bool logged = false;
    if (!logged) {
        logged = true;
        RT_LOG(RT_TAG_OS) << "OSProtectRange(" << channel << ", 0x" << std::hex << address << ", 0x" << size
                          << ", " << std::dec << control << ") ignored (no memory protection)" << std::endl;
    }
}

PPC_NATIVE_OVERRIDE_VOID(804E450C, P3_OSProtectRange,
                         (uint32_t channel, uint32_t address, uint32_t size, uint32_t control),
                         (channel, address, size, control));
PPC_NATIVE_OVERRIDE(805395F0, P3_WPADGetStatus, uint32_t, (), ());

// ---- Frame end 0x803E9F78: deliver due video retraces first (first boot 21-33). ----
// The game paces frames itself: the GX breakpoint callback (0x803E9820) sets state 1, the pre-retrace callback
// (0x803E9848) shows the new frame and sets state 2, the post-retrace callback (0x803E9968) counts the frame
// down (counter 0x8067DEC8). The frame end waits (yielding, up to 250 ms) for the counter to reach 0, else it
// aborts the frame and re-initializes GX. On hardware the VI interrupt runs the callbacks; here retraces are
// only advanced when the scheduler idles or the game calls a VI wait, which Prime 3 never does, so no callback
// ran at all and every frame timed out. A wrapper on OSYieldThread did not help: the wait's direct call to it
// is dispatched statically and never reaches a wrapper. The frame end itself is reached through the registry.
// Counter 0x8067DEC8 is r13-0x22F8, state 0x8067DECC.
bool P3_DeliverGpuEvents(CpuContext* ctx); // prime3_gx_natives.cpp
uint32_t VI_HLE_RetraceCount();
double VI_HLE_TakeHeldMs();
#if defined(__SWITCH__)
extern "C" int kartpad_opt(const char* key, int fallback);
extern "C" void prime_switch_picture_sixty(int on, float workMs);
extern "C" float prime_switch_gpu_ms();
extern "C" int prime_switch_handheld();
extern "C" unsigned prime_switch_cpu_mhz();
#endif

// Even frames. Where a scene cannot be held at 60 frames a second, the game shows some for one retrace and some for
// two, which looks worse than a steady 30. After a run of late frames every frame gets two retraces, until there has
// been room for 60 for a while; a return that fails makes the next one wait longer. Switch only (perf.cfg `steady` 0:
// off, 2: always 30 in handheld mode, which saves battery; "60 fps" on the options screen comes before all of these); PRIME_STEADY=1 tries it on the PC.
namespace {
class EvenFrames {
public:
    // Retraces the frame that is about to end needed by itself; returns how many it should get.
    uint32_t Next(uint32_t needed, double workMs) {
        static const bool on = [] {
#if defined(__SWITCH__)
            return true; // `steady 0` only sets what the options screen starts with
#else
            return std::getenv("PRIME_STEADY") != nullptr;
#endif
        }();
        if (const bool unlocked = PortMenu::Get().fps60 != 0; unlocked != m_unlocked) { // may change while playing
            m_unlocked = unlocked;
            m_frames = m_late = 0;
            m_wait = 90;
            Change(!unlocked);
        }
#if defined(__SWITCH__)
        prime_switch_picture_sixty(m_unlocked, static_cast<float>(workMs)); // the picture's size follows the limit
#endif
        if (m_unlocked) {
            if (needed > 8) return 0;
            ++m_pictures;
            m_work += workMs;
            if (needed > 1) ++m_missed;
            if (needed > 1 && workMs < 15.0) ++m_notGame;
            if (m_pictures == 600) Report();
            return 0;
        }
        if (!on) return 0;
#if !defined(__SWITCH__)
        static const bool always = std::getenv("PRIME_STEADY")[0] == '2'; // 30 at all times, as on the Switch
        if (always) return 2;
#endif
        if (needed > 8) return m_steady ? 2 : 0; // loading or a pause
        ++m_pictures;
        m_work += workMs;
        if (needed > (m_steady ? 2u : 1u)) ++m_missed;
        if (m_pictures == 600) Report();
#if defined(__SWITCH__)
        static const int mode = [] { const int v = kartpad_opt("steady", 1); return v == 0 ? 1 : v; }();
        if (mode == 2 && prime_switch_handheld()) return 2;
        // At the system's own 1020 MHz play never holds 60: every try at it was a second or so of uneven frames,
        // which the user saw as stutters. Only a faster processor (or `steady 3`) tries for 60.
        if (mode == 1 && prime_switch_cpu_mhz() <= 1100) {
            if (!m_steady) Change(true);
            return 2;
        }
#endif
        ++m_frames;
        ++m_sinceChange;
#if defined(__SWITCH__)
        // A test of 60 at the system's own speed (`steady 3`): a picture at 30 holds two game steps, one at 60 a single one and
        // about 0.65 of the work, so what it needed at 30 says little by itself. Tries come back after 10 s at most.
        if (mode == 3) {
            if (m_steady ? workMs * 0.65 > 14.5 : needed > 1) ++m_late;
            if (!m_steady && m_frames >= 60) {
                if (m_late >= 12) {
                    m_wait = m_sinceChange <= 180 ? std::min(m_wait * 2, 300u) : 60u;
                    Change(true);
                }
                m_frames = m_late = 0;
            } else if (m_steady && m_frames >= m_wait) {
                if (m_late * 10 <= m_frames) Change(false);
                m_frames = m_late = 0;
            }
            return m_steady ? 2 : 0;
        }
#endif
        if (needed > 1) ++m_late;
#if defined(__SWITCH__)
        else if (m_steady && prime_switch_gpu_ms() > 14.5f) ++m_late; // the GPU would not keep up
#endif
        if (!m_steady && m_frames >= 60) {
            if (m_late >= 12) {
                m_wait = m_sinceChange <= 180 ? std::min(m_wait * 2, 1800u) : 90u;
                Change(true);
            }
            m_frames = m_late = 0;
        } else if (m_steady && m_frames >= m_wait) {
            if (m_late * 50 <= m_frames) Change(false);
            m_frames = m_late = 0;
        }
        return m_steady ? 2 : 0;
    }

private:
    void Report() {
        if (m_pictures != 0 && m_lines++ < 400)
            std::printf("[pace] %s: %u pictures, game work %.1f ms each, %u too late (%u with the game itself in time)\n", m_steady ? "30" : "60", m_pictures,
                        m_work / m_pictures, m_missed, m_notGame);
        m_pictures = m_missed = m_notGame = 0;
        m_work = 0;
    }
    void Change(bool steady) {
        Report();
        m_steady = steady;
        m_sinceChange = 0;
        if (m_lines++ < 400) std::printf("[pace] %s\n", steady ? "steady 30" : "up to 60");
    }
    bool m_steady = false, m_unlocked = false;
    uint32_t m_frames = 0, m_late = 0, m_sinceChange = 1u << 20, m_wait = 90, m_lines = 0;
    uint32_t m_pictures = 0, m_missed = 0, m_notGame = 0;
    double m_work = 0;
};
}
extern "C" void Prime3_LookFrame(); // prime3_look_natives.cpp

// Why frames come late, once per 240 frames ("[late]" in the log): the game's own work between two frame ends, and how
// long after that the drawing threads reached the frame's breakpoint. A frame has 33.3 ms (two retraces).
namespace {
struct LateFrames {
    int frames = 0, late = 0, game = 0, drawing = 0, other = 0, after = 0;
    double work = 0, workMax = 0, wait = 0, waitMax = 0;
    void Add(double workMs, double waitMs, uint32_t retraces) {
        if (retraces > 12) return; // loading or a pause
        ++frames;
        work += workMs; workMax = std::max(workMax, workMs);
        wait += waitMs; waitMax = std::max(waitMax, waitMs);
        if (waitMs > 0.5) ++after;
        if (retraces > 2) {
            ++late;
            ++(workMs > 33.0 ? game : workMs + waitMs > 32.0 ? drawing : other);
        }
        if (frames < 240) return;
        std::printf("[late] of 240 frames %d late: game itself %d, waiting for drawing %d, other %d; game work %.1f ms "
                    "(max %.1f), drawing done after it in %d frames, %.2f ms on average (max %.1f)\n",
                    late, game, drawing, other, work / frames, workMax, after, wait / frames, waitMax);
        *this = {};
    }
};
}

// One picture ahead (on by default, perf.cfg `picture_ahead 0` = off; PC: off, PRIME_AHEAD=1 = on; only with the 60 fps option). The game waits at a frame end until the
// former picture is on the screen, although its drawing is done. In heavy scenes that wait is skipped: the former picture counts
// as shown once the GPU has reached its breakpoint, by running the game's two retrace callbacks at once. Never more than one
// picture ahead of the retraces, so the game cannot run faster than the screen, and light scenes keep their short delay.
#if !defined(__SWITCH__)
extern std::atomic<int> g_testDrawLagUs; // prime3_gx_natives.cpp
#endif
namespace {
struct PictureAhead {
    uint32_t slot = 0, early = 0, pictures = 0, late = 0; double work = 0, waited = 0, average = 0; std::chrono::steady_clock::time_point since{};
    bool heavy = false; uint32_t changes = 0;
    static bool On() {
#if defined(__SWITCH__)
        static const bool on = kartpad_opt("picture_ahead", 1) != 0;
        return on && PortMenu::Get().fps60 != 0;
#else
        static const bool on = [] { const char* v = std::getenv("PRIME_AHEAD"); return v && v[0] == '1'; }();
        return on;
#endif
    }
    // At a frame end, once the GPU is done with the former picture.
    void Try(CpuContext* ctx) {
        constexpr uint32_t kCount = 0x8067DEC8u, kState = 0x8067DECCu;
        if (!On() || !heavy || Memory::Read32(kCount) != 1 || Memory::Read32(kState) != 1) return;
        const uint32_t now = VI_HLE_RetraceCount(), shown = std::max(slot + 1, now + 1);
        if (shown > now + 1) return; // one is waiting for the screen already
        slot = shown;
        ++early;
        CpuContext saved = *ctx;
        InvokeIndirectCpu(0x803E9848u, ctx); // before the retrace: the finished picture is the next to be shown
        InvokeIndirectCpu(0x803E9968u, ctx); // after it: counts it down
        *ctx = saved;
    }
    void Add(double workMs, double waitMs, uint32_t retraces) {
        average += (std::min(workMs, 40.0) - average) * 0.05;
        const bool was = heavy;
        heavy = average >= (heavy ? 12.0 : 14.0); // a gap between on and off: every change costs a picture
        changes += heavy != was;
#if !defined(__SWITCH__)
        static const bool log = std::getenv("PRIME_BURN") != nullptr;
        if (!log) return;
        const auto now = std::chrono::steady_clock::now();
        if (pictures == 0) since = now;
        ++pictures; work += workMs; waited += waitMs; late += retraces > 1;
        if (pictures == 301) {
            std::fprintf(stderr, "[ahead] %s: %.1f pictures a second, work %.1f ms, waited %.1f ms, %u of 300 late, %u shown early\n", On() ? "on" : "off",
                         300 * 1000.0 / std::chrono::duration<double, std::milli>(now - since).count(), work / pictures, waited / pictures, late, early);
            pictures = late = early = 0; work = waited = 0;
        }
#else
        ++pictures; work += workMs; waited += waitMs; late += retraces > 1;
        if (pictures == 600) { // for the log: only when it did something
            if (early) std::printf("[ahead] of 600 pictures %u shown early, %u late; work %.1f ms, waited %.1f ms; switched %u times\n", early, late, work / 600, waited / 600, changes);
            pictures = late = early = changes = 0; work = waited = 0;
        }
#endif
    }
} g_ahead;
#if !defined(__SWITCH__)
// PC test, PRIME_BURN=picture,step,spread,lag (ms): as slow as the console: every picture takes `picture` plus `step` for each
// 1/60 s gone by, with a slowly changing extra; the drawing threads are `lag` ms behind.
void Burn(std::chrono::steady_clock::time_point left) {
    static const auto v = [] { std::array<double, 4> a{}; if (const char* e = std::getenv("PRIME_BURN")) std::sscanf(e, "%lf,%lf,%lf,%lf", &a[0], &a[1], &a[2], &a[3]); return a; }();
    if (v[0] <= 0) return;
    static const double only = [] { const char* e = std::getenv("PRIME_BURN_FOR"); return e ? std::atof(e) : 0.0; }(); // seconds, then light
    static const auto first = std::chrono::steady_clock::now();
    if (only > 0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - first).count() > only) { g_testDrawLagUs = 0; return; }
    g_testDrawLagUs = static_cast<int>(v[3] * 1000);
    using Clock = std::chrono::steady_clock;
    static std::minstd_rand dice(7); static std::normal_distribution<double> normal;
    static double owed = 0, extra = 0; static Clock::time_point begun = Clock::now();
    owed += std::min(200.0, std::chrono::duration<double, std::milli>(left - begun).count()); begun = left;
    int steps = 0;
    while (owed >= 1000.0 / 60) { owed -= 1000.0 / 60; ++steps; }
    extra = 0.97 * extra + normal(dice) * v[2] * 0.24;
    const auto until = left + std::chrono::microseconds(static_cast<int64_t>(1000 * std::max(3.0, v[0] + v[1] * steps + extra + normal(dice) * v[2] * 0.5)));
    while (Clock::now() < until) {}
}
#endif
}

extern "C" void Prime3_FrameEnd_803e9f78(CpuContext* ctx)
{
    Prime3_LookFrame();

#if defined(__SWITCH__)
    // Test aid, perf.cfg `test_slow N`: every picture takes N ms longer, as in a scene that is too heavy.
    static const int testSlow = kartpad_opt("test_slow", 0);
    static const int testSlowFor = kartpad_opt("test_slow_for", 0); // only for the first N seconds
    static const auto testBegun = std::chrono::steady_clock::now();
    if (testSlow > 0 && (testSlowFor == 0 || std::chrono::steady_clock::now() - testBegun < std::chrono::seconds(testSlowFor))) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(testSlow);
        while (std::chrono::steady_clock::now() < until) {}
    }
#endif
    static const ::GuestFunctions::Entry frameEnd = ::GuestFunctions::BaseTranslation(0x803E9F78u);
    // The wait below would otherwise spin without retraces: wait here (at most ~100 ms) for the retrace that
    // counts the last frame down, as the game would on hardware.
    //
    // Each pass also yields (the game's OSYieldThread, 0x804E6E14): guest sleeps (OSSleepTicks) are woken only
    // inside SelectThread, which Mario Kart reaches every frame through its VI wait and Prime 3 never did once
    // this wrapper took over the wait, so the yield lets the loader threads (priorities 0 and 8, asleep in
    // 0x8041E8E8) run on time. (First boot 28 blamed a menu stall on their absence; that stall was the pointer
    // missing the Normal button, so the yield is a precaution, not a proven fix.)
    //
    // Audio DMA blocks are also delivered here: the runtime pumps them from the scheduler's idle loop and
    // Mario Kart's VI wait, and Prime 3 reaches neither, so without this the AI DMA callback never ran, AX
    // and FMOD never advanced, and there was no sound.
    static const ::GuestFunctions::Entry yieldThread = ::GuestFunctions::BaseTranslation(0x804E6E14u);
    // Where a long frame end goes (Switch pauses, build 22): time in the GPU callbacks, retraces, audio, the guest
    // threads run by the yield and sleeping, and when the GX breakpoint was reached.
    using Clock = std::chrono::steady_clock;
    static Clock::time_point left = Clock::now(); // when the last frame end was left
#if !defined(__SWITCH__)
    Burn(left);
#endif
    const auto t0 = Clock::now();
    double msDeliver = 0, msRetrace = 0, msAudio = 0, msYield = 0, msSleep = 0, msLongestYield = 0, msBusyUntil = -1;
    int passes = 0;
    const uint32_t retraceStart = VI_HLE_RetraceCount();
    const int32_t counterStart = static_cast<int32_t>(Memory::Read32(0x8067DEC8u));
    auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    // Without the time the runtime held the game for the screen at a present: with a picture ahead the wait lies there, and counted
    // as work it kept picture_ahead on in light scenes (log 17: 599 of 600 pictures, real work 7 ms).
    double held = VI_HLE_TakeHeldMs();
#if !defined(__SWITCH__)
    static const bool asBefore = std::getenv("PRIME_COUNT_HELD") != nullptr; // test: as before
    if (asBefore) held = 0;
#endif
    const double workMs = std::max(0.0, ms(left, t0) - held);
    auto pass = [&](bool sleep) -> bool {
        auto a = Clock::now();
        if (sleep) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); auto b = Clock::now(); msSleep += ms(a, b); a = b; }
        const bool busy = P3_DeliverGpuEvents(ctx);
        auto b = Clock::now(); msDeliver += ms(a, b);
        if (!busy && msBusyUntil < 0) msBusyUntil = ms(t0, b);
        VI_HLE_ProcessRetracesDeferred(8);
        auto c = Clock::now(); msRetrace += ms(b, c);
        Audio_HLE_PollDeferred();
        auto d = Clock::now(); msAudio += ms(c, d);
        yieldThread(ctx);
        const double y = ms(d, Clock::now()); msYield += y; msLongestYield = std::max(msLongestYield, y);
        ++passes;
        return busy;
    };
    bool gpuBusy = pass(false);
    if (!gpuBusy) g_ahead.Try(ctx);
    // Up to 100 passes for the retrace that counts the frame down, counted from when the GPU reached the
    // breakpoint (at most 1000 while it is still busy). The limit used to be re-read each pass, so a breakpoint
    // reached after pass 100 ended the wait at once: no retrace counted the frame, the game spun on to its 250 ms
    // timeout and reset GX (log 35: three 250 ms+ frames, pauses of 388 and 454 ms).
    for (int i = 0, idle = gpuBusy ? 0 : 1;
         i < 1000 && idle <= 100 && static_cast<int32_t>(Memory::Read32(0x8067DEC8u)) > 0; ++i) {
        gpuBusy = pass(true);
        if (!gpuBusy) { ++idle; g_ahead.Try(ctx); }
    }
    if (const double total = ms(t0, Clock::now()); total > 100) {
        static int lines = 0;
        if (lines++ < 60)
            std::printf("[frameend] %.0f ms: gpu callbacks %.0f (breakpoint %s %.0f ms), retraces %.0f (%u went by), "
                        "audio %.0f, guest threads %.0f (longest %.0f), sleep %.0f, %d passes, counter %d -> %d\n",
                        total, msDeliver, msBusyUntil < 0 ? "not reached by" : "reached at",
                        msBusyUntil < 0 ? total : msBusyUntil, msRetrace, VI_HLE_RetraceCount() - retraceStart, msAudio,
                        msYield, msLongestYield, msSleep, passes, counterStart,
                        static_cast<int32_t>(Memory::Read32(0x8067DEC8u)));
    }
    static EvenFrames even;
    static uint32_t last = VI_HLE_RetraceCount();
    static LateFrames lateFrames;
    lateFrames.Add(workMs, msBusyUntil < 0 ? ms(t0, Clock::now()) : msBusyUntil, VI_HLE_RetraceCount() - last);
    Prime3_FastPicture(workMs);
    g_ahead.Add(workMs, ms(t0, Clock::now()), VI_HLE_RetraceCount() - last);
    const uint32_t retraces = even.Next(VI_HLE_RetraceCount() - last, workMs);
    for (int i = 0; i < 40 && VI_HLE_RetraceCount() - last < retraces; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        P3_DeliverGpuEvents(ctx);
        VI_HLE_ProcessRetracesDeferred(8);
        Audio_HLE_PollDeferred();
        yieldThread(ctx);
    }
    last = VI_HLE_RetraceCount();
    VI_HLE_TakeHeldMs();
    left = Clock::now();
    frameEnd(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x803E9F78, Prime3_FrameEnd_803e9f78, "Prime3 frame end: deliver due retraces");

// Timer and completion callbacks run on the current thread's own registers, as a call would. Where the game itself is
// about to go on with those registers they have to be put back: a timer that fired during a save left something else in
// r3, and the save-file wait read from address 0x3FF00014 (log 37, crash at the gunship).
static void Prime3_ServiceCallbacks(CpuContext* ctx)
{
    const CpuContext before = *ctx;
    OS_HLE_ProcessAlarms(32);
    static const bool test = std::getenv("PRIME_CLOBBER_TEST") != nullptr; // as if a timer had fired every time
    if (test) ctx->gpr[3] = 0x3FF00000u;
    if (ctx->gpr[3] != before.gpr[3]) {
        static int lines[2] = {};
        const bool save = before.gpr[3] != 0; // the save-file wait, with the file in r3; else the resource poll
        if (lines[save]++ < 5)
            std::printf("[callbacks] %s: registers put back after a timer (r3 %08X -> %08X)\n", save ? "save file" : "resource", ctx->gpr[3], before.gpr[3]);
    }
    *ctx = before;
}

// ---- Resource poll 0x803BB9F0: deliver queued IOS callbacks while a load blocks on it (first boot 22-24). ----
// The blocking resource get (0x803BA3FC) loops on this poll with no yield until the resource's request is done.
// At boot the request is the save manager's (completion check 0x803F9F28), which finishes only when its NAND
// callback runs. On hardware the IPC interrupt delivers it during the spin; here queued IOS callbacks run only
// from OS_HLE_ProcessAlarms, which the loop never reaches, so the boot hung. When the poll says "not done yet",
// the wrapper services due alarms and queued callbacks (as WPADGetStatus above does).
extern "C" void Prime3_ResourcePoll_803bb9f0(CpuContext* ctx)
{
    static const ::GuestFunctions::Entry poll = ::GuestFunctions::BaseTranslation(0x803BB9F0u);
    poll(ctx);
    if (ctx->gpr[3] == 0) {
        Prime3_ServiceCallbacks(ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x803BB9F0, Prime3_ResourcePoll_803bb9f0, "Prime3 resource poll: deliver queued IOS callbacks");

// ---- Save-file wait 0x803FA688: deliver queued NAND callbacks while it waits (press A on the title). ----
// The save manager's file object keeps a NAND command block at +20 whose user data (NANDGetUserData, +0) is
// non-zero while an async request is out; its callback clears it. The wait loops on that word, stopping early
// on an error status at +16 (0x803FA2DC: not 0 and not -127), and calls OSYieldThread between checks. As with
// the resource poll above, queued IOS callbacks run only from OS_HLE_ProcessAlarms, which the loop never
// reaches, so after A on the title screen the game sat on a black screen. This wrapper services alarms and
// queued callbacks until the request is done, then lets the game's own wait return.
extern "C" void Prime3_SaveFileWait_803fa688(CpuContext* ctx)
{
    static const ::GuestFunctions::Entry wait = ::GuestFunctions::BaseTranslation(0x803FA688u);
    const uint32_t file = ctx->gpr[3];
    for (;;) {
        if (Memory::Read32(file + 20) == 0) break;
        const int32_t status = static_cast<int32_t>(Memory::Read32(file + 16));
        if (status != 0 && status != -127) break;
        Prime3_ServiceCallbacks(ctx);
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    wait(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x803FA688, Prime3_SaveFileWait_803fa688, "Prime3 save-file wait: deliver queued NAND callbacks");

// ---- FMOD file read 0x80332E8C: do not sleep for a disc read that has already finished (gunship radio). ----
// FMOD's file-read callback starts an asynchronous disc read (0x803E7B74), then suspends its own thread; the
// completion callback 0x80333228 (r5 = the thread) resumes it. Here the read completes inside the call that
// starts it, so the resume found the thread still running and did nothing, and the thread then suspended itself
// for good: every sound opened with FMOD_NONBLOCKING stayed "loading" and the radio voice never played.
// The game asks "are reads being cancelled?" (0x80332D60) right before the suspend and skips it on a non-zero
// answer, then asks again after it to learn the real state. So a completion that came early is remembered, and
// only that first question (return address 0x80332FF0) is answered with "skip".
static std::set<uint32_t>& Prime3_EarlyFileReads()
{
    static std::set<uint32_t> threads;
    return threads;
}

extern "C" void Prime3_FileReadDone_80333228(CpuContext* ctx)
{
    static const ::GuestFunctions::Entry done = ::GuestFunctions::BaseTranslation(0x80333228u);
    const uint32_t thread = ctx->gpr[5];
    if (thread != 0 && static_cast<int32_t>(Memory::Read32(thread + 0x2CCu)) <= 0) {
        Prime3_EarlyFileReads().insert(thread);
    }
    done(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80333228, Prime3_FileReadDone_80333228, "Prime3 FMOD file read done: note early completion");

extern "C" void Prime3_FileReadCancelled_80332d60(CpuContext* ctx)
{
    static const ::GuestFunctions::Entry cancelled = ::GuestFunctions::BaseTranslation(0x80332D60u);
    const uint32_t lr = ctx->lr;
    cancelled(ctx);
    if (lr != 0x80332EB0u && lr != 0x80332FF0u) return;
    // 0x80332EB0 is the check at the start of a read: forget anything left over from an earlier one.
    const bool early = Prime3_EarlyFileReads().erase(Memory::Read32(0x800000E4u)) != 0;
    if (lr == 0x80332FF0u && early && ctx->gpr[3] == 0) {
        ctx->gpr[3] = 1;
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80332D60, Prime3_FileReadCancelled_80332d60, "Prime3 FMOD file read: skip the wait when already done");
