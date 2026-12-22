// Looking with a stick (see stick_look.h). Four calls are inserted into the translated code by
// scripts/patch_shards.py, at points the game passes once a frame while the player has control:
//   Prime3_LookBegin  start of 0x801522E0 (wanted view angles from the pointer)
//   Prime3_LookPitch  0x801525F4 in it, the wanted up/down angle is in player+0x780 and may still be overruled after
//   Prime3_LookCamera 0x8007FABC in 0x8007F904 (first-person camera): with the lock button held and no target the game
//                     freezes the camera where it points; not 0 lets it follow the player's angle
//   Prime3_LookYaw    0x80179DB0 in 0x801799A8 (walking and turning), after the game has set the turn speed
// Player fields: +0x358 Morph Ball state, +0x370 lock-on (1 target, 3 grapple swing), +0x77C up/down angle, +0x3C1C its
// speed, +0x3C18 bit 7 lock button held, +0x3E70 held in place. Field meanings checked against PrimeHack's notes for this disc.
#define RECOMP_GAME_NATIVE_SOURCE 1
#if !defined(RECOMP_GAME_PRIME3)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ppc_runtime.h"
#include "stick_look.h"

namespace {
constexpr uint32_t kStateManager = 0x805C4F98u;
constexpr float kMaxRaise = 1.45f; // radians

float ReadF(uint32_t a) { return std::bit_cast<float>(Memory::Read32(a)); }
void WriteF(uint32_t a, float v) { Memory::Write32(a, std::bit_cast<uint32_t>(v)); }
bool IsPointer(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u); }
// Follows a chain of pointers; 0 when one of them is not a pointer.
uint32_t Follow(uint32_t a, std::initializer_list<uint32_t> offsets) {
    for (uint32_t o : offsets) {
        if (!IsPointer(a)) return 0;
        a = Memory::Read32(a + o);
    }
    return IsPointer(a) ? a : 0;
}

bool MenuPointer() { return Memory::Read8(0x805C70C7u) != 0; }
bool VisorMenuOpen() {
    const uint32_t menu = Memory::Read32(0x8067DC0Cu);
    return IsPointer(menu) && Memory::Read32(menu + 0x1708u) == 3;
}
// The fight with Meta Ridley is a fall: the view is fixed and the pointer aims.
bool FallingFight() {
    static const bool force = std::getenv("PRIME_FORCE_FALL") != nullptr; // test aid
    if (force && StickLook::g.seen.load(std::memory_order_relaxed) != 0) return true;
    const uint32_t boss = Follow(Memory::Read32(0x8067C0E4u), {0x6E0u, 0x24u});
    if (boss == 0 || Memory::Read8(boss + 0xB3u) == 8) return false;
    const uint32_t name = Memory::Read32(boss + 0x150u);
    if (!IsPointer(name)) return false;
    static constexpr char kName[] = "Meta Ridley";
    const uint32_t step = Memory::Read8(name) == 0 ? 2 : 1; // one or two bytes a letter
    for (uint32_t i = 0; i + 1 < sizeof kName; ++i)
        if (Memory::Read8(name + i * step + (step - 1)) != static_cast<uint8_t>(kName[i])) return false;
    return true;
}

// How far up the camera looks, so that the view stays where it is after a lock-on ends.
bool CameraRaise(float& out) {
    const uint32_t manager = Follow(kStateManager + 0x10u, {0u, 0xCu});
    const uint32_t objects = Follow(kStateManager, {0u, 0x1010u});
    if (manager == 0 || objects == 0) return false;
    const uint32_t id = Memory::Read16(manager + 0x16u) & 0x3FFu;
    const uint32_t camera = Memory::Read32(objects + (id << 3) + 4);
    if (!IsPointer(camera)) return false;
    const float z = ReadF(camera + 0x3Cu + 0x24u); // rows of 4: right, forward, up, place; forward.z
    if (!(std::fabs(z) <= 1.0f)) return false;
    out = std::asin(z);
    return true;
}

// CDisplayManager::PlayerInCinematic. The game levels the view during one.
bool InCinematic() {
    const uint32_t cameras = Follow(kStateManager + 0x38u, {0u, 0x34u, 0x30u});
    return cameras != 0 && (Memory::Read32(cameras + 0x38u) & 0x20000000u) != 0;
}

