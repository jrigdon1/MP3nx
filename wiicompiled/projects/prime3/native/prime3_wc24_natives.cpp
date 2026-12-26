// WiiConnect24 ended in 2013. The game tried it whenever a save slot was loaded and then reported error 109042.
// scripts/patch_shards.py puts this question into CWiiConnect24::IsEnabled and into the front end's "connecting" popup.
#define RECOMP_GAME_NATIVE_SOURCE 1
#if !defined(RECOMP_GAME_PRIME3)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif
#include <cstdint>
#include "memory.h"

// screen: the front end's screen, or 0 for the general question. A friend voucher the player sends on purpose
// (friend number at +0x494, -1 for none) still goes through and ends in the game's own message.
extern "C" bool Prime3_NoWiiConnect24(uint32_t screen) {
    return screen == 0 || Memory::Read32(screen + 0x494u) == 0xFFFFFFFFu;
}

// The language the game starts with (called at the start of 0x802F1378, patch_shards.py). The game asks this function once at
// boot for its text (0x803CD4B8 takes the number) and later for the HOME menu's, which reads the settings object at +0x18
// directly. The USA disc holds the text in five languages; a USA Wii only ever says English. holder: a pointer to that object.
#include "port_menu.h"
extern "C" int32_t Prime3_Language(uint32_t holder) {
    PortMenu::Get();
    if (const uint32_t settings = Memory::Read32(holder); settings != 0) Memory::Write32(settings + 0x18u, static_cast<uint32_t>(PortMenu::g.startedLanguage));
    return PortMenu::g.startedLanguage;
}
