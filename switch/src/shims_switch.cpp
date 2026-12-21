// Small things libraries expect and Horizon/newlib lacks.
#include <switch.h>

#include "log_switch.h"

#include <common/TracySystem.hpp>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <sys/stat.h>
#include <unistd.h>

// Abseil's LowLevelAlloc asks for anonymous pages only (tmp/nxrt/absl, patched with KartPadNX's dawn-abseil patch).
extern "C" void* mmap(void*, size_t length, int, int, int, long) {
    void* p = memalign(4096, length);
    if (!p) return reinterpret_cast<void*>(-1);
    std::memset(p, 0, length);
    return p;
}
extern "C" int munmap(void* addr, size_t) { std::free(addr); return 0; }

// Tracy is off; Aurora still calls its thread-name helpers.
namespace tracy {
namespace detail {
uint32_t GetThreadHandleImpl() { u64 id = 0; svcGetThreadId(&id, CUR_THREAD_HANDLE); return static_cast<uint32_t>(id); }
}
void SetThreadName(const char*) {}
void SetThreadNameWithHint(const char*, int32_t) {}
const char* GetThreadName(uint32_t) { return "thread"; }
const char* GetEnvVar(const char*) { return nullptr; }
}

extern "C" {
uid_t getuid(void) { return 0; }
int fchown(int, uid_t, gid_t) { return 0; }

// A real Wii Remote over USB/Bluetooth is a PC feature; a failed init switches that code off.
struct SDL_hid_device;
struct SDL_hid_device_info;
int SDL_hid_init(void) { return -1; }
uint32_t SDL_hid_device_change_count(void) { return 0; }
SDL_hid_device_info* SDL_hid_enumerate(unsigned short, unsigned short) { return nullptr; }
void SDL_hid_free_enumeration(SDL_hid_device_info*) {}
SDL_hid_device* SDL_hid_open_path(const char*) { return nullptr; }
int SDL_hid_write(SDL_hid_device*, const unsigned char*, size_t) { return -1; }
int SDL_hid_read_timeout(SDL_hid_device*, unsigned char*, size_t, int) { return -1; }
int SDL_hid_close(SDL_hid_device*) { return 0; }
}

// Horizon refuses to rename onto an existing file; saving (write a copy, then rename it over the old one) needs that.
extern "C" int __real_rename(const char* from, const char* to);
extern "C" int __wrap_rename(const char* from, const char* to) {
    struct stat a {}, b {};
    if (stat(from, &a) == 0 && stat(to, &b) == 0 && S_ISREG(a.st_mode) && S_ISREG(b.st_mode) && std::strcmp(from, to) != 0) unlink(to);
    return __real_rename(from, to);
}

// Called by the exit() wrapper in clang_tls_switch.c before the process ends, and by switch/deko before it gives up.
#include <cstdio>
extern "C" void kartpad_log_flush_sync(void) {
    std::fflush(nullptr);
    LogFlush();
}

// devkitA64's pthread_detach fails, and std::thread::detach() then ends the program. Such a thread simply is never
// joined: its stack stays allocated, which is fine for the few that live as long as the game.
#include <pthread.h>
extern "C" int __wrap_pthread_detach(pthread_t) { return 0; }

// The SD card has no permission bits and devkitA64 answers ENOSYS, which made std::filesystem::copy_file (the safe
// copy made before a save) fail.
#include <sys/stat.h>
extern "C" int __wrap_fchmod(int, mode_t) { return 0; }
extern "C" int __wrap_chmod(const char*, mode_t) { return 0; }