// Test aid PRIME_LEVER_TRACE: what the levers and locks of the level do (types from PrimeHack's notes).
void TraceLevers(uint32_t player, bool hand) {
    static uint32_t frame = 0;
    static bool lastHand = false;
    static uint32_t last[1024][2];
    static bool seen[1024];
    if (hand != lastHand) std::printf("[lever] hand %d\n", lastHand = hand);
    const uint32_t objects = Follow(kStateManager, {0u, 0x1010u});
    if (objects == 0) return;
    ++frame;
    // PRIME_LEVER_GOTO="number distance": 300 frames in, stand Samus in front of that object, looking at it.
    static int target = -1;
    static float distance = 2.0f;
    static const bool go = [] { const char* g = std::getenv("PRIME_LEVER_GOTO"); return g != nullptr && std::sscanf(g, "%d %f", &target, &distance) >= 1; }();
    if (go && frame >= 300 && frame < 330) {
        const uint32_t e = Memory::Read32(objects + (static_cast<uint32_t>(target) << 3) + 4);
        if (IsPointer(e)) {
            // The lever's front is against its own forward direction; a negative distance takes the other side.
            const float fx = ReadF(e + 0x40u), fy = ReadF(e + 0x50u);
            const float ex = ReadF(e + 0x48u), ey = ReadF(e + 0x58u), ez = ReadF(e + 0x68u);
            const float side = distance < 0.0f ? -1.0f : 1.0f;
            const float m[3][3] = {{fy * side, fx * side, 0}, {-fx * side, fy * side, 0}, {0, 0, 1}};
            for (uint32_t row = 0; row < 3; ++row)
                for (uint32_t column = 0; column < 3; ++column) WriteF(player + 0x3Cu + row * 16 + column * 4, m[row][column]);
            WriteF(player + 0x48u, ex - fx * distance);
            WriteF(player + 0x58u, ey - fy * distance);
            WriteF(player + 0x68u, ez - 1.0f);
        }
    }
    if (frame == 200) // every object of the level, by type
        for (uint32_t i = 0; i < 1024; ++i) {
            const uint32_t e = Memory::Read32(objects + (i << 3) + 4);
            const uint32_t table = IsPointer(e) ? Memory::Read32(e) : 0;
            if (IsPointer(table))
                std::printf("[object] %u table %08X type %08X state %08X at %.1f %.1f %.1f\n", i, table, Memory::Read32(table + 0xCu),
                            Memory::Read32(e + 0x14Cu), ReadF(e + 0x48u), ReadF(e + 0x58u), ReadF(e + 0x68u));
        }
    if (frame % 6 != 0) return;
    for (uint32_t i = 0; i < 1024; ++i) {
        const uint32_t e = Memory::Read32(objects + (i << 3) + 4);
        if (!IsPointer(e)) continue;
        const uint32_t table = Memory::Read32(e);
        if (!IsPointer(table)) continue;
        const uint32_t type = Memory::Read32(table + 0xCu);
        if (type != 0x802E2508u && type != 0x802E2540u && table != 0x80599B50u) continue;
        const uint32_t state = Memory::Read32(e + 0x14Cu), progress = static_cast<uint32_t>(ReadF(e + 0x154u) * 20.0f);
        if (state == last[i][0] && progress == last[i][1] && seen[i]) continue;
        if (!seen[i])
            std::printf("[lever] %u at %.1f %.1f %.1f forward %.2f %.2f, Samus at %.1f %.1f %.1f\n", i, ReadF(e + 0x48u), ReadF(e + 0x58u), ReadF(e + 0x68u),
                        ReadF(e + 0x40u), ReadF(e + 0x50u), ReadF(player + 0x48u), ReadF(player + 0x58u), ReadF(player + 0x68u));
        seen[i] = true;
        std::printf("[lever] %s %u state %u progress %.2f hand %d\n", type == 0x802E2508u ? "action" : type == 0x802E2540u ? "lock" : "scanner",
                    i, state, ReadF(e + 0x154u), hand);
        last[i][0] = state;
        last[i][1] = progress;
    }
}

// Whether one of the level's levers (CScriptContextSensitiveAction) is in use: its state at +0x14C is above 0 then, by
// PrimeHack's notes. Looks through a part of the objects each frame and keeps the levers it finds.
bool LeverInUse() {
    constexpr uint32_t kObjects = 1024, kPart = 64;
    static uint32_t next = 0, count = 0, levers[16];
    static int lines = 0;
    static uint32_t lastState = 0;
    const uint32_t objects = Follow(kStateManager, {0u, 0x1010u});
    if (objects == 0) return false;
    const auto lever = [objects](uint32_t i) -> uint32_t {
        const uint32_t e = Memory::Read32(objects + (i << 3) + 4);
        if (!IsPointer(e)) return 0;
        const uint32_t table = Memory::Read32(e);
        return IsPointer(table) && Memory::Read32(table + 0xCu) == 0x802E2508u ? e : 0;
    };
    for (uint32_t end = next + kPart; next < end; ++next)
        if (lever(next) != 0 && count < 16 && std::find(levers, levers + count, next) == levers + count) levers[count++] = next;
    next %= kObjects;
    uint32_t state = 0;
    for (uint32_t i = 0; i < count;) {
        const uint32_t e = lever(levers[i]);
        if (e == 0) {
            levers[i] = levers[--count];
            continue;
        }
        const uint32_t s = Memory::Read32(e + 0x14Cu);
        if (s > state && s < 16) state = s;
        ++i;
    }
    if (state != lastState && lines < 200) {
        ++lines;
        std::printf("[motion] lever state %u, %u levers here\n", state, count);
    }
    lastState = state;
    return state != 0;
}

