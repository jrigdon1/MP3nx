// Prime 3-only GX natives: GX functions Prime 3's game code calls that have no Mario Kart native, or whose
// Mario Kart counterpart is a fatal stub. The native GXInit never fills the SDK's GPU register pointers
// (__cpReg 0x8067E394, __peReg 0x8067E398), so any translated SDK function that reads them must be replaced.
//
// Prime 3's frame pacing: at the end of a frame the game (0x803E9F78) arms a GPU breakpoint at the FIFO write
// pointer. On hardware the CP interrupt then calls the breakpoint callback (0x803E9820), which disables the
// breakpoint and marks the frame done; the pre-retrace callback (0x803E9848) shows the new frame and also uses
// GXGetGPStatus as a GPU-hang watchdog. Here the breakpoint is reached as soon as the queued GX work is done.
// The game also fences buffers with draw-sync tokens (0x803EC0FC / 0x803EC144) and a draw-sync callback
// (0x803E7E58).
#define RECOMP_GAME_NATIVE_SOURCE 1
#if !defined(RECOMP_GAME_PRIME3)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "abi_bridge.h"
#include "hle_stubs.h"
#include "ppc_runtime.h"
#include "memory.h"
#include "gx_worker.h"

// Definitions live in runtime/src/hle/gx (gx_stubs.cpp).
extern "C" void GX__SetDrawSync_8016e9fc(uint32_t token);
namespace aurora::gx::fifo { void drain(); }

namespace {
constexpr uint32_t kGXDataPtr = 0x80683F68;        // __GXData pointer (r2-0x2A58)
constexpr uint32_t kBreakPtAddr = 0x8067E3C0;      // r13-0x1E00, written by GXEnableBreakPt
constexpr uint32_t kBreakPtCallback = 0x8067E3C4;  // r13-0x1DFC, GXSetBreakPtCallback
constexpr uint32_t kDrawSyncCallback = 0x8067E3E8; // r13-0x1DD8, GXSetDrawSyncCallback
constexpr uint32_t kCpEnableOffset = 0x08;         // __GXData cpEnable shadow
constexpr uint32_t kCpStatusOffset = 0x0C;         // __GXData cpStatus shadow

std::atomic<uint32_t> g_drawSyncToken{0};

// Frame overlap: the worker reports tokens and the breakpoint when it really reaches them, and the game thread
// runs the callbacks at its next draw sync or frame end, standing in for the GPU interrupts. The game's fence
// query (0x803EC2C8) reads the token itself, so a loop that waits for a buffer does not depend on the callback.
// Always on for the Switch; on PC PRIME_GX_OVERLAP=1 turns it on for testing.
std::atomic<uint32_t> g_tokensReached{0};
std::atomic<uint32_t> g_breakPtsReached{0};
uint32_t g_tokensReported = 0, g_breakPtsReported = 0, g_breakPtsArmed = 0; // game thread
[[maybe_unused]] const bool g_overlapSet = [] {
#if defined(__SWITCH__)
    GxWorker::g_overlapFrames = true;
#else
    const char* value = std::getenv("PRIME_GX_OVERLAP");
    GxWorker::g_overlapFrames = value && value[0] == '1';
#endif
    return true;
}();
bool Overlap() { return GxWorker::g_overlapFrames && GxWorker::ShouldDefer(); }

uint32_t GXData() {
    try {
        return Memory::Read32(kGXDataPtr);
    } catch (...) {
        return 0;
    }
}

void UpdateCpEnable(uint32_t clear, uint32_t set) {
    const uint32_t gd = GXData();
    if (!gd) return;
    try {
        Memory::Write32(gd + kCpEnableOffset, (Memory::Read32(gd + kCpEnableOffset) & ~clear) | set);
    } catch (...) {
    }
}

uint32_t ReadGuestWord(uint32_t addr) {
    try {
        return Memory::Read32(addr);
    } catch (...) {
        return 0;
    }
}

void WriteGuestByte(uint32_t addr, uint8_t value) {
    if (!addr) return;
    try {
        Memory::Write8(addr, value);
    } catch (...) {
    }
}
} // namespace

