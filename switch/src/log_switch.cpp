// stdout and stderr go to sd:/switch/primetrilogy/log.txt through a device of our own (freopen + dup2 on the console's stream
// failed without a message). Until LogGoAsync() every write reaches the card before it returns, so a crash while
// starting loses nothing; after that a memory buffer takes them and LogFlush() (status thread) writes them out, so
// a slow card cannot hold up the game. A crash writes the buffer and the registers first.
// The folder on the card: the Trilogy's, or prime3 for the standalone Prime 3 (switch/gen_runtime.py).
#ifndef PRIME_FOLDER
#define PRIME_FOLDER "primetrilogy"
#endif
#include "log_switch.h"

#include <switch.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/iosupport.h>
#include <unistd.h>

namespace {
int g_fd = -1;
Mutex g_lock{};
char g_buffer[1 << 20];
size_t g_used = 0;
bool g_async = false;

void FlushLocked() {
    size_t done = 0;
    while (done < g_used) {
        const ssize_t n = write(g_fd, g_buffer + done, g_used - done);
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    g_used = 0;
    fsync(g_fd);
}

ssize_t Write(_reent*, void*, const char* text, size_t length) {
    mutexLock(&g_lock);
    if (g_used + length > sizeof g_buffer) FlushLocked();
    const size_t take = length < sizeof g_buffer ? length : sizeof g_buffer;
    std::memcpy(g_buffer + g_used, text, take);
    g_used += take;
    if (!g_async) FlushLocked();
    mutexUnlock(&g_lock);
    return static_cast<ssize_t>(length);
}

const devoptab_t g_device = [] {
    devoptab_t d{};
    d.name = "log";
    d.write_r = Write;
    return d;
}();
} // namespace

// start.txt: one line for each step between two programs, from before log.txt is open to after it is closed. Console log 53 ended
// with "back to the loader" and Prime 1 never made a log, so nothing told where it died. A crash in that stretch goes there too.
static constexpr const char* kStartFile = "sdmc:/switch/" PRIME_FOLDER "/start.txt";
static int OpenStart(int how) { return open(kStartFile, O_WRONLY | O_CREAT | how, 0666); }
void LogStart(const char* text, bool fresh) {
    const int fd = OpenStart(fresh ? O_TRUNC : O_APPEND);
    if (fd < 0) return;
    char line[256];
    const int n = std::snprintf(line, sizeof line, "%s %lu: %s\n", PRIME_PROGRAM, armTicksToNs(armGetSystemTick()) / 1'000'000, text);
    write(fd, line, n < static_cast<int>(sizeof line) ? n : sizeof line - 1);
    fsync(fd);
    close(fd);
}
static void WriteCrash(const char* text, size_t n) {
    const bool logged = g_fd >= 0;
    const int fd = logged ? g_fd : OpenStart(O_APPEND);
    if (fd < 0) return;
    write(fd, text, n);
    fsync(fd);
    if (!logged) close(fd);
}

bool LogOpen(const char* path) {
    g_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (g_fd < 0) return false;
    devoptab_list[STD_OUT] = &g_device;
    devoptab_list[STD_ERR] = &g_device;
    std::setvbuf(stdout, nullptr, _IOLBF, 4096);
    std::setvbuf(stderr, nullptr, _IOLBF, 4096);
    return true;
}
void LogGoAsync() { mutexLock(&g_lock); g_async = true; mutexUnlock(&g_lock); }
void LogClose() { if (g_fd >= 0) close(g_fd); g_fd = -1; }
void LogUnlockAfterThreads() { g_lock = 0; }
void LogFlush() {
    if (g_fd < 0) return;
    mutexLock(&g_lock);
    if (g_used) FlushLocked();
    mutexUnlock(&g_lock);
}

extern "C" {
// Without the lock: whoever holds it may be the caller.
void prime_log_raw(const char* text, size_t length) {
    if (g_used && g_fd >= 0) FlushLocked();
    WriteCrash(text, length);
}
extern char _start[];
alignas(16) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof __nx_exception_stack;

void __libnx_exception_handler(ThreadExceptionDump* ctx) {
    static std::atomic_flag once = ATOMIC_FLAG_INIT;
    if (once.test_and_set()) svcSleepThread(INT64_MAX); // a second thread crashing meanwhile waits
    static char text[4096];
    const u64 base = reinterpret_cast<u64>(_start);
    size_t n = std::snprintf(text, sizeof text, "\n[CRASH] error 0x%x address 0x%lx\n[CRASH] pc +0x%lx lr +0x%lx sp 0x%lx (program at 0x%lx)\n[CRASH]",
                             ctx->error_desc, ctx->far.x, ctx->pc.x - base, ctx->lr.x - base, ctx->sp.x, base);
    for (int i = 0; i < 29 && n < sizeof text; ++i) n += std::snprintf(text + n, sizeof text - n, " x%d=%lx", i, ctx->cpu_gprs[i].x);
    n += std::snprintf(text + n, sizeof text - n, "\n[CRASH] callers");
    u64 fp = ctx->fp.x;
    for (int i = 0; i < 24 && n < sizeof text - 32; ++i) {
        MemoryInfo info{};
        u32 page = 0;
        if ((fp & 7) || R_FAILED(svcQueryMemory(&info, &page, fp)) || !(info.perm & Perm_R) || fp + 16 > info.addr + info.size) break;
        n += std::snprintf(text + n, sizeof text - n, " +0x%lx", reinterpret_cast<u64*>(fp)[1] - base);
        fp = reinterpret_cast<u64*>(fp)[0];
    }
    text[n++] = '\n';
    // Without the lock: its holder may be the thread that crashed.
    if (g_used && g_fd >= 0) FlushLocked();
    WriteCrash(text, n);
}
}

// abort() leaves no trace by itself: record who called it.
extern "C" [[noreturn]] void __real_abort();
extern "C" [[noreturn]] void __wrap_abort() {
    static std::atomic_flag once = ATOMIC_FLAG_INIT;
    if (once.test_and_set()) svcSleepThread(INT64_MAX);
    const u64 base = reinterpret_cast<u64>(_start);
    char text[700];
    size_t n = std::snprintf(text, sizeof text, "\n[ABORT] callers +0x%lx", reinterpret_cast<u64>(__builtin_return_address(0)) - base);
    u64 fp = reinterpret_cast<u64>(__builtin_frame_address(0));
    for (int i = 0; i < 24 && n < sizeof text - 32; ++i) {
        MemoryInfo info{};
        u32 page = 0;
        if ((fp & 7) || R_FAILED(svcQueryMemory(&info, &page, fp)) || !(info.perm & Perm_R) || fp + 16 > info.addr + info.size) break;
        n += std::snprintf(text + n, sizeof text - n, " +0x%lx", reinterpret_cast<u64*>(fp)[1] - base);
        fp = reinterpret_cast<u64*>(fp)[0];
    }
    text[n++] = '\n';
    std::fflush(nullptr);
    prime_log_raw(text, n);
    __real_abort();
}
