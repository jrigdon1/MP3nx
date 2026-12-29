// From one of the four programs to the next (menu, Prime 1, 2, 3). The homebrew loader starts the next NRO in the same process
// after this one has returned, so everything has to be given back first, which a game that ends with its process never needs to do:
//  1. Threads end themselves. Each one passes condvarWaitTimeout or svcSleepThread sooner or later; both are wrapped (link.py)
//     and leave the thread there once g_leaving is set. One that does not come is paused for good and its stack taken away.
//  2. Services are closed (the GPU driver lets go of our memory when its session ends), the guest's memory is unmapped.
//  3. The heap is looked through: whatever is still lent out or uncached would crash the next program.
// If step 3 finds something, the player is asked to close and open the Trilogy again; the menu program then goes straight on
// to the program that was wanted (Pending, from the two files on the card).
#include "handover_switch.h"
#include "log_switch.h"

#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>

#define HANDOVER_FOLDER "sdmc:/switch/primetrilogy/"
static constexpr const char* kNextFile = HANDOVER_FOLDER "handover.txt"; // the program to go on with, when the loader could not do it

extern "C" {
Result __real_condvarWaitTimeout(CondVar* c, Mutex* m, u64 timeout);
void __real_svcSleepThread(s64 ns);
Result __real_eventWait(Event* t, u64 timeout);
Result __real_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack, size_t size, int prio, int cpuid);
extern char _start[];
extern char* fake_heap_start;
extern char* fake_heap_end;
void __nx_win_exit(void);
extern u64 prime_heap_given; // main_switch.cpp
int kartpad_opt(const char* key, int fallback);
}
void GuestMemoryRelease(); // runtime/src/switch/guest_flat_memory_switch.cpp

namespace {
constexpr int kMost = 160;
struct Entry { std::atomic<Thread*> thread; std::atomic<CondVar*> waiting; };
Entry g_threads[kMost];
std::atomic<bool> g_leaving{false};
std::atomic<bool> g_wanted{false};
Thread* g_main = nullptr;
char g_program[256];

Entry* Mine() {
    u64 tp = 0; // libnx itself waits before this thread's thread_local storage is set up (clang_tls_switch.c)
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    if (tp == 0) return nullptr;
    static thread_local Entry* mine = nullptr;
    if (mine) return mine;
    Thread* self = threadGetSelf();
    for (Entry& e : g_threads) if (e.thread.load(std::memory_order_acquire) == self) return mine = &e;
    return nullptr;
}
void LeaveIfAsked() {
    if (!g_leaving.load(std::memory_order_acquire) || threadGetSelf() == g_main) return;
    threadExit(); // the main thread takes the stack back
}

// Everything of one kind that is open. A fixed table: this runs inside the allocator's callers.
template <class T, int N> struct Open {
    Mutex lock{};
    T* at[N]{};
    int count = 0;
    void Add(T* x) { mutexLock(&lock); if (count < N) at[count++] = x; mutexUnlock(&lock); }
    void Remove(T* x) {
        mutexLock(&lock);
        for (int i = count; i-- > 0;) if (at[i] == x) { at[i] = at[--count]; break; }
        mutexUnlock(&lock);
    }
};
Open<NvMap, 8192> g_maps;
Open<NvAddressSpace, 8> g_spaces;
Open<NvGpuChannel, 8> g_channels;

u64 HeapLent(bool repair, bool print) { // bytes of the heap that are not plain memory
    u64 region = 0, size = 0, lent = 0;
    svcGetInfo(&region, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&size, InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0);
    int lines = 0;
    for (u64 at = reinterpret_cast<u64>(fake_heap_start); at < region + size;) {
        MemoryInfo info{};
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&info, &page, at)) || info.size == 0) break;
        const u64 end = info.addr + info.size;
        if (info.type == MemType_Heap && at < reinterpret_cast<u64>(fake_heap_end)) {
            const u64 bytes = std::min(end, reinterpret_cast<u64>(fake_heap_end)) - at;
            if (repair && (info.attr & MemAttr_IsUncached) && !(info.attr & (MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)))
                if (R_SUCCEEDED(svcSetMemoryAttribute(reinterpret_cast<void*>(at), bytes, MemAttr_IsUncached, 0))) info.attr &= ~MemAttr_IsUncached;
            if (info.attr != 0 || info.perm != Perm_Rw) {
                lent += bytes;
                if (print && lines++ < 40) {
                    char line[160];
                    const int n = std::snprintf(line, sizeof line, "[hand-over] still in use: %p +0x%lx attributes %x permission %x, lent %u / %u\n",
                                                reinterpret_cast<void*>(at), bytes, info.attr, info.perm, info.ipc_refcount, info.device_refcount);
                    prime_log_raw(line, n);
                }
            }
        }
        at = end;
    }
    return lent;
}

