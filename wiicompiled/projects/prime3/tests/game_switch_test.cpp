// Checks the RECOMP_GAME_PRIME3 switch (runtime/include/game_build.h). Build: build_game_switch_test.sh.
#define RECOMP_GAME_NATIVE_SOURCE 1
#include "abi_bridge.h"
#include <cstdio>
extern "C" void TestPrime3Native_8019f684(CpuContext*) {}
REGISTER_NATIVE_FUNCTION(0x8019F684, TestPrime3Native_8019f684);
uint32_t TestMkwDataAddress();
bool TestMkwIs(uint32_t);
bool TestCatalogSeesSetVtxDesc();
uint32_t TestMkwMappedAddress();
uint32_t TestMkwStrippedAddress();
uint32_t TestMkwUnlistedAddress();
bool TestMkwIsMapped(uint32_t);
extern "C" void GX_HLE_FIFO_Write8(uint8_t) {}
extern "C" void GX_HLE_FIFO_Write16(uint16_t) {}
extern "C" void GX_HLE_FIFO_Write32(uint32_t) {}
extern "C" void GX_HLE_FIFO_WriteFloat(float) {}
static int g_failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++g_failures; } } while (0)
int main()
{
#if defined(RECOMP_GAME_PRIME3)
    CHECK(TranslatedFunctionRegistry::FindByAddressPtr(0x8016D3A4u) == nullptr);   // Mario Kart's: dropped
    CHECK(TranslatedFunctionRegistry::FindByAddressPtr(0x8019F684u) != nullptr);   // Prime 3's: kept
    CHECK(TestMkwDataAddress() == 0x7F386F60u);                                   // not in the SDK map
    CHECK(::GuestRegion::IsForeignGameAddress(TestMkwDataAddress()));
    CHECK(::GuestRegion::ForeignGameAddressOrigin(TestMkwDataAddress()) == 0x80386F60u);
    CHECK(!TestMkwIs(0x80386F60u) && !TestMkwIs(0x7F386F60u));
    CHECK(TestMkwMappedAddress() == 0x8067E50Cu);                                 // StmReady
    CHECK(TestMkwIsMapped(0x8067E50Cu) && !TestMkwIsMapped(0x80386934u));
    CHECK(TestMkwStrippedAddress() == 0x7F1AA3ACu);                               // OSJoinThread: stripped
    static_assert(::GuestRegion::Prime3Address(0x801A65ACu) == 0x804E3CBCu);   // OSDisableInterrupts
    CHECK(!TestCatalogSeesSetVtxDesc());
    CHECK(::GuestRegion::CurrentFacts().gameCode == 0x524D3345u);
    CHECK(kDefaultEntryAddress == 0x80006320u);
    CHECK(Memory::kOverlaySize == 0x00700000u && Memory::kOverlayBase + Memory::kOverlaySize >= 0x81E06300u);
#else
    CHECK(TranslatedFunctionRegistry::FindByAddressPtr(0x8016D3A4u) != nullptr);
    CHECK(TranslatedFunctionRegistry::FindByAddressPtr(0x8019F684u) != nullptr);
    CHECK(TestMkwDataAddress() == 0x80386F60u);
    CHECK(TestMkwIs(0x80386F60u));
    CHECK(TestMkwMappedAddress() == 0x80386934u);
    CHECK(TestMkwIsMapped(0x80386934u));
    CHECK(TestMkwStrippedAddress() == 0x801AA3ACu);
    CHECK(kDefaultEntryAddress == 0x800060A4u);
    CHECK(Memory::kOverlaySize == 0x00200000u);
#endif
    std::printf(g_failures ? "%d FAILED\n" : "ALL OK\n", g_failures);
    return g_failures != 0;
}
