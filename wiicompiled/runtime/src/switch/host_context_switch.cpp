// HostContext for Horizon, over KartPadNX's AArch64 fiber (aarch64_fiber.*, GPL-3.0, KawaiiBunga/KartPadNX).
#if defined(__SWITCH__)
#include "host_context.h"
#include "aarch64_fiber.h"

namespace HostContext {
static kartpad_fiber* Fiber(Handle h) { return static_cast<kartpad_fiber*>(h); }
bool InitializeScheduler(Handle* scheduler) {
    if (!scheduler) return false;
    *scheduler = kartpad_fiber_init_current();
    return *scheduler != nullptr;
}
void ShutdownScheduler(Handle) {}  // the adopted thread's fiber lives as long as the thread
Handle Create(std::size_t stackSize, Entry entry, void* argument) {
    return kartpad_fiber_create(stackSize, entry, argument, nullptr);
}
void Destroy(Handle context) { if (context) kartpad_fiber_destroy(Fiber(context)); }
bool IsCurrent(Handle context) { return context != nullptr && context == kartpad_fiber_current(); }
void Switch(Handle target) { if (target && !IsCurrent(target)) kartpad_fiber_switch(Fiber(target)); }
} // namespace HostContext
#endif
