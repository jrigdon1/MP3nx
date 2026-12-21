// A runtime-style source: Mario Kart registrations (no RECOMP_GAME_NATIVE_SOURCE).
#include "abi_bridge.h"
extern "C" void TestMkwNative_8016d3a4(CpuContext*) {}
REGISTER_NATIVE_FUNCTION(0x8016D3A4, TestMkwNative_8016d3a4);
uint32_t TestMkwDataAddress() { return MKW_GADDR(80386F60); }
bool TestMkwIs(uint32_t target) { return ::GuestRegion::Is<0x80386F60u>(target); }
// Listed in prime3_sdk_map.inc: StmReady and the stripped OSJoinThread; EGG's sSystem is not listed.
uint32_t TestMkwMappedAddress() { return MKW_GADDR(80386934); }
uint32_t TestMkwStrippedAddress() { return MKW_GADDR(801AA3AC); }
uint32_t TestMkwUnlistedAddress() { return MKW_GADDR(80386F60); }
bool TestMkwIsMapped(uint32_t target) { return ::GuestRegion::Is<0x80386934u>(target); }
bool TestCatalogSeesSetVtxDesc() { return KnownTypedNativeCpuCall<0x8016D3A4u>::kAvailable; }
