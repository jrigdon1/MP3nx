// The flat 4 GiB guest address space on Horizon. The way it is backed (shared-memory objects mapped at several
// addresses, aligned to 32 MiB so the kernel can use block mappings) is KartPadNX's
// (switch/src/runtime/guest_flat_memory_switch.cpp, GPL-3.0). Two things differ here:
//  - Banks are cut into 32 MiB objects inside this file, so the runtime's region list is the same on every platform.
//  - There is no second host alias: nothing is protected here, so the guest view is also the host view.
// There is no fault interception: an access outside every region (MMIO reads included) is a crash, not a report,
// deferred (EFB) reads are only honoured by the checked Memory:: path, and executable writes are not reported.
#if defined(__SWITCH__)
#define MKW_FLAT_GUEST_BASE_STORAGE 1
#include "guest_flat_memory.h"

#include <switch.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

namespace GuestFlat {
__attribute__((visibility("hidden"))) uint8_t* gFlatGuestBase = nullptr;

namespace {
constexpr uint64_t kGranularity = 0x10000;
constexpr uint64_t kAlign = 0x2000000;  // 32 MiB: the largest block Horizon maps
constexpr uint64_t kSlice = 0x2000000;

struct Object {
    Handle handle = INVALID_HANDLE;
    uint64_t size = 0;
    void* heap = nullptr;    // the pages behind it
    void* process = nullptr; // set when the kernel has no shared memory for us (the Eden emulator)
};
std::mutex g_mutex;
std::vector<RegionRequest> g_regions;
std::map<std::pair<int, uint32_t>, Object> g_objects;  // (backing, offset of the slice in its bank)

uint64_t RoundUp(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

uint32_t BankOffset(const RegionRequest& r) {
    switch (r.backing) {
    case Backing::Mem1: return r.base & 0x01FFFFFFu;
    case Backing::Mem2: return r.base & 0x0FFFFFFFu;
    default: return r.base;
    }
}

[[noreturn]] void Fail(const char* what, uint32_t guest, uint64_t size, Result rc) {
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    char text[256];
    std::snprintf(text, sizeof text, "guest memory: %s failed for 0x%08x +0x%llx (rc=0x%x, applet type %d, %llu of %llu MiB used)",
                  what, guest, static_cast<unsigned long long>(size), rc, static_cast<int>(appletGetAppletType()),
                  static_cast<unsigned long long>(used >> 20), static_cast<unsigned long long>(total >> 20));
    throw std::runtime_error(text);
}

// A real handle to this process: homebrew loaders do not always pass one, so we send ourselves the pseudo handle over
// a session, and the kernel turns it into a real one on arrival (as in D:/TurokEvo/switch/src/nx_mman.c).
Handle g_session = 0;
Handle g_self = 0;
void ReceiveSelf(void*) {
    s32 index = 0;
    hipcMakeRequestInline(armGetTls());
    if (R_SUCCEEDED(svcReplyAndReceive(&index, &g_session, 1, 0, UINT64_MAX))) {
        const HipcParsedRequest r = hipcParseRequest(armGetTls());
        if (r.meta.num_copy_handles) g_self = r.data.copy_handles[0];
    }
    svcCloseHandle(g_session);
}
Handle OwnProcess() {
    if (g_self) return g_self;
    const Handle given = envGetOwnProcessHandle();
    if (given != INVALID_HANDLE && given != 0) return g_self = given;
    Handle client = 0;
    Thread thread{};
    if (R_FAILED(svcCreateSession(&g_session, &client, 0, 0)) ||
        R_FAILED(threadCreate(&thread, ReceiveSelf, nullptr, nullptr, 0x4000, 0x2C, -2))) return 0;
    threadStart(&thread);
    hipcMakeRequestInline(armGetTls(), .num_copy_handles = 1).copy_handles[0] = CUR_PROCESS_HANDLE;
    svcSendSyncRequest(client);
    threadWaitForExit(&thread);
    threadClose(&thread);
    svcCloseHandle(client);
    return g_self;
}

// Eden has no svcCreateSharedMemory. There, heap pages become process memory, which can be mapped any number of times.
// Slower on a console than shared memory (no large blocks), so it is only the fallback.
void* ProcessBacking(uint32_t guest, uint64_t size, void*& pages) {
    void* heap = memalign(0x10000, size);
    pages = heap;
    if (!heap) Fail("allocating heap pages", guest, size, 0);
    virtmemLock();
    void* at = virtmemFindAslr(size, 0x10000);
    if (at) virtmemAddReservation(at, size);
    virtmemUnlock();
    if (!at) Fail("finding address space", guest, size, 0);
    const Handle self = OwnProcess();
    Result rc = svcMapProcessCodeMemory(self, reinterpret_cast<u64>(at), reinterpret_cast<u64>(heap), size);
    if (R_FAILED(rc)) Fail("svcMapProcessCodeMemory", guest, size, rc);
    rc = svcSetProcessMemoryPermission(self, reinterpret_cast<u64>(at), size, Perm_Rw);
    if (R_FAILED(rc)) Fail("svcSetProcessMemoryPermission", guest, size, rc);
    return at;
}

// Can shared memory be mapped twice by its own process, with both views showing the same bytes? Decided once, before
// the guest's memory is built, because half a layout cannot change its mind.
bool SharedMemoryWorks() {
    constexpr uint64_t size = 0x200000;
    Handle handle = 0;
    uint8_t* view[2] = {};
    bool mapped[2] = {};
    const char* step = "svcCreateSharedMemory";
    Result rc = svcCreateSharedMemory(&handle, size, Perm_Rw, Perm_Rw);
    for (int i = 0; i < 2 && R_SUCCEEDED(rc); ++i) {
        step = i ? "second svcMapSharedMemory" : "svcMapSharedMemory";
        virtmemLock();
        view[i] = static_cast<uint8_t*>(virtmemFindAslr(size, kGranularity));
        rc = view[i] ? svcMapSharedMemory(handle, view[i], size, Perm_Rw) : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        mapped[i] = R_SUCCEEDED(rc);
        virtmemUnlock();
    }
    bool good = R_SUCCEEDED(rc);
    if (good) {
        *reinterpret_cast<volatile uint32_t*>(view[0] + 0x1234) = 0x50524D33;
        good = *reinterpret_cast<volatile uint32_t*>(view[1] + 0x1234) == 0x50524D33;
        step = "comparing the two views";
    }
    for (int i = 0; i < 2; ++i) if (mapped[i]) svcUnmapSharedMemory(handle, view[i], size);
    if (handle) svcCloseHandle(handle);
    if (good) std::fprintf(stderr, "[mem] using shared memory\n");
    else std::fprintf(stderr, "[mem] %s: 0x%x, using process memory instead\n", step, rc);
    return good;
}

void Reserve() {
    // Guards on both sides: base + displacement of a garbage pointer near 0 or 4 GiB then faults.
    constexpr uint64_t span = kGranularity + kGuestSpaceSize + kGranularity;
    virtmemLock();
    void* raw = virtmemFindAslr(span + kAlign, 0);
    uint64_t base = 0;
    VirtmemReservation* reservation = nullptr;
    if (raw) {
        base = RoundUp(reinterpret_cast<uint64_t>(raw) + kGranularity, kAlign);
        reservation = virtmemAddReservation(reinterpret_cast<void*>(base - kGranularity), span);
    }
    virtmemUnlock();
    if (!reservation) Fail("reserving 4 GiB of address space", 0, span, 0);
    gFlatGuestBase = reinterpret_cast<uint8_t*>(base);
}
} // namespace

bool IsActive() { return !g_regions.empty(); }

void Initialize(const std::vector<RegionRequest>& regions) {
    std::lock_guard lock(g_mutex);
    if (!g_regions.empty()) {
        const bool same = std::equal(g_regions.begin(), g_regions.end(), regions.begin(), regions.end(),
            [](const auto& a, const auto& b) { return a.base == b.base && a.size == b.size && a.backing == b.backing; });
        if (!same) throw std::runtime_error("The guest address space is mapped once; a second layout was requested.");
        for (const auto& r : g_regions) std::memset(gFlatGuestBase + r.base, 0, r.size);
        return;
    }
    Reserve();
    uint64_t committed = 0;
    const bool shared = SharedMemoryWorks();
    for (const auto& r : regions) {
        for (uint64_t off = 0; off < r.size; off += kSlice) {
            const uint64_t size = RoundUp(std::min(kSlice, r.size - off), kGranularity);
            const uint32_t guest = r.base + static_cast<uint32_t>(off);
            Object& object = g_objects[{static_cast<int>(r.backing), BankOffset(r) + static_cast<uint32_t>(off)}];
            const bool fresh = object.size == 0;
            if (fresh) {
                const Result rc = shared ? svcCreateSharedMemory(&object.handle, size, Perm_Rw, Perm_Rw) : 0;
                if (R_FAILED(rc)) Fail("svcCreateSharedMemory", guest, size, rc);
                if (!shared) object.process = ProcessBacking(guest, size, object.heap);
                object.size = size;
                committed += size;
            }
            const Result rc = object.process
                ? svcMapProcessMemory(gFlatGuestBase + guest, OwnProcess(), reinterpret_cast<u64>(object.process), object.size)
                : svcMapSharedMemory(object.handle, gFlatGuestBase + guest, object.size, Perm_Rw);
            if (R_FAILED(rc)) Fail("mapping", guest, size, rc);
            if (fresh) std::memset(gFlatGuestBase + guest, 0, size);
        }
    }
    g_regions = regions;
    std::fprintf(stderr, "[mem] guest space at %p, %zu regions, %zu objects, %llu MiB\n", static_cast<void*>(gFlatGuestBase),
                 regions.size(), g_objects.size(), static_cast<unsigned long long>(committed >> 20));
}

uint8_t* HostPointer(uint32_t guestAddress) {
    for (const auto& r : g_regions) {
        if (guestAddress >= r.base && guestAddress - r.base < r.size) return gFlatGuestBase + guestAddress;
    }
    return nullptr;
}

void ProtectDeferredRange(uint32_t, size_t) {}
void UnprotectDeferredRange(uint32_t, size_t) {}
void RegisterExecutableRange(uint32_t, uint32_t) {}
FaultCounters Counters() { return {}; }
void LogFaultSummary() noexcept {}
bool HandleAccessViolation(void*, bool) noexcept { return false; }

// Hand-over to the next program: everything Initialize mapped goes back to the system. Nothing may touch guest memory after this.
void Release() {
    for (const auto& r : g_regions)
        for (uint64_t off = 0; off < r.size; off += kSlice) {
            const Object& object = g_objects[{static_cast<int>(r.backing), BankOffset(r) + static_cast<uint32_t>(off)}];
            uint8_t* at = gFlatGuestBase + r.base + off;
            if (object.process) svcUnmapProcessMemory(at, OwnProcess(), reinterpret_cast<u64>(object.process), object.size);
            else svcUnmapSharedMemory(object.handle, at, object.size);
        }
    for (const auto& [key, object] : g_objects) {
        if (object.process) {
            svcSetProcessMemoryPermission(OwnProcess(), reinterpret_cast<u64>(object.process), object.size, Perm_Rx);
            const Result rc = svcUnmapProcessCodeMemory(OwnProcess(), reinterpret_cast<u64>(object.process), reinterpret_cast<u64>(object.heap), object.size);
            if (R_FAILED(rc)) std::fprintf(stderr, "[mem] giving memory back: 0x%x\n", rc);
        } else svcCloseHandle(object.handle);
    }
    g_regions.clear();
}
} // namespace GuestFlat
void GuestMemoryRelease() { GuestFlat::Release(); }
#endif
