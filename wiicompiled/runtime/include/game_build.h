#pragma once
// Which game this runtime build is for.
//
// The runtime was written for Mario Kart Wii: its HLE natives, data addresses (MKW_GADDR) and calls into
// game code (MKW_GUEST_FUNC) all name Mario Kart addresses. A build for another game defines one
// RECOMP_GAME_<name> for every translation unit, runtime and generated code alike (CMake: -DRECOMP_GAME=prime3).
// In such a build:
//   - registrations in the runtime's own sources are compiled but dropped (abi_bridge.h); the game's own
//     natives define RECOMP_GAME_NATIVE_SOURCE before their first include and register normally;
//   - MKW_GADDR yields an unmapped "foreign" address 0x7Fxxxxxx, so Mario Kart code that is reached faults on
//     its first access and the crash report names the Mario Kart address (guest_region.h);
//   - Mario Kart's call catalog (native_cpu_calls.inc) is left out of translated code (dispatch.h);
//   - Mario Kart-only features (StaticR constructors, music attenuation, motion tricks, Discord) stay off.
// Without a RECOMP_GAME_* define the build is Mario Kart's, unchanged.
//
// The generated code of a non-Mario Kart game must be compiled with the same define, or Mario Kart's call
// catalog would send calls at Mario Kart addresses to graphics natives.

#if defined(RECOMP_TRILOGY)
// One of the four programs on the Metroid Prime Trilogy disc (CMake: -DRECOMP_GAME=mp1, mp2, mp3 or fe). They share
// Prime 3's engine and SDK, so RECOMP_GAME_PRIME3 is set as well; projects/<game>/include comes first in the include path.
#if !defined(RECOMP_GAME_PRIME3)
#error "RECOMP_TRILOGY needs RECOMP_GAME_PRIME3"
#endif
#include "game_facts.inc"
#define RECOMP_GAME_IS_MKW 0
#define RECOMP_GAME_TITLE RECOMP_TRILOGY_TITLE
#elif defined(RECOMP_GAME_PRIME3)
#define RECOMP_GAME_IS_MKW 0
#define RECOMP_GAME_TITLE "Metroid Prime 3: Corruption"
#else
#define RECOMP_GAME_IS_MKW 1
#define RECOMP_GAME_TITLE "Mario Kart Wii"
#endif