StickLook::Mode s_mode = StickLook::Mode::Pointer;
uint32_t s_frames = 0;
float s_raise = 0.0f;   // the angle the stick has reached; the game levels its own when the lock button is let go
bool s_holds = false;   // s_raise is valid

void SetRaise(uint32_t player, float value) {
    WriteF(player + 0x77Cu, value);
    WriteF(player + 0x780u, value);
    WriteF(player + 0x3C1Cu, 0.0f);
    s_raise = value;
    s_holds = true;
}
float Raised(uint32_t player, uint32_t input) {
    const float dt = std::clamp(ReadF(input), 0.0f, 0.1f);
    const bool scripted = Memory::Read8(player + 0x3B40u) == 1; // the game leads the view itself
    float from = s_holds && !scripted ? s_raise : ReadF(player + 0x77Cu);
    const float raise = StickLook::g.raise.load(std::memory_order_relaxed);
    // The camera tilts at most ~60 degrees (1.05 rad) a second and the stick asked for up to ~110: the wanted angle ran
    // up to 45 degrees ahead and the view glided on for up to a second after the stick was let go. Build 32 held it
    // near the camera's own pitch, but on a slope the game tilts the camera too and the view locked (build 35 report).
    // Now the wanted angle never moves faster than the camera can follow (same stick curve, scaled), so it never
    // runs ahead and the view stops with the stick.
    constexpr float kCameraRate = 0.95f; // radians a second, a little under the camera's limit
    const float rate = std::clamp(raise * (kCameraRate / 1.9f), -kCameraRate, kCameraRate);
    return std::clamp(from + rate * dt, -kMaxRaise, kMaxRaise);
}
} // namespace

// Once a frame, whether or not the game runs the player's usual controls (prime3_os_natives.cpp, frame end).
extern "C" void Prime3_LookFrame() {
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    const int64_t now = StickLook::NowMs();
    const bool falling = FallingFight() && !MenuPointer() && !VisorMenuOpen();
    StickLook::g.falling.store(falling ? now : -1000, std::memory_order_relaxed);
    static bool last = false;
    static int lines = 0;
    if (falling != last && lines < 100) {
        ++lines;
        std::printf("[look] falling fight %d (controls ran %lld ms ago, hand %d)\n", falling,
                    static_cast<long long>(now - StickLook::g.seen.load(std::memory_order_relaxed)), StickLook::g.hand.load());
    }
    last = falling;
}

