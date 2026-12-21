#pragma once
// Metroid Prime 3 loads its RSO modules into memory from the game heap, at addresses chosen at run time.
// The translator translated every module for one fixed ("pinned") address, so the link step must put each
// module there. See prime3_rso_pin.cpp and D:/mp3recomp/NOTES.md.

#include <cstddef>
#include <cstdint>

struct CpuContext;

namespace Prime3Rso {

struct Pin {
    const char* name;
    uint32_t address;  // where the module was translated for
    uint32_t room;     // bytes reserved there: also holds the relocation tables while the game links
    uint32_t crc;      // CRC-32 of the resident part of the file (everything before the internal relocations)
    uint32_t fixed;    // RSOGetFixedSize(rso, 1)
    uint32_t bss;
};

// The game functions the link step calls. The game's natives fill these with its own translated code.
struct GuestOps {
    uint32_t (*fixedSize)(CpuContext* ctx, uint32_t rso);  // RSOGetFixedSize(rso, 1)
    void (*free)(CpuContext* ctx, uint32_t address);
    void (*registerRange)(CpuContext* ctx, uint32_t module);  // the game's own bookkeeping of the module's memory
    void (*locateAndLink)(CpuContext* ctx, uint32_t module, uint32_t rso, uint32_t bss);
    void (*fatal)(const char* message);
};

// Offsets in the game's module object (from its code at 0x8019F250 .. 0x8019F7B8).
constexpr uint32_t kModuleBuffer = 16;  // heap buffer holding the module
constexpr uint32_t kModuleSize = 20;    // its size
constexpr uint32_t kModuleRso = 24;     // the RSO header (start of the buffer)
constexpr uint32_t kRsoBssSize = 0x1C;

uint32_t Crc32(const uint8_t* data, size_t length);
const Pin* FindPin(uint32_t rso, uint32_t fixed);
// True for any address in the pinned area: those buffers belong to no heap and must never be freed.
bool IsPinned(uint32_t address);
// The work of the game's link function 0x8019F684, but with the module moved to its pinned address.
void LinkModule(CpuContext* ctx, uint32_t module, const GuestOps& ops);

// Tests replace the generated table.
void SetPinsForTest(const Pin* pins, size_t count);

} // namespace Prime3Rso