// Runs the GPU callbacks that are due. Returns true while an armed breakpoint has not been reached.
#if !defined(__SWITCH__)
std::atomic<int> g_testDrawLagUs{0}; // PRIME_BURN
#endif
bool P3_DeliverGpuEvents(CpuContext* ctx) {
    static bool active = false;
    if (active || !GxWorker::g_overlapFrames) return false;
    active = true;
    CpuContext saved = *ctx;
    if (const uint32_t n = g_tokensReached.load(std::memory_order_acquire); n != g_tokensReported) {
        g_tokensReported = n;
        if (const uint32_t callback = ReadGuestWord(kDrawSyncCallback)) {
            ctx->gpr[3] = g_drawSyncToken.load(std::memory_order_acquire);
            InvokeIndirectCpu(callback, ctx);
        }
    }
    if (const uint32_t n = g_breakPtsReached.load(std::memory_order_acquire); n != g_breakPtsReported) {
        g_breakPtsReported = n;
        if (const uint32_t callback = ReadGuestWord(kBreakPtCallback)) {
            ctx->gpr[3] = 0;
            InvokeIndirectCpu(callback, ctx);
        }
    }
    *ctx = saved;
    active = false;
    return g_breakPtsReported != g_breakPtsArmed;
}

// GXEnableBreakPt(void* breakPt), 0x804D0AD0. Mario Kart maps its copy to a fatal stub.
extern "C" void P3_GXEnableBreakPt(CpuContext* ctx) {
    const uint32_t breakPt = ctx->gpr[3];
    try {
        Memory::Write32(kBreakPtAddr, breakPt);
    } catch (...) {
    }
    // The SDK ends with cpEnable bits 0 (FIFO breakpoint) and 1 and 5 (interrupts) set.
    UpdateCpEnable(0, 0x23u);
    // The GPU reaches the breakpoint once everything queued before it has run.
    if (Overlap()) {
        ++g_breakPtsArmed;
#if !defined(__SWITCH__)
        if (const int lag = g_testDrawLagUs.load(); lag > 0) GxWorker::Submit([lag] { const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(lag); while (std::chrono::steady_clock::now() < until) {} });
#endif
        GxWorker::Submit([] { g_breakPtsReached.fetch_add(1, std::memory_order_release); });
        GxWorker::Flush();
        return;
    }
    GxWorker::Sync();
    const uint32_t callback = ReadGuestWord(kBreakPtCallback);
    if (callback) {
        ctx->gpr[3] = 0; // the CP interrupt handler passes its OSContext; Prime 3's callback ignores it
        InvokeIndirectCpu(callback, ctx);
    }
}
PPC_NATIVE_OVERRIDE_VOID(804D0AD0, P3_GXEnableBreakPt, (CpuContext* ctx), (ctx));

// GXDisableBreakPt(void), 0x804D0B70: clears the breakpoint and its interrupt bits.
extern "C" void P3_GXDisableBreakPt() {
    UpdateCpEnable(0x22u, 0);
    try {
        Memory::Write32(kBreakPtAddr, 0);
    } catch (...) {
    }
}
PPC_NATIVE_OVERRIDE_VOID(804D0B70, P3_GXDisableBreakPt, (), ());

// GXGetGPStatus(overhi, underlow, readIdle, cmdIdle, brkpt), 0x804D08F8. The HLE FIFO never backs up and the
// breakpoint above is always reached at once, so the GPU reports idle with an empty FIFO and no breakpoint hit.
extern "C" void P3_GXGetGPStatus(uint32_t overhi, uint32_t underlow, uint32_t readIdle, uint32_t cmdIdle,
                                 uint32_t brkpt) {
    constexpr uint32_t kStatus = 0x0Eu; // underflow | read idle | command idle
    const uint32_t gd = GXData();
    if (gd) {
        try {
            Memory::Write32(gd + kCpStatusOffset, kStatus);
        } catch (...) {
        }
    }
    // Same order as the SDK: the game passes one address for the last four, so brkpt is the value it keeps.
    WriteGuestByte(overhi, 0);
    WriteGuestByte(underlow, 1);
    WriteGuestByte(readIdle, 1);
    WriteGuestByte(cmdIdle, 1);
    WriteGuestByte(brkpt, 0);
}
PPC_NATIVE_OVERRIDE_VOID(804D08F8, P3_GXGetGPStatus,
                         (uint32_t overhi, uint32_t underlow, uint32_t readIdle, uint32_t cmdIdle, uint32_t brkpt),
                         (overhi, underlow, readIdle, cmdIdle, brkpt));

