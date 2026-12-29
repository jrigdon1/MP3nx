#pragma once

#include "abi_bridge.h"
#include "ppc_runtime.h"

// Deferred HLE dispatch (VRetrace/alarm callbacks) runs mid-function on an arbitrary translated
// caller; using its live CpuContext would let callback exit state clobber resident locals (once
// wild-read a resident r29 via postVRetrace). This models hardware save/restore: callbacks run on
// a private copy seeded from the interrupted r1/r2/r13/FP mode, made ambient via CpuContextScope.
//
// The interrupt-enable state is put back too, as the hardware's rfi does. Metroid Prime 1's sound driver (0x8043EF60) switches
// interrupts on around its mixing and returns from the AI DMA callback with them off; kept that way, no retrace, alarm or audio
// block was ever delivered again.
bool OS_HLE_InterruptsEnabled() noexcept;
extern "C" int32_t OS__RestoreInterrupts_801a65d4(int32_t level);
class GuestInterruptStateScope {
public:
    GuestInterruptStateScope() : enabled_(OS_HLE_InterruptsEnabled()) {}
    ~GuestInterruptStateScope() {
        if (OS_HLE_InterruptsEnabled() != enabled_) OS__RestoreInterrupts_801a65d4(enabled_ ? 1 : 0);
    }
    GuestInterruptStateScope(const GuestInterruptStateScope&) = delete;
    GuestInterruptStateScope& operator=(const GuestInterruptStateScope&) = delete;

private:
    bool enabled_;
};

class GuestInterruptCallbackContext {
public:
    GuestInterruptCallbackContext()
        : registers_(InterruptedRegisters()), scope_(&registers_) {}

    GuestInterruptCallbackContext(const GuestInterruptCallbackContext&) = delete;
    GuestInterruptCallbackContext& operator=(const GuestInterruptCallbackContext&) = delete;

    CpuContext* get() noexcept { return &registers_; }

private:
    GuestInterruptStateScope interruptState_;
    static CpuContext InterruptedRegisters() {
        // The ambient context is the interrupted guest thread's file. Without
        // one (host frame loop between fibers) the persistent context is the
        // only meaningful seed for r1/r2/r13.
        const CpuContext* interrupted = TryGetCpuContext();
        return interrupted != nullptr ? *interrupted : GetPersistentCpuContext();
    }

    CpuContext registers_;
    CpuContextScope scope_;
};

