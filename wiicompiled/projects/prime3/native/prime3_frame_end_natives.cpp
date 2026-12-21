// Prime 3-only graphics wrappers.
//
// 0x803E9A34, called at the end of every frame (from 0x803E9F78): draws 12 one-unit boxes (288 vertices, colour 0)
// at the centre of the picture with whatever texture stages the previous draw left. The front faces lie exactly on
// the near plane, so the renderer's rounding let one through as a single stuck pixel at the centre of the screen,
// coloured by the last thing drawn (first boot 63). The boxes are not meant to be seen, so they are culled here. The
// routine itself still runs, as it also sets the projection, matrix, depth and vertex state.
#define RECOMP_GAME_NATIVE_SOURCE 1
#if !defined(RECOMP_GAME_PRIME3)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif
#include <cstdint>
#include <dolphin/gx.h>
#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "gx_worker.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ppc_runtime.h"

// Both run in order with the draws (on the GX worker when it is in use), so the mode read is the one in force.
static GXCullMode s_savedCullMode = GX_CULL_NONE;

static void HideDraws()
{
    GX_DEFER_CALL0(HideDraws);
    GXGetCullMode(&s_savedCullMode);
    GXSetCullMode(GX_CULL_ALL);
}

static void ShowDraws()
{
    GX_DEFER_CALL0(ShowDraws);
    GXSetCullMode(s_savedCullMode);
}

extern "C" void Prime3_FrameEndBoxes_803e9a34(CpuContext* ctx)
{
    static const ::GuestFunctions::Entry boxes = ::GuestFunctions::BaseTranslation(0x803E9A34u);
    HideDraws();
    boxes(ctx);
    ShowDraws();
}
REGISTER_NATIVE_WRAPPER_AS(0x803E9A34, Prime3_FrameEndBoxes_803e9a34, "Prime3 frame end: hide the one-pixel boxes");
