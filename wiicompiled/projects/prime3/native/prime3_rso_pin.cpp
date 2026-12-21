// Pins Metroid Prime 3's RSO modules to the addresses they were translated for.
//
// The game links a module in 0x8019F684 (module object in r3): it reads RSOGetFixedSize(rso, 1), moves the
// module into a new heap buffer when the file's buffer cannot hold the resident part plus BSS, records the
// buffer (0x803E6AFC) and calls 0x8019F7B8, which locates and links the RSO against the main program,
// clears BSS and checks that everything resolved. The heap address differs from the translated one, and
// when the file buffer is big enough no new buffer is taken at all, so the whole function is replaced:
// the module always moves to its pinned address, then the game's own code does the rest unchanged.
//
// While the game links, the relocation tables still follow the resident part (BSS is cleared only after
// linking), so each pinned area also has room for the whole file. Buffers in the pinned area must never
// reach the heap: the game frees a module's buffer when it unloads it (0x8019F3D4) or reads it again
// (0x8019F488), so the heap's free (0x803825E0) is wrapped to ignore them.

// A Prime 3 native: registers at Prime 3 addresses in a RECOMP_GAME_PRIME3 build (see game_build.h).
#define RECOMP_GAME_NATIVE_SOURCE 1
#if !defined(RECOMP_GAME_PRIME3) && !defined(PRIME3_RSO_PIN_NO_NATIVES)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif

#include "prime3_rso_pin.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "ppc_runtime.h"
#include "system_bridge.h"