// GXSetDrawSync(u16 token), 0x804D2584. Runs Mario Kart's native, then reports the token as reached once the
// work before it is done, calling the draw-sync callback as the PE token interrupt would.
// Prime 1 skins every model into the same buffer and reuses it as soon as the token is back, so the draws waiting in
// Aurora's queue must have read their vertices by then; otherwise models are drawn with the points of the next one.
extern "C" void P3_GXSetDrawSync(CpuContext* ctx) {
    const uint32_t token = ctx->gpr[3] & 0xFFFFu;
    GX__SetDrawSync_8016e9fc(token);
    if (Overlap()) {
        GxWorker::Submit([token] {
            static const int slow = [] { const char* v = std::getenv("PRIME_GX_SLOW"); return v ? std::atoi(v) : 0; }(); // test: a slow GPU
            if (slow > 0) std::this_thread::sleep_for(std::chrono::milliseconds(slow));
            aurora::gx::fifo::drain();
            g_drawSyncToken.store(token, std::memory_order_release);
            g_tokensReached.fetch_add(1, std::memory_order_release);
        });
        GxWorker::Flush(); // a fence nobody has handed over would never be reached
        P3_DeliverGpuEvents(ctx);
        return;
    }
    GxWorker::Sync();
    aurora::gx::fifo::drain();
    g_drawSyncToken.store(token, std::memory_order_release);
    const uint32_t callback = ReadGuestWord(kDrawSyncCallback);
    if (callback) {
        ctx->gpr[3] = token;
        InvokeIndirectCpu(callback, ctx);
    }
}
PPC_NATIVE_OVERRIDE_VOID(804D2584, P3_GXSetDrawSync, (CpuContext* ctx), (ctx));

// GXReadDrawSync(void), 0x804D2638: the last token the GPU reached (the SDK reads the PE token register).
extern "C" uint32_t P3_GXReadDrawSync() {
    return g_drawSyncToken.load(std::memory_order_acquire);
}
PPC_NATIVE_OVERRIDE(804D2638, P3_GXReadDrawSync, uint32_t, (), ());

// GXAbortFrame(void), 0x804D23D0, called on reset and by the game's GPU-hang recovery. The SDK resets the CP and
// PE through their registers. The HLE FIFO keeps no unread commands, so finishing the queued work is enough.
extern "C" void P3_GXAbortFrame() {
    GxWorker::Sync();
    // An aborted frame's breakpoint no longer interrupts.
    g_breakPtsReported = g_breakPtsReached.load(std::memory_order_acquire);
    g_breakPtsArmed = g_breakPtsReported;
}
PPC_NATIVE_OVERRIDE_VOID(804D23D0, P3_GXAbortFrame, (), ());

// GXInit(fifo, size), 0x804CF288. The frame end (0x803E9F78) waits 250 ms for the GPU, then takes it for hung: it
// aborts the frame and initialises GX again. Here a long frame only means the host was busy (a shader being built),
// and the abort above has let it finish. A second GXInit would put the defaults back over the game's own state: the
// display copy went from 448 to 480 lines, which left a black strip at the bottom of the screen.
extern "C" uint32_t GX__Init_8016b850(uint32_t fifoBase, uint32_t fifoSize);
extern "C" void P3_GXInit(CpuContext* ctx) {
    constexpr uint32_t kHangRecoveryReturn = 0x803EA0E4u;
    static uint32_t fifo = 0;
    if (fifo && ctx->lr == kHangRecoveryReturn) {
        std::fprintf(stderr, "[gx] a frame took over 250 ms; GX state kept\n");
        ctx->gpr[3] = fifo;
        return;
    }
    fifo = GX__Init_8016b850(ctx->gpr[3], ctx->gpr[4]);
    ctx->gpr[3] = fifo;
}
PPC_NATIVE_OVERRIDE_VOID(804CF288, P3_GXInit, (CpuContext* ctx), (ctx));
