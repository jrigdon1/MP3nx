#pragma once

// Guest addresses are named by their PAL (RMCP01) address. Which address that identity has
// depends on the region the game was translated from, which runtime/game supplies at link
// time, so one compiled runtime serves every region.
//
//   MKW_GADDR(801A9E84)       address of that identity in the running region
//   MKW_GADDR_CT(801A9E84)    same, as a constant expression; translated code only
//
// guest_versions.inc maps PAL ranges to the other regions. A PAL address outside every range
// of a region does not compile.

#include <cstddef>
#include <cstdint>
#if defined(RECOMP_TRILOGY)
#include <game_facts.inc>
#endif

namespace GuestRegion {

enum class Id : uint8_t {
    Pal = 0,
    NtscU = 1,
    NtscJ = 2,
};
inline constexpr size_t kCount = 3;

struct Row {
    uint32_t address[kCount];

    constexpr uint32_t In(Id region) const { return address[static_cast<size_t>(region)]; }
};

struct Range {
    Id region;
    uint32_t first;
    uint32_t last;
    int32_t delta;
};

inline constexpr Range kRanges[] = {
#define MKW_REGION_RANGE(region, first, last, delta) {Id::region, 0x##first##u, 0x##last##u, delta},
#include "guest_abi/guest_versions.inc"
#undef MKW_REGION_RANGE
};
inline constexpr size_t kRangeCount = sizeof(kRanges) / sizeof(kRanges[0]);

constexpr bool Precedes(Id region, uint32_t address, const Range& range) {
    return region < range.region || (region == range.region && address < range.first);
}

constexpr bool RangesAreOrdered() {
    for (size_t i = 0; i < kRangeCount; ++i) {
        const Range& range = kRanges[i];
        if (range.region == Id::Pal || range.first > range.last) {
            return false;
        }
        if (i != 0 && !Precedes(kRanges[i - 1].region, kRanges[i - 1].last, range)) {
            return false;
        }
    }
    return true;
}
static_assert(RangesAreOrdered(), "guest_versions.inc ranges must be sorted by region and PAL address without overlaps");

struct Mapping {
    bool found;
    uint32_t address;
};

constexpr Mapping Map(uint32_t pal, Id region) {
    if (region == Id::Pal) {
        return {true, pal};
    }
    size_t lo = 0;
    size_t hi = kRangeCount;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (Precedes(region, pal, kRanges[mid])) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    if (lo == 0) {
        return {false, 0};
    }
    const Range& range = kRanges[lo - 1];
    if (range.region != region || pal > range.last) {
        return {false, 0};
    }
    return {true, static_cast<uint32_t>(static_cast<int64_t>(pal) + range.delta)};
}

constexpr Row RowOf(uint32_t pal) {
    const Mapping ntscU = Map(pal, Id::NtscU);
    const Mapping ntscJ = Map(pal, Id::NtscJ);
    return ntscU.found && ntscJ.found ? Row{{pal, ntscU.address, ntscJ.address}}
                                      : throw "PAL address outside guest_abi/guest_versions.inc";
}

} // namespace GuestRegion

// Defined by runtime/game for the translated region.
extern "C" const uint8_t kMkwGuestRegion;