extern "C" void Prime3_LookBegin(uint32_t player, uint32_t input) {
    using StickLook::Mode;
    const int64_t now = StickLook::NowMs();
    if (now - StickLook::g.seen.load(std::memory_order_relaxed) > 200) s_holds = false; // a cutscene or menu came between
    StickLook::g.seen.store(now, std::memory_order_relaxed);
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    const uint32_t lock = Memory::Read32(player + 0x370u);
    // How many scripts hold the player in place (the game's SetPlayerImmovable): Samus works a panel, a keypad or a
    // lever. The pointer is her hand then.
    const bool hand = Memory::Read32(player + 0x3E70u) != 0;
    StickLook::g.hand.store(hand, std::memory_order_relaxed);
    StickLook::g.lever.store(LeverInUse(), std::memory_order_relaxed);
    static const bool levers = std::getenv("PRIME_LEVER_TRACE") != nullptr;
    if (levers) TraceLevers(player, hand);
    if (MenuPointer()) s_mode = Mode::Pointer;
    else if (FallingFight()) s_mode = VisorMenuOpen() ? Mode::Pointer : Mode::Falling;
    else if (VisorMenuOpen()) s_mode = Mode::VisorMenu;
    else if (Memory::Read32(player + 0x358u) != 0) s_mode = Mode::Ball;
    else if (hand) s_mode = Mode::Pointer;
    else if (lock == 1 || lock == 3) s_mode = Mode::Locked;
    else s_mode = Mode::Look;
    StickLook::g.mode.store(static_cast<int>(s_mode), std::memory_order_relaxed);
    if (s_mode == Mode::Ball || s_mode == Mode::Pointer || s_mode == Mode::Falling || InCinematic()) s_holds = false;
    // Somebody else set the angle since (the landing scene, a script): go on from there.
    if (s_holds && std::fabs(ReadF(player + 0x77Cu) - s_raise) > 0.001f) s_raise = ReadF(player + 0x77Cu);
    float camera = 0.0f;
    const bool known = CameraRaise(camera);
    static const bool trace = std::getenv("PRIME_LOOK_TRACE") != nullptr;
    if (trace && ++s_frames % 30 == 0)
        std::printf("[look] mode %d lock %u held %u raise %.3f camera %.3f turn %.2f speed %.2f form %u at %.2f %.2f %.2f cinematic %d own %.3f\n", static_cast<int>(s_mode), lock,
                    Memory::Read8(player + 0x3C18u) >> 7, ReadF(player + 0x77Cu), camera,
                    StickLook::g.turn.load(std::memory_order_relaxed), ReadF(player + 0x18Cu),
                    Memory::Read32(player + 0x358u), ReadF(player + 0x48u), ReadF(player + 0x58u), ReadF(player + 0x68u), InCinematic(), s_holds ? s_raise : -9.0f);
    // PRIME_LOOK_TRACE=2: every frame, the stick's turn, the player's and the camera's heading (degrees).
    static const bool everyFrame = trace && std::getenv("PRIME_LOOK_TRACE")[0] == '2';
    if (everyFrame) {
        const uint32_t manager = Follow(kStateManager + 0x10u, {0u, 0xCu});
        const uint32_t objects = Follow(kStateManager, {0u, 0x1010u});
        float camYaw = -999.0f;
        if (manager != 0 && objects != 0) {
            const uint32_t cam = Memory::Read32(objects + ((Memory::Read16(manager + 0x16u) & 0x3FFu) << 3) + 4);
            if (IsPointer(cam)) camYaw = std::atan2(ReadF(cam + 0x40u), ReadF(cam + 0x50u)) * 57.2958f;
        }
        std::printf("[look2] %lld turn %.3f player %.2f camera %.2f spin %.3f %.3f %.3f raise %.3f pitch %.2f wanted %.2f\n", static_cast<long long>(now),
                    StickLook::g.turn.load(std::memory_order_relaxed),
                    std::atan2(ReadF(player + 0x40u), ReadF(player + 0x50u)) * 57.2958f, camYaw,
                    ReadF(player + 0x184u), ReadF(player + 0x188u), ReadF(player + 0x18Cu), StickLook::g.raise.load(std::memory_order_relaxed), camera * 57.2958f, ReadF(player + 0x77Cu) * 57.2958f);
    }
    if (s_mode == Mode::Locked && known) SetRaise(player, std::clamp(camera, -kMaxRaise, kMaxRaise));
    // With the lock button held the game leaves the view angle alone and skips Prime3_LookPitch.
    if (InCinematic()) return;
    if (s_mode == Mode::Look && (Memory::Read8(player + 0x3C18u) & 0x80u) != 0) SetRaise(player, Raised(player, input));
}

extern "C" void Prime3_LookPitch(uint32_t player, uint32_t input) {
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    if (s_mode == StickLook::Mode::Look) SetRaise(player, Raised(player, input));
    else if (s_mode == StickLook::Mode::VisorMenu) SetRaise(player, ReadF(player + 0x77Cu));
}

extern "C" void Prime3_LookYaw(CpuContext* ctx, uint32_t player, uint32_t stack) {
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    if (s_mode != StickLook::Mode::Look && s_mode != StickLook::Mode::VisorMenu) return;
    const float turn = s_mode == StickLook::Mode::Look ? -StickLook::g.turn.load(std::memory_order_relaxed) : 0.0f;
    static const ::GuestFunctions::Entry setTurn = ::GuestFunctions::BaseTranslation(0x80139074u); // SetAngularVelocityOR
    const CpuContext saved = *ctx; // the translated caller may count on any register here
    const uint32_t axis = stack + 0x90u; // the caller's own scratch vector for the same call
    WriteF(axis, 0.0f);
    WriteF(axis + 4, 0.0f);
    WriteF(axis + 8, turn);
    ctx->gpr[1] = stack;
    ctx->gpr[3] = player;
    ctx->gpr[4] = axis;
    setTurn(ctx);
    *ctx = saved;
}

extern "C" uint32_t Prime3_LookCamera(uint32_t state) {
    return StickLook::g.enabled.load(std::memory_order_relaxed) && StickLook::Current() == StickLook::Mode::Look ? 1u : state;
}