// The loader takes this program's own pages back as well (code, constants, variables), and aborts if one of them is still lent.
u64 ImageLent() {
    u64 lent = 0;
    int lines = 0;
    for (u64 at = reinterpret_cast<u64>(_start); at < reinterpret_cast<u64>(_start) + 0x10000000;) {
        MemoryInfo info{};
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&info, &page, at)) || info.size == 0) break;
        if (info.type != MemType_CodeStatic && info.type != MemType_CodeMutable && info.type != MemType_ModuleCodeStatic && info.type != MemType_ModuleCodeMutable) break;
        const u64 end = info.addr + info.size;
        if (info.attr & MemAttr_IsUncached) svcSetMemoryAttribute(reinterpret_cast<void*>(at), end - at, MemAttr_IsUncached, 0);
        if (info.attr & ~(MemAttr_IsUncached | MemAttr_IsPermissionLocked)) { // every program's constants are locked by libnx: no harm
            lent += end - at;
            if (lines++ < 20) {
                char line[160];
                const int n = std::snprintf(line, sizeof line, "[hand-over] own page still in use: +0x%lx +0x%lx attributes %x, lent %u / %u\n",
                                            at - reinterpret_cast<u64>(_start), end - at, info.attr, info.ipc_refcount, info.device_refcount);
                prime_log_raw(line, n);
            }
        }
        at = end;
    }
    return lent;
}
} // namespace