namespace GuestRegion {

inline Id Current() noexcept { return static_cast<Id>(kMkwGuestRegion); }

#if defined(RECOMP_GAME_PRIME3)
// A build for another game (see game_build.h) still compiles the Mario Kart HLE code, but a Mario Kart
// address means nothing there: it maps to an unmapped "foreign" address that keeps the low 24 bits, so
// the first access faults and the crash report names the Mario Kart address (see IsForeignGameAddress).
inline constexpr uint32_t kForeignGameAddressBase = 0x7F000000u;
inline constexpr bool IsForeignGameAddress(uint32_t address) noexcept {
    return (address & 0xFF000000u) == kForeignGameAddressBase;
}
inline constexpr uint32_t ForeignGameAddressOrigin(uint32_t address) noexcept {
    return 0x80000000u | (address & 0x00FFFFFFu);
}

// The SDK functions and globals Prime 3 shares with Mario Kart: projects/prime3/include/prime3_sdk_map.inc.
// A Mario Kart address listed there means the Prime 3 address; anything else stays foreign.
struct Prime3SdkEntry {
    uint32_t mkw;
    uint32_t prime3;
};
inline constexpr Prime3SdkEntry kPrime3SdkMap[] = {
#define PRIME3_SDK(mkw, prime3, name) {mkw, prime3},
#if defined(RECOMP_TRILOGY)
#include <prime3_sdk_map.inc>  // projects/<game>/include
#else
#include "../../../projects/prime3/include/prime3_sdk_map.inc"
#endif
#undef PRIME3_SDK
};
inline constexpr uint32_t Prime3Address(uint32_t pal) noexcept {
    for (const Prime3SdkEntry& entry : kPrime3SdkMap) {
        if (entry.mkw == pal && entry.prime3 != 0) {
            return entry.prime3;
        }
    }
    return kForeignGameAddressBase | (pal & 0x00FFFFFFu);
}
#endif

template <uint32_t Pal>
inline uint32_t Address() noexcept {
#if defined(RECOMP_GAME_PRIME3)
    static_assert(RowOf(Pal).address[0] == Pal);
    constexpr uint32_t address = Prime3Address(Pal);
    return address;
#else
    constexpr Row row = RowOf(Pal);
    if constexpr (row.address[1] == Pal && row.address[2] == Pal) {
        return Pal;
    } else {
        return row.In(Current());
    }
#endif
}

// Folds to false at compile time for a constant target that no region uses for Pal.
template <uint32_t Pal>
inline bool Is(uint32_t target) noexcept {
#if defined(RECOMP_GAME_PRIME3)
    static_assert(RowOf(Pal).address[0] == Pal);
    constexpr uint32_t address = Prime3Address(Pal);
    return !IsForeignGameAddress(address) && target == address;
#else
    constexpr Row row = RowOf(Pal);
    return (target == row.address[0] || target == row.address[1] || target == row.address[2]) &&
           target == row.In(Current());
#endif
}

[[noreturn]] void FatalUnknownAddress(uint32_t pal) noexcept;

// For hand-written registrations, which name the PAL address.
inline uint32_t Translate(uint32_t pal) noexcept {
    const Mapping mapping = Map(pal, Current());
    if (!mapping.found) {
        FatalUnknownAddress(pal);
    }
    return mapping.address;
}

struct Facts {
    const char* gameId;
    char letter;
    uint32_t gameCode;
    uint32_t viTvFormat;
    uint32_t mem1ArenaLo;
    // setting.txt defaults for a new NAND
    const char* area;
    const char* model;
    const char* productCode;
    const char* video;
    const char* gameRegion;
};

inline constexpr Facts kFacts[kCount] = {
    {"RMCP01", 'P', 0x524D4350u, 1u, 0x80399180u, "EUR", "RVL-001(EUR)", "LEH", "PAL", "EU"},
    {"RMCE01", 'E', 0x524D4345u, 0u, 0x80394E00u, "USA", "RVL-001(USA)", "LU", "NTSC", "US"},
    {"RMCJ01", 'J', 0x524D434Au, 0u, 0x80398B00u, "JPN", "RVL-001(JPN)", "LJ", "NTSC", "JP"},
};

#if defined(RECOMP_TRILOGY)
inline constexpr Facts kGameFacts RECOMP_TRILOGY_FACTS;
inline const Facts& CurrentFacts() noexcept { return kGameFacts; }
#elif defined(RECOMP_GAME_PRIME3)
// Metroid Prime 3: Corruption (USA). The build stays "PAL" so its addresses map to themselves.
// mem1ArenaLo: the SDK's __ArenaLo (lis/addi at 0x804DE16C in OSInit), 8 KiB above the boot stack top
// (r1 = 0x8069A3A8): the debugger stack sits between. OSInit takes the seeded MEM1 arena lo (0x8000310C) over
// its own value whenever it is nonzero, so the seed must be this address or the heap overlaps that stack.
inline constexpr Facts kGameFacts{"RM3E01", 'E', 0x524D3345u, 0u, 0x8069C3C0u, "USA", "RVL-001(USA)", "LU", "NTSC", "US"};
inline const Facts& CurrentFacts() noexcept { return kGameFacts; }
#else
inline const Facts& CurrentFacts() noexcept { return kFacts[static_cast<size_t>(Current())]; }
#endif

} // namespace GuestRegion

#define MKW_GADDR(pal) (::GuestRegion::Address<0x##pal##u>())

#if defined(MKW_TRANSLATED_GUEST_REGION)
#define MKW_GADDR_CT(pal) \
    (::GuestRegion::RowOf(0x##pal##u).In(static_cast<::GuestRegion::Id>(MKW_TRANSLATED_GUEST_REGION)))
#endif
