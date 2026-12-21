#define RECOMP_GAME_NATIVE_SOURCE 1
// Prime 3-only NAND natives: the public async forms the game's save manager (0x803FAA2C) calls, which Mario Kart
// never does (it calls the NANDPrivate* forms, which the runtime replaces). Left translated, they run the real SDK
// code (ISFS ioctls on the fd the HLE keeps in the file info, nandCallback 0x80509174), next to HLE natives for
// open/read/write/close on the same file info: the two disagree about the file state and the save manager's
// request list got a garbage "next" (0x30310100) in its callback 0x803FAD9C (first boot 18).
// The public and private forms differ only in which paths they accept, which the HLE does not check, so these
// forward to the same HLE functions as the private natives:
//   0x80506974 NANDCreateAsync(path, perm, attr, cb, block)          (calls nandCreate 0x805067D8)
//   0x80506BAC NANDDeleteAsync(path, cb, block)                      (ISFS_DeleteAsync 0x805010FC)
//   0x80507F04 NANDSafeOpenAsync(path, info, mode, buf, len, cb, block) (li r10,0 + the body at 0x80507F14;
//              0x80507F0C, li r10,1, is NANDPrivateSafeOpenAsync)
//   0x805074C8 NANDGetPositionAsync(info, pos*, cb, block): same body as NANDGetLengthAsync 0x80507438 but its
//              reply callback 0x805073C4 copies the second word of the file stats (the position)
#if !defined(RECOMP_GAME_PRIME3)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif
#include <cstdint>
#include "abi_bridge.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ppc_runtime.h"

void NandQueueIosCallback(uint32_t callbackPtr, int32_t result, uint32_t callbackArg);
extern "C" int32_t NANDCreate_HLE(uint32_t pathPtr, uint32_t perm, uint32_t attr);
extern "C" int32_t NANDDelete_HLE(uint32_t pathPtr);
extern "C" int32_t NANDSafeOpen_HLE(uint32_t pathPtr, uint32_t fileInfoPtr, uint32_t mode,
                                    uint32_t tempBufferPtr, uint32_t tempBufferSize);
extern "C" int32_t NANDSeek_HLE(uint32_t fileInfoPtr, int32_t offset, int32_t whence);

namespace {
constexpr int32_t kNandSeekCurrent = 1;
// Queued: the result goes only to the callback, as on the console (see NandAsyncReturn in nand_async.cpp).
int32_t Complete(int32_t result, uint32_t callback, uint32_t block) {
    NandQueueIosCallback(callback, result, block);
    return 0;
}
} // namespace

extern "C" int32_t P3_NANDCreateAsync(uint32_t path, uint32_t perm, uint32_t attr, uint32_t callback, uint32_t block) {
    return Complete(NANDCreate_HLE(path, perm, attr), callback, block);
}
PPC_NATIVE_OVERRIDE(80506974, P3_NANDCreateAsync, int32_t,
                    (uint32_t p, uint32_t perm, uint32_t attr, uint32_t cb, uint32_t blk), (p, perm, attr, cb, blk));

extern "C" int32_t P3_NANDDeleteAsync(uint32_t path, uint32_t callback, uint32_t block) {
    return Complete(NANDDelete_HLE(path), callback, block);
}
PPC_NATIVE_OVERRIDE(80506BAC, P3_NANDDeleteAsync, int32_t, (uint32_t p, uint32_t cb, uint32_t blk), (p, cb, blk));

extern "C" int32_t P3_NANDSafeOpenAsync(uint32_t path, uint32_t info, uint32_t mode, uint32_t buffer, uint32_t length,
                                        uint32_t callback, uint32_t block) {
    return Complete(NANDSafeOpen_HLE(path, info, mode, buffer, length), callback, block);
}
PPC_NATIVE_OVERRIDE(80507F04, P3_NANDSafeOpenAsync, int32_t,
                    (uint32_t p, uint32_t i, uint32_t m, uint32_t b, uint32_t l, uint32_t cb, uint32_t blk),
                    (p, i, m, b, l, cb, blk));

extern "C" int32_t P3_NANDGetPositionAsync(uint32_t info, uint32_t outPosition, uint32_t callback, uint32_t block) {
    const int32_t position = NANDSeek_HLE(info, 0, kNandSeekCurrent);
    if (position >= 0 && outPosition != 0) Memory::Write32(outPosition, static_cast<uint32_t>(position));
    return Complete(position < 0 ? position : 0, callback, block);
}
PPC_NATIVE_OVERRIDE(805074C8, P3_NANDGetPositionAsync, int32_t,
                    (uint32_t i, uint32_t out, uint32_t cb, uint32_t blk), (i, out, cb, blk));