namespace Prime3Rso {
namespace {

#define PRIME3_RSO_PIN(name, address, room, crc, fixed, bss) Pin{name, address, room, crc, fixed, bss},
constexpr Pin kGeneratedPins[] = {
#include "prime3_rso_modules.inc"
};
#undef PRIME3_RSO_PIN

const Pin* g_pins = kGeneratedPins;
size_t g_pinCount = std::size(kGeneratedPins);
uint32_t g_first = 0;
uint32_t g_end = 0;

void UpdateRange()
{
    g_first = UINT32_MAX;
    g_end = 0;
    for (size_t i = 0; i < g_pinCount; ++i) {
        g_first = std::min(g_first, g_pins[i].address);
        g_end = std::max(g_end, g_pins[i].address + g_pins[i].room);
    }
}

const bool g_rangeReady = (UpdateRange(), true);

constexpr uint32_t Align32(uint32_t value) { return (value + 31u) & ~31u; }

} // namespace

uint32_t Crc32(const uint8_t* data, size_t length)
{
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < length; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

const Pin* FindPin(uint32_t rso, uint32_t fixed)
{
    if (fixed == 0) return nullptr;
    const uint8_t* bytes = Memory::GetPointer(rso, fixed);
    if (bytes == nullptr) return nullptr;
    const uint32_t crc = Crc32(bytes, fixed);
    for (size_t i = 0; i < g_pinCount; ++i) {
        if (g_pins[i].fixed == fixed && g_pins[i].crc == crc) return &g_pins[i];
    }
    return nullptr;
}

bool IsPinned(uint32_t address)
{
    return address >= g_first && address < g_end;
}

void LinkModule(CpuContext* ctx, uint32_t module, const GuestOps& ops)
{
    const uint32_t rso = Memory::Read32(module + kModuleRso);
    const uint32_t oldBuffer = Memory::Read32(module + kModuleBuffer);
    const uint32_t oldSize = Memory::Read32(module + kModuleSize);
    const uint32_t fixedRaw = ops.fixedSize(ctx, rso);
    const uint32_t fixed = Align32(fixedRaw);
    const uint32_t bss = Align32(Memory::Read32(rso + kRsoBssSize));
    const uint32_t resident = fixed + bss;

    char message[256];
    const Pin* pin = FindPin(rso, fixedRaw);
    if (pin == nullptr) {
        std::snprintf(message, sizeof message,
                      "The game loaded a module that was not translated (resident size 0x%X at 0x%08X). "
                      "Every RSO in the game must be listed in projects/prime3/recomp.yml.", fixedRaw, rso);
        ops.fatal(message);
        return;
    }
    // The buffer holds the whole file read from disc (rounded up to 32 bytes) and must arrive in one piece:
    // linking reads the relocation tables that follow the resident part.
    if (rso != oldBuffer || resident > pin->room || oldSize > pin->room) {
        std::snprintf(message, sizeof message,
                      "Module %s does not fit its pinned area at 0x%08X (room 0x%X, file buffer 0x%X, resident 0x%X, "
                      "header %s the buffer).", pin->name, pin->address, pin->room, oldSize, resident,
                      rso == oldBuffer ? "at the start of" : "NOT at the start of");
        ops.fatal(message);
        return;
    }

    uint8_t* to = Memory::GetPointer(pin->address, pin->room);
    const uint8_t* from = Memory::GetPointer(oldBuffer, oldSize);
    if (to == nullptr || from == nullptr) {
        std::snprintf(message, sizeof message, "Module %s: pinned area 0x%08X+0x%X or buffer 0x%08X+0x%X is not mapped.",
                      pin->name, pin->address, pin->room, oldBuffer, oldSize);
        ops.fatal(message);
        return;
    }
    std::memmove(to, from, oldSize);
    std::memset(to + oldSize, 0, pin->room - oldSize);
    if (!IsPinned(oldBuffer)) ops.free(ctx, oldBuffer);

    Memory::Write32(module + kModuleBuffer, pin->address);
    Memory::Write32(module + kModuleSize, std::max(resident, oldSize));
    Memory::Write32(module + kModuleRso, pin->address);
    ops.registerRange(ctx, module);
    ops.locateAndLink(ctx, module, pin->address, pin->address + fixed);
}

void SetPinsForTest(const Pin* pins, size_t count)
{
    g_pins = pins;
    g_pinCount = count;
    UpdateRange();
}

} // namespace Prime3Rso

// ---- The game's side: its own translated functions, by address. ----
#ifndef PRIME3_RSO_PIN_NO_NATIVES
namespace {

// Prime 3 addresses are not in Mario Kart's version table (MKW_GUEST_FUNC checks them against it), so look the
// game's translated functions up by plain address. The runtime is built as PAL for other games: addresses map to themselves.
#define PRIME3_GUEST(addr)                                                                     \
    (*[] {                                                                                     \
        static const ::GuestFunctions::Entry entry = ::GuestFunctions::BaseTranslation(0x##addr##u); \
        return entry;                                                                          \
    }())


uint32_t GuestFixedSize(CpuContext* ctx, uint32_t rso)
{
    ctx->gpr[3] = rso;
    ctx->gpr[4] = 1;
    PRIME3_GUEST(80541A30)(ctx);  // RSOGetFixedSize
    return ctx->gpr[3];
}

void GuestFree(CpuContext* ctx, uint32_t address)
{
    ctx->gpr[3] = address;
    PRIME3_GUEST(803825E0)(ctx);
}

void GuestRegisterRange(CpuContext* ctx, uint32_t module)
{
    ctx->gpr[3] = module + 36;
    ctx->gpr[4] = Memory::Read32(module + 0);
    ctx->gpr[5] = Memory::Read32(module + Prime3Rso::kModuleBuffer);
    ctx->gpr[6] = Memory::Read32(module + Prime3Rso::kModuleSize);
    PRIME3_GUEST(803E6AFC)(ctx);
}

void GuestLocateAndLink(CpuContext* ctx, uint32_t module, uint32_t rso, uint32_t bss)
{
    ctx->gpr[3] = rso;
    ctx->gpr[4] = bss;
    ctx->gpr[5] = 0;
    ctx->gpr[6] = Memory::Read32(module + 0);
    PRIME3_GUEST(8019F7B8)(ctx);
}

void Fatal(const char* message)
{
    std::fprintf(stderr, "[rso] %s\n", message);
    ShowRuntimeFatalPopup("Module loading failed", message);
}

} // namespace

extern "C" void Prime3_LinkRso_8019f684(CpuContext* ctx)
{
    static const Prime3Rso::GuestOps ops{GuestFixedSize, GuestFree, GuestRegisterRange, GuestLocateAndLink, Fatal};
    const uint32_t module = ctx->gpr[3];
    // The game reads OSGetTime (0x804E824C) before and after linking, only to time it. OSGetTime is a native
    // (no translated code to call by address, first boot 19), and the result is not used: left out.
    Prime3Rso::LinkModule(ctx, module, ops);
}
REGISTER_NATIVE_REPLACEMENT_AS(0x8019F684, Prime3_LinkRso_8019f684, "Prime3 RSO link at pinned address");

extern "C" void Prime3_Free_803825e0(CpuContext* ctx)
{
    if (Prime3Rso::IsPinned(ctx->gpr[3])) return;
    PRIME3_GUEST(803825E0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x803825E0, Prime3_Free_803825e0, "Prime3 heap free (ignores pinned RSO buffers)");

// ---- Second loader: the Home Button Menu (RSO_rhbm) does not go through 0x8019F684 (first boot 16). ----
// 0x800CD0DC loads the HBM package as consecutive resources in one MEM2 block at the global r13-0x2704:
// 0x800CCE6C(package, n) returns base + the sizes of resources 0..n-1 (sizes at package+40+4*i), resource 0 is
// the RSO. 0x800CD0DC then links it in place with 0x8019F7B8 (BSS after the resident part when the file's size
// leaves room, else from the heap) and looks up HBMSize/HBMInit/... in it; 0x800CD424 unloads it with
// 0x8019F8FC on 0x800CCE6C(package, 0) again. So this wrapper hands out the pinned address for resource 0:
// the first time after the file was read it copies the file there and marks the original header (word 0, the
// unused "next" link of an unlinked file) so later calls do not copy over the linked module; a new read of the
// file overwrites the mark and the next call copies again.
namespace {
constexpr uint32_t kPackageResourceSizes = 40;
constexpr uint32_t kMovedMark = 0x50494E21;  // "PIN!"

uint32_t g_lastMovedPin = 0;
}

extern "C" void Prime3_HbmResource_800cce6c(CpuContext* ctx)
{
    const uint32_t package = ctx->gpr[3];
    const int32_t index = static_cast<int32_t>(ctx->gpr[4]);
    PRIME3_GUEST(800CCE6C)(ctx);
    const uint32_t rso = ctx->gpr[3];
    if (index != 0 || Prime3Rso::IsPinned(rso)) return;

    if (Memory::Read32(rso) == kMovedMark && g_lastMovedPin != 0) {
        ctx->gpr[3] = g_lastMovedPin;
        return;
    }
    const uint32_t fileSize = Memory::Read32(package + kPackageResourceSizes);
    const uint32_t r3 = ctx->gpr[3];
    const uint32_t fixedRaw = GuestFixedSize(ctx, rso);
    ctx->gpr[3] = r3;
    const Prime3Rso::Pin* pin = Prime3Rso::FindPin(rso, fixedRaw);
    char message[256];
    if (pin == nullptr) {
        std::snprintf(message, sizeof message,
                      "The game loaded a module that was not translated through the HBM loader 0x800CD0DC "
                      "(resident size 0x%X at 0x%08X).", fixedRaw, rso);
        Fatal(message);
        return;
    }
    uint8_t* to = Memory::GetPointer(pin->address, pin->room);
    const uint8_t* from = Memory::GetPointer(rso, fileSize);
    if (fileSize > pin->room || to == nullptr || from == nullptr) {
        std::snprintf(message, sizeof message, "Module %s (file 0x%X at 0x%08X) does not fit its pinned area 0x%08X+0x%X.",
                      pin->name, fileSize, rso, pin->address, pin->room);
        Fatal(message);
        return;
    }
    std::memmove(to, from, fileSize);
    std::memset(to + fileSize, 0, pin->room - fileSize);
    Memory::Write32(rso, kMovedMark);
    g_lastMovedPin = pin->address;
    std::fprintf(stderr, "[rso] %s: moved from 0x%08X to its pinned address 0x%08X (HBM loader)\n", pin->name, rso,
                 pin->address);
    ctx->gpr[3] = pin->address;
}
REGISTER_NATIVE_WRAPPER_AS(0x800CCE6C, Prime3_HbmResource_800cce6c, "Prime3 HBM package: RSO at its pinned address");

// Locate and link (0x8019F7B8: r3 RSO, r4 BSS). The HBM loader passes a BSS it allocated from the heap, but the
// translated module code addresses its globals at the pinned BSS, right after the fixed part. Left alone, the game
// cleared the heap block while the pinned BSS kept bytes of the relocation tables copied there; HBM's instance
// pointer read 0x7C, and unloading HBM when the first level loaded called through it (first boot 28). Hand the
// game the pinned BSS: it then locates, links and clears exactly what the translated code uses. The heap block
// stays unused until the game frees it on unload.
extern "C" void Prime3_LocateAndLink_8019f7b8(CpuContext* ctx)
{
    const uint32_t rso = ctx->gpr[3];
    if (Prime3Rso::IsPinned(rso)) {
        // RSOGetFixedSize overwrites the argument registers; keep r3..r6 for the call below.
        uint32_t args[4];
        std::memcpy(args, &ctx->gpr[3], sizeof args);
        const uint32_t fixedRaw = GuestFixedSize(ctx, rso);
        std::memcpy(&ctx->gpr[3], args, sizeof args);
        if (const Prime3Rso::Pin* pin = Prime3Rso::FindPin(rso, fixedRaw); pin != nullptr && pin->address == rso) {
            const uint32_t pinnedBss = pin->address + ((pin->fixed + 31u) & ~31u);
            if (ctx->gpr[4] != pinnedBss) {
                std::fprintf(stderr, "[rso] %s: BSS 0x%08X -> pinned 0x%08X\n", pin->name, ctx->gpr[4], pinnedBss);
                ctx->gpr[4] = pinnedBss;
            }
        }
    }
    PRIME3_GUEST(8019F7B8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8019F7B8, Prime3_LocateAndLink_8019f7b8, "Prime3 RSO locate/link: BSS at the pinned address");
#endif