extern "C" {
Result __wrap_condvarWaitTimeout(CondVar* c, Mutex* m, u64 timeout) {
    Entry* mine = Mine();
    if (!mine) return __real_condvarWaitTimeout(c, m, timeout);
    if (g_leaving.load(std::memory_order_acquire) && threadGetSelf() != g_main) { mutexUnlock(m); LeaveIfAsked(); }
    mine->waiting.store(c, std::memory_order_seq_cst);
    // Leave() sets the flag first and then wakes what it finds here; if it looked before the store, the second look below sees the flag.
    if (g_leaving.load(std::memory_order_seq_cst) && threadGetSelf() != g_main) { mutexUnlock(m); LeaveIfAsked(); }
    const Result rc = __real_condvarWaitTimeout(c, m, timeout);
    mine->waiting.store(nullptr, std::memory_order_release);
    if (g_leaving.load(std::memory_order_acquire) && threadGetSelf() != g_main) { mutexUnlock(m); LeaveIfAsked(); }
    return rc;
}
void __wrap_svcSleepThread(s64 ns) {
    LeaveIfAsked();
    // Long sleeps in pieces, so that nobody has to be waited for longer than this.
    while (ns > 200'000'000) { __real_svcSleepThread(200'000'000); ns -= 200'000'000; LeaveIfAsked(); }
    __real_svcSleepThread(ns);
    LeaveIfAsked();
}
// The GPU's fences, the screen's free pictures and the sound's: without this a thread waiting for a picture that never comes stays.
Result __wrap_eventWait(Event* t, u64 timeout) {
    if (threadGetSelf() == g_main) return __real_eventWait(t, timeout);
    for (;;) {
        LeaveIfAsked();
        const u64 part = std::min<u64>(timeout, 100'000'000);
        const Result rc = __real_eventWait(t, part);
        if (timeout != UINT64_MAX) timeout -= part;
        if (R_SUCCEEDED(rc) || R_VALUE(rc) != KERNELRESULT(TimedOut) || timeout == 0) return rc;
    }
}
Result __wrap_threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack, size_t size, int prio, int cpuid) {
    const Result rc = __real_threadCreate(t, entry, arg, stack, size, prio, cpuid);
    if (R_SUCCEEDED(rc))
        for (Entry& e : g_threads) {
            Thread* none = nullptr;
            if (e.thread.load() == t || e.thread.compare_exchange_strong(none, t)) { e.waiting = nullptr; break; }
        }
    return rc;
}
// What deko3d opens at the driver, closed one by one in Leave: memory last, or it stays lent to the GPU.
Result __real_nvMapCreate(NvMap* m, void* cpu_addr, u32 size, u32 align, NvKind kind, bool is_cpu_cacheable);
void __real_nvMapClose(NvMap* m);
Result __real_nvAddressSpaceCreate(NvAddressSpace* a, u32 page_size);
void __real_nvAddressSpaceClose(NvAddressSpace* a);
Result __real_nvGpuChannelCreate(NvGpuChannel* c, NvAddressSpace* as, NvChannelPriority prio);
void __real_nvGpuChannelClose(NvGpuChannel* c);
Result __wrap_nvMapCreate(NvMap* m, void* at, u32 size, u32 align, NvKind kind, bool cached) {
    const Result rc = __real_nvMapCreate(m, at, size, align, kind, cached);
    if (R_SUCCEEDED(rc)) g_maps.Add(m);
    return rc;
}
void __wrap_nvMapClose(NvMap* m) { g_maps.Remove(m); __real_nvMapClose(m); }
Result __wrap_nvAddressSpaceCreate(NvAddressSpace* a, u32 page) {
    const Result rc = __real_nvAddressSpaceCreate(a, page);
    if (R_SUCCEEDED(rc)) g_spaces.Add(a);
    return rc;
}
void __wrap_nvAddressSpaceClose(NvAddressSpace* a) { g_spaces.Remove(a); __real_nvAddressSpaceClose(a); }
Result __wrap_nvGpuChannelCreate(NvGpuChannel* c, NvAddressSpace* as, NvChannelPriority prio) {
    const Result rc = __real_nvGpuChannelCreate(c, as, prio);
    if (R_SUCCEEDED(rc)) g_channels.Add(c);
    return rc;
}
void __wrap_nvGpuChannelClose(NvGpuChannel* c) { g_channels.Remove(c); __real_nvGpuChannelClose(c); }
Result __real_threadClose(Thread* t);
Result __wrap_threadClose(Thread* t) {
    for (Entry& e : g_threads) if (e.thread.load() == t) { e.waiting = nullptr; e.thread = nullptr; }
    return __real_threadClose(t);
}
}

