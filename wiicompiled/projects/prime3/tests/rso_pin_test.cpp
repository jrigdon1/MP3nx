// Native test of Prime3Rso::LinkModule with self-made modules (no game data). Build: see build_rso_pin_test.sh.
#include "prime3_rso_pin.h"
#include "memory.h"
#include "ppc_runtime.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace Prime3Rso;

extern "C" void GX_HLE_FIFO_Write8(uint8_t) {}
extern "C" void GX_HLE_FIFO_Write16(uint16_t) {}
extern "C" void GX_HLE_FIFO_Write32(uint32_t) {}
extern "C" void GX_HLE_FIFO_WriteFloat(float) {}

static int g_failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_failures; } } while (0)

struct Log {
    std::vector<uint32_t> freed;
    std::string fatal;
    uint32_t registeredBuffer = 0, linkedModule = 0, linkedRso = 0, linkedBss = 0;
    int registerCalls = 0, linkCalls = 0;
} g_log;

constexpr uint32_t kFixed = 0x1F0, kBss = 0x50, kFile = 0x300;
constexpr uint32_t kHeap = 0x80100000, kModule = 0x80200000, kPinA = 0x81000000;

static GuestOps Ops()
{
    GuestOps ops{};
    ops.fixedSize = [](CpuContext*, uint32_t) { return kFixed; };
    ops.free = [](CpuContext*, uint32_t a) { g_log.freed.push_back(a); };
    ops.registerRange = [](CpuContext*, uint32_t m) { ++g_log.registerCalls; g_log.registeredBuffer = Memory::Read32(m + kModuleBuffer); };
    ops.locateAndLink = [](CpuContext*, uint32_t m, uint32_t r, uint32_t b) { ++g_log.linkCalls; g_log.linkedModule = m; g_log.linkedRso = r; g_log.linkedBss = b; };
    ops.fatal = [](const char* msg) { g_log.fatal = msg; };
    return ops;
}

static std::vector<uint8_t> g_file;

static void Setup(uint32_t buffer = kHeap, uint32_t rso = kHeap)
{
    g_log = {};
    g_file.assign(kFile, 0);
    for (uint32_t i = 0; i < kFile; ++i) g_file[i] = static_cast<uint8_t>(i * 7 + 3);
    g_file[0x1C] = 0; g_file[0x1D] = 0; g_file[0x1E] = 0; g_file[0x1F] = kBss;  // bss size, big-endian
    std::memset(Memory::GetPointer(kPinA, 0x600), 0xEE, 0x600);  // leftovers of an earlier module
    std::memcpy(Memory::GetPointer(buffer, kFile), g_file.data(), kFile);
    Memory::Write32(kModule + 0, 0x80300000);
    Memory::Write32(kModule + kModuleBuffer, buffer);
    Memory::Write32(kModule + kModuleSize, kFile);
    Memory::Write32(kModule + kModuleRso, rso);
}

int main()
{
    Memory::Init(32u * 1024 * 1024);
    static CpuContext ctx{};
    Setup();
    const uint32_t crc = Crc32(g_file.data(), kFixed);
    Pin pins[] = {{"A", kPinA, 0x400, crc, kFixed, kBss}, {"B", kPinA + 0x400, 0x200, 0x12345678, 0x100, 0}};
    SetPinsForTest(pins, 2);

    // Normal load: moved to the pinned address in one piece (tables included), heap buffer freed, game sees the pin.
    LinkModule(&ctx, kModule, Ops());
    CHECK(g_log.fatal.empty());
    CHECK(std::memcmp(Memory::GetPointer(kPinA, kFile), g_file.data(), kFile) == 0);
    bool restZero = true;
    for (uint32_t i = kFile; i < 0x400; ++i) restZero &= Memory::Read8(kPinA + i) == 0;
    CHECK(restZero);
    CHECK(Memory::Read8(kPinA + 0x400) == 0xEE);  // the next module's area is untouched
    CHECK(g_log.freed.size() == 1 && g_log.freed[0] == kHeap);
    CHECK(Memory::Read32(kModule + kModuleBuffer) == kPinA);
    CHECK(Memory::Read32(kModule + kModuleRso) == kPinA);
    CHECK(Memory::Read32(kModule + kModuleSize) == kFile);  // file 0x300 > resident 0x200 + 0x60
    CHECK(g_log.registerCalls == 1 && g_log.registeredBuffer == kPinA);
    CHECK(g_log.linkCalls == 1 && g_log.linkedModule == kModule && g_log.linkedRso == kPinA && g_log.linkedBss == kPinA + 0x200);

    // A module that was not translated: refused, nothing changed.
    Setup();
    Memory::Write8(kHeap + 0x40, Memory::Read8(kHeap + 0x40) ^ 1);
    LinkModule(&ctx, kModule, Ops());
    CHECK(g_log.fatal.find("not translated") != std::string::npos);
    CHECK(g_log.freed.empty() && g_log.linkCalls == 0 && Memory::Read32(kModule + kModuleBuffer) == kHeap);
    CHECK(Memory::Read8(kPinA) == 0xEE);

    // An area too small for the file buffer would spill into the next module: refused.
    pins[0].room = 0x280;
    SetPinsForTest(pins, 2);
    Setup();
    LinkModule(&ctx, kModule, Ops());
    CHECK(g_log.fatal.find("does not fit") != std::string::npos);
    CHECK(g_log.linkCalls == 0 && Memory::Read8(kPinA) == 0xEE);
    pins[0].room = 0x400;
    SetPinsForTest(pins, 2);

    // Header not at the start of the buffer: the layout this hook was written for does not hold, refused.
    Setup(kHeap, kHeap + 0x20);
    LinkModule(&ctx, kModule, Ops());
    CHECK(!g_log.fatal.empty() && g_log.linkCalls == 0);

    // The module already sits at its pin (loaded there before): linked again, never freed.
    Setup(kPinA, kPinA);
    LinkModule(&ctx, kModule, Ops());
    CHECK(g_log.fatal.empty() && g_log.freed.empty() && g_log.linkCalls == 1);
    CHECK(std::memcmp(Memory::GetPointer(kPinA, kFile), g_file.data(), kFile) == 0);

    // The free filter covers the whole pinned area and nothing else.
    CHECK(IsPinned(kPinA) && IsPinned(kPinA + 0x5FF));
    CHECK(!IsPinned(kPinA + 0x600) && !IsPinned(kPinA - 1) && !IsPinned(kHeap) && !IsPinned(0));

    std::printf(g_failures ? "%d FAILED\n" : "ALL OK\n", g_failures);
    return g_failures != 0;
}
