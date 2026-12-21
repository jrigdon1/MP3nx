#define RECOMP_GAME_NATIVE_SOURCE 1
// Prime 3-only DVDLow natives (dvd_broadway.c): drive commands Prime 3 sends that Mario Kart's natives do not
// cover. Without them the guest sends the ioctl to /dev/di through IOS_IoctlAsync; the runtime has no /dev/di
// device (DVDLowInit is a native and never opens one), so the reply is an error, doTransactionCallback
// (0x804CB794) hands it to the DVD state machine, and the game ends on the DVD fatal-error screen (first boot 14).
//
// Each native answers at once with "transfer complete" (1), as the runtime's other DVDLow natives do. Told apart
// by the command byte each function writes (all at Prime 3 addresses; callback register in brackets):
//   0x804CBCF4 DVDLowOpenPartition   0x8B  (r8)      0x804CC6C4 DVDLowReset              0x8A  (r3)
//   0x804CBF5C DVDLowClosePartition  0x8C  (r3)      0x804CC840 DVDLowAudioBufferConfig  0xE4  (r5)
//   0x804CC254 DVDLowStopMotor       0xE3  (r5)      0x804CC9D4 DVDLowSetMaximumRotation 0xDD  (r4)
//   0x804CC550 DVDLowRequestError    0xE0  (r3)      0x804CCE90 DVDLowGetCoverStatus     0x7A  (r3)
// Register block at 0x805F4120: +0 immediate buffer (DVDLowGetImmBufferReg 0x804CCFF8), +4 cover register
// (DVDLowGetCoverRegister 0x804CCE80). RequestError leaves 0 (no error) in the immediate buffer; GetCoverStatus
// reports 2 (disc in, cover closed) in the cover register, as its reply callback 0x804CB84C would copy it there.
#if !defined(RECOMP_GAME_PRIME3)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif
#include <cstdint>
#include "abi_bridge.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ppc_runtime.h"

extern "C" int32_t DVD_HLE_CompleteLowCommand(uint32_t callback);

namespace {
constexpr uint32_t kLowRegs = 0x805F4120;
constexpr uint32_t kImmBuffer = kLowRegs + 0x0;
constexpr uint32_t kCoverRegister = kLowRegs + 0x4;
constexpr uint32_t kCoverStatusOut = 0x805F4140;
constexpr uint32_t kCoverClosedDiscIn = 2;
} // namespace

extern "C" int32_t P3_DVDLowOpenPartition(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t callback) {
    return DVD_HLE_CompleteLowCommand(callback);
}
PPC_NATIVE_OVERRIDE(804CBCF4, P3_DVDLowOpenPartition, int32_t,
                    (uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t cb), (a, b, c, d, e, cb));

extern "C" int32_t P3_DVDLowClosePartition(uint32_t callback) {
    return DVD_HLE_CompleteLowCommand(callback);
}
PPC_NATIVE_OVERRIDE(804CBF5C, P3_DVDLowClosePartition, int32_t, (uint32_t cb), (cb));

extern "C" int32_t P3_DVDLowStopMotor(uint32_t, uint32_t, uint32_t callback) {
    return DVD_HLE_CompleteLowCommand(callback);
}
PPC_NATIVE_OVERRIDE(804CC254, P3_DVDLowStopMotor, int32_t, (uint32_t a, uint32_t b, uint32_t cb), (a, b, cb));

extern "C" int32_t P3_DVDLowRequestError(uint32_t callback) {
    Memory::Write32(kImmBuffer, 0);
    return DVD_HLE_CompleteLowCommand(callback);
}
PPC_NATIVE_OVERRIDE(804CC550, P3_DVDLowRequestError, int32_t, (uint32_t cb), (cb));

extern "C" int32_t P3_DVDLowReset(uint32_t callback) {
    return DVD_HLE_CompleteLowCommand(callback);
}
PPC_NATIVE_OVERRIDE(804CC6C4, P3_DVDLowReset, int32_t, (uint32_t cb), (cb));

extern "C" int32_t P3_DVDLowAudioBufferConfig(uint32_t, uint32_t, uint32_t callback) {
    return DVD_HLE_CompleteLowCommand(callback);
}
PPC_NATIVE_OVERRIDE(804CC840, P3_DVDLowAudioBufferConfig, int32_t, (uint32_t a, uint32_t b, uint32_t cb), (a, b, cb));

extern "C" int32_t P3_DVDLowSetMaximumRotation(uint32_t, uint32_t callback) {
    return DVD_HLE_CompleteLowCommand(callback);
}
PPC_NATIVE_OVERRIDE(804CC9D4, P3_DVDLowSetMaximumRotation, int32_t, (uint32_t a, uint32_t cb), (a, cb));

extern "C" int32_t P3_DVDLowGetCoverStatus(uint32_t callback) {
    Memory::Write32(kCoverStatusOut, kCoverClosedDiscIn);
    Memory::Write32(kCoverRegister, kCoverClosedDiscIn);
    return DVD_HLE_CompleteLowCommand(callback);
}
PPC_NATIVE_OVERRIDE(804CCE90, P3_DVDLowGetCoverStatus, int32_t, (uint32_t cb), (cb));