namespace HandoverSwitch {
void RememberMainThread() { g_main = threadGetSelf(); }

// Called by the game thread once everything is saved; does not come back.
[[noreturn]] void Request(const char* program) {
    std::snprintf(g_program, sizeof g_program, "%s", program);
    g_wanted.store(true, std::memory_order_release);
    for (;;) svcSleepThread(100'000'000); // leaves in there
}
bool Requested() { return g_wanted.load(std::memory_order_acquire); }

std::string Path(const char* program) {
    // Prime 1 and 2 built from their source (D:/mp1native, D:/mp2native) go before the translated ones, when they are there.
    // perf.cfg `native_prime1 0` / `native_prime2 0`: the translated one.
    const bool one = std::strcmp(program, "mp1") == 0, two = std::strcmp(program, "mp2") == 0;
    if (one || two) {
        const std::string native = std::string(HANDOVER_FOLDER "programs/") + program + "native.nro";
        if (kartpad_opt(one ? "native_prime1" : "native_prime2", 1) != 0 && access(native.c_str(), F_OK) == 0) return native;
    }
    return std::strcmp(program, "fe") == 0 ? std::string(HANDOVER_FOLDER "trilogy.nro") : std::string(HANDOVER_FOLDER "programs/") + program + ".nro";
}
bool SetNext(const char* program) {
    const std::string path = Path(program);
    if (access(path.c_str(), F_OK) != 0 || !envHasNextLoad()) return false;
    // Loader paths carry the device name; the argument is what the program sees as argv[0].
    return R_SUCCEEDED(envSetNextLoad(path.c_str(), ("\"" + path + "\"").c_str()));
}

// The loader must find its heap as large as it made it (__libnx_initheap takes 1 GiB off for the guest's memory and the GPU). Sphaira's
// forwarder reads the next program with a buffer of that whole size, and the kernel refuses a buffer that is partly gone: it aborted
// there, before the next program ran (console tests 1 and 2). nx-hbloader reads only as much as the file holds.
void GiveHeapBack() {
    char text[80];
    Result rc = 0;
    void* at = nullptr;
    if (prime_heap_given != 0) rc = svcSetHeapSize(&at, prime_heap_given);
    std::snprintf(text, sizeof text, "heap back to %lu MiB: 0x%x", prime_heap_given >> 20, rc);
    LogStart(text);
}

// Leave took the picture down, so the system's own window says it.
void SayStartAgain() {
    ErrorApplicationConfig window;
    if (R_SUCCEEDED(errorApplicationCreate(&window, "Please close the Trilogy and open it again.",
                                           "The next game could not be started by itself. When you open the Trilogy again, it goes straight on to it.")))
        errorApplicationShow(&window);
    while (appletMainLoop()) __real_svcSleepThread(100'000'000);
}

// The program an earlier hand-over could not start by itself (empty: none). Asking clears it.
std::string Pending() {
    char name[32] = {};
    if (FILE* f = std::fopen(kNextFile, "r")) {
        if (!std::fgets(name, sizeof name, f)) name[0] = 0;
        std::fclose(f);
        std::remove(kNextFile);
    }
    name[std::strcspn(name, "\r\n")] = 0;
    return name;
}

// On the main thread. True: this program may return to the loader, which starts the next one.
bool Leave() {
    const u64 start = armGetSystemTick();
    auto ms = [&] { return armTicksToNs(armGetSystemTick() - start) / 1'000'000; };
    if (FILE* f = std::fopen(kNextFile, "w")) { std::fputs(g_program, f); std::fclose(f); } // removed again when all went well
    std::printf("[hand-over] to %s: ending the threads\n", g_program);
    std::fflush(nullptr);
    LogFlush();
    g_leaving.store(true, std::memory_order_seq_cst);
    int ended = 0, left = 0;
    for (int round = 0; round < 60; ++round) {
        left = 0;
        for (Entry& e : g_threads) {
            Thread* t = e.thread.load();
            if (!t || t == g_main) continue;
            if (CondVar* c = e.waiting.load()) condvarWakeAll(c);
            if (R_SUCCEEDED(svcWaitSynchronizationSingle(t->handle, 0))) {
                e.thread = nullptr;
                __real_threadClose(t);
                ++ended;
            } else ++left;
        }
        if (left == 0) break;
        __real_svcSleepThread(25'000'000);
    }
    int paused = 0;
    for (Entry& e : g_threads) {
        Thread* t = e.thread.load();
        if (!t || t == g_main) continue;
        svcSetThreadActivity(t->handle, ThreadActivity_Paused);
        ++paused;
        ThreadContext ctx{};
        svcGetThreadContext3(&ctx, t->handle);
        char line[320];
        const u64 base = reinterpret_cast<u64>(_start);
        // Who called: the chain of frames, as long as it stays on this stack.
        const u64 low = reinterpret_cast<u64>(t->stack_mirror), high = low + t->stack_sz;
        u64 callers[6] = {}, frame = ctx.fp;
        for (u64& c : callers) {
            if (frame < low || frame + 16 > high || (frame & 7)) break;
            c = reinterpret_cast<const u64*>(frame)[1] - base;
            frame = *reinterpret_cast<const u64*>(frame);
        }
        const Result rc = svcUnmapMemory(t->stack_mirror, t->stack_mem, (t->stack_sz + 0xFFF) & ~size_t{0xFFF});
        int n = std::snprintf(line, sizeof line, "[hand-over] a thread stays: pc +0x%lx lr +0x%lx waiting %p stack 0x%x\n", 
                                    ctx.pc.x - base, ctx.lr - base, static_cast<void*>(e.waiting.load()), rc);
        n += std::snprintf(line + n - 1, sizeof line - n, " callers +%lx +%lx +%lx +%lx +%lx +%lx\n", callers[0], callers[1], callers[2], callers[3], callers[4], callers[5]) - 1;
        LogUnlockAfterThreads();
        prime_log_raw(line, n);
    }
    char text[200];
    LogUnlockAfterThreads(); // the lock's owner may be gone
    int n = std::snprintf(text, sizeof text, "[hand-over] %d threads ended, %d paused, %lu ms\n", ended, paused, ms());
    prime_log_raw(text, n);

    // The picture and the GPU: closing the last session makes the driver let go of our memory.
    __real_svcSleepThread(100'000'000); // the last pictures
    mutexInit(&nwindowGetDefault()->mutex); // a thread may have left while it held it
    __nx_win_exit();
    n = std::snprintf(text, sizeof text, "[hand-over] graphics: %d channels, %d address spaces, %d memory blocks\n", g_channels.count, g_spaces.count, g_maps.count);
    prime_log_raw(text, n);
    for (int i = 0; i < g_channels.count; ++i) __real_nvGpuChannelClose(g_channels.at[i]);
    for (int i = 0; i < g_spaces.count; ++i) __real_nvAddressSpaceClose(g_spaces.at[i]);
    for (int i = 0; i < g_maps.count; ++i) __real_nvMapClose(g_maps.at[i]);
    for (int i = 0; i < 16; ++i) { nvGpuExit(); nvMapExit(); nvFenceExit(); nvExit(); }
    audoutExit();
    GuestMemoryRelease();
    u64 lent = 0;
    for (int i = 0; i < 40; ++i) {
        lent = HeapLent(true, false);
        if (lent == 0) break;
        __real_svcSleepThread(50'000'000);
    }
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    n = std::snprintf(text, sizeof text, "[hand-over] %lu KiB of the heap still in use, memory %lu of %lu MiB, %lu ms\n", lent >> 10, used >> 20, total >> 20, ms());
    prime_log_raw(text, n);
    if (access(HANDOVER_FOLDER "test_fail.txt", F_OK) == 0) lent = 1; // to see the window below
    if (lent != 0) { HeapLent(false, true); prime_log_raw("[hand-over] asking to open the Trilogy again\n", 45); return false; }
    if (!SetNext(g_program)) {
        prime_log_raw("[hand-over] the loader takes no next program\n", 45);
        return false;
    }
    // kNextFile stays: the next program removes it once it runs. If it never gets there, opening the Trilogy again goes straight on to
    // it, from a menu program that has not opened anything yet.
    const u64 own = ImageLent();
    n = std::snprintf(text, sizeof text, "[hand-over] %lu KiB of the program itself still in use\n[hand-over] back to the loader\n", own >> 10);
    prime_log_raw(text, n);
    LogClose();
    LogStart(g_program, true);
    LogStart("log closed");
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 0, 1u << 0); // as the loader handed it over
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2C);
    return true;
}
} // namespace HandoverSwitch
