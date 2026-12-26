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
#include "mii_convert.h"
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
    // For the log: what the game's Mii library (0x8067E8F0) made of the file with the Switch's Miis.
    static uint32_t miiState = ~0u;
    if (const uint32_t library = Memory::Read32(0x8067E8F0u); library != 0) {
        const uint32_t state = Memory::Read32(library + 0x1B40u), file = Memory::Read32(library + 0x10u);
        if (state != 6 && state != miiState && file != 0) {
            miiState = state;
            // The red the Wii lacks (mii_convert.h) in the library's four lists of hair colours, in place of number 2.
            constexpr uint32_t kReddish = 0x552617FFu;
            if (Memory::Read32(file + 0x1F1C8u) == 0x4E582D4Du && Memory::Read8(file + static_cast<uint32_t>(MiiConvert::kRedAt)) == 1)
                for (uint32_t list : {0x8058A420u, 0x8058A440u, 0x8058A510u, 0x8058A548u})
                    for (uint32_t at = list - 8; at < list + 32; at += 4)
                        if (Memory::Read32(at) == kReddish) Memory::Write32(at, MiiConvert::kRedColor);
            uint32_t records = 0;
            for (uint32_t i = 0; i < 100; ++i) records += Memory::Read32(file + 4 + i * 0x4Au + 0x18u) != 0;
            std::printf("[mii] the game's library: state %u, %u Miis in its file\n", state, records);
        }
    }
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

// The Grapple Lasso button. The game throws (command 28) and yanks (29) on a swing of the Nunchuk; the yank counts only
// when a new swing begins in a short time while the rope is taut, and a swing keeps its signal for 0.85 s, so an
// emulated shake missed about every second time. The commands are answered from the button instead; a press is
// remembered for a moment, so that one a little early still counts. Called at the start of GetPressInput 0x8006244C
// and GetDigitalInput 0x800621C4 (scripts/patch_shards.py).
//
// The yank also needs a taut rope. The game takes the tension from the Nunchuk's gravity reading, (1 - upright) * 4, so
// the player had to tilt it back; an emulated one stands upright and the rope never tightened. Prime3_LassoPull (in the
// rope's routine 0x801744FC) takes the tension from the left stick pulled back as well. Prime3_LassoRope runs at the
// start of the lasso point's own step 0x800DF758, which happens only while the rope is on: r3 +4 flags (0x20 taut),
// +12 tension, +16 time until a yank counts, +24 angle off the wanted direction, +36 last result (4 yanked), +40 time
// the rope may hang loose.
namespace {
struct Rope {
    int64_t since = -10000; // when it got hold
    int64_t step = -10000;  // its last step
    int64_t used = -1;      // the press that has yanked
    int64_t pull = -1;      // when the stick was last pulled back, -1 while it is not
    int said = 0;
} s_rope;
bool RopeOn(int64_t now) { return now - s_rope.step <= 200; }
} // namespace

extern "C" bool Prime3_Lasso(uint32_t command, uint32_t held) {
    if (command != 28 && command != 29) return false;
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return false;
    const int64_t now = StickLook::NowMs(), pressed = StickLook::g.lasso.load(std::memory_order_relaxed);
    const int64_t age = now - pressed;
    if (command == 28) {
        if (held != 0) return age <= 850;
        if (RopeOn(now) || pressed == s_rope.used || age > 200) return false;
        static int64_t said = -1;
        static int lines = 0;
        if (said != pressed && lines++ < 200) std::printf("[lasso] throw, %lld ms after the button\n", static_cast<long long>(age));
        said = pressed;
        return true;
    }
    // A yank: pressed since the rope got hold, not used yet. Pressed while pulling, it waits until the rope is tight.
    if (!RopeOn(now) || pressed <= s_rope.since || pressed == s_rope.used) return false;
    return s_rope.pull >= 0 ? pressed >= s_rope.pull - 1000 && age <= 2500 : age <= 1000;
}

extern "C" void Prime3_LassoPull(double* tension) {
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    *tension = std::max(*tension, static_cast<double>(StickLook::g.pull.load(std::memory_order_relaxed)));
}

extern "C" void Prime3_LassoRope(uint32_t rope) {
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    const int64_t now = StickLook::NowMs();
    const uint32_t result = Memory::Read32(rope + 36);
    if (!RopeOn(now)) {
        s_rope.since = now;
        s_rope.said = 0;
        std::printf("[lasso] rope on\n");
    } else if (result == 4 && s_rope.used != StickLook::g.lasso.load(std::memory_order_relaxed)) {
        s_rope.used = StickLook::g.lasso.load(std::memory_order_relaxed);
        std::printf("[lasso] yanked, %lld ms after the button\n", static_cast<long long>(now - s_rope.used));
    }
    s_rope.step = now;
    const bool pulling = StickLook::g.pull.load(std::memory_order_relaxed) > 0.0f;
    if (!pulling) s_rope.pull = -1;
    else if (s_rope.pull < 0) s_rope.pull = now;
    if (pulling) WriteF(rope + 24, 0.0f); // back is always the right way
    const int state = 1 + (pulling ? 1 : 0) + ((Memory::Read8(rope + 4) & 0x20) != 0 ? 2 : 0);
    static int lines = 0;
    if (state != s_rope.said && lines++ < 300) {
        std::printf("[lasso] stick %s, rope %s: tension %.2f, limit %.2f, %.2f s until a yank counts\n", pulling ? "back" : "free",
                    state > 2 ? "taut" : "loose", ReadF(rope + 12), ReadF(rope + 28), ReadF(rope + 16));
        s_rope.said = state;
    }
}

// The game makes an input record for every step of its world out of the controller's state. At 60 pictures a second that
// is one step for each reading of the controller; at 30 the two or three steps of a picture come at once, share a
// reading, and each saw "just pressed": one press laid two Morph Ball bombs. Called at the end of the record's
// constructor 0x8036D148: a repeated reading has no pressed and released marks, held stays. The record: +4 player,
// +0x18 a count that rises with every reading, then three bytes for each signal, held/pressed/released.
extern "C" void Prime3_InputRecord(uint32_t record) {
    static uint32_t last[4] = {};
    uint32_t& seen = last[Memory::Read32(record + 4) & 3];
    const uint32_t count = Memory::Read32(record + 0x18u);
    if (count == 0) return; // no controller behind it
    if (count != seen) {
        seen = count;
        return;
    }
    for (const auto [at, signals] : {std::pair{244u, 64u}, {440u, 16u}, {492u, 12u}}) {
        for (uint32_t i = 0; i < signals; ++i) {
            const uint32_t s = record + at + i * 3;
            if (Memory::Read8(s + 1) != 0) Memory::Write8(s + 1, 0);
            if (Memory::Read8(s + 2) != 0) Memory::Write8(s + 2, 0);
        }
    }
}

extern "C" void Prime3_LookBegin(uint32_t player, uint32_t input) {
    using StickLook::Mode;
    const int64_t now = StickLook::NowMs();
    if (now - StickLook::g.seen.load(std::memory_order_relaxed) > 200) s_holds = false; // a cutscene or menu came between
    StickLook::g.seen.store(now, std::memory_order_relaxed);
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    const uint32_t lock = Memory::Read32(player + 0x370u);
    static const bool forceLock = std::getenv("PRIME_FORCE_LOCK") != nullptr; // test aid
    // Test aid PRIME_INPUT_TRACE: the 64 on/off and 16 further signals the game made of the controllers this frame.
    static const bool inputs = std::getenv("PRIME_INPUT_TRACE") != nullptr;
    if (inputs) {
        static uint8_t last[132];
        for (uint32_t i = 0; i < 92; ++i) {
            const uint32_t at = i < 64 ? 244 + i * 3 : i < 80 ? 440 + (i - 64) * 3 : 492 + (i - 80) * 3;
            const uint8_t v = Memory::Read8(input + at);
            if (v != last[i]) std::printf("[input] %lld signal %u = %u\n", static_cast<long long>(now), i, last[i] = v);
        }
        static int analog = 0;
        if (++analog % 1 == 0 && std::getenv("PRIME_INPUT_TRACE")[0] == '2') {
            std::printf("[analog] %lld", static_cast<long long>(now));
            for (uint32_t i = 0; i < 46; ++i) std::printf(" %.2f", ReadF(input + 56 + i * 4));
            std::printf("\n");
        }
    }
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
    else if (lock == 1 || lock == 3 || forceLock) s_mode = Mode::Locked; // 3: on a grapple point, zip lines too (0x80182824)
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
    if (StickLook::g.pointing.load(std::memory_order_relaxed)) {
        s_holds = false; // the game's own looking, with the pointer
        return;
    }
    if (s_mode == Mode::Locked && known) SetRaise(player, std::clamp(camera, -kMaxRaise, kMaxRaise));
    // With the lock button held the game leaves the view angle alone and skips Prime3_LookPitch.
    if (InCinematic()) return;
    if (s_mode == Mode::Look && (Memory::Read8(player + 0x3C18u) & 0x80u) != 0) SetRaise(player, Raised(player, input));
}

extern "C" void Prime3_LookPitch(uint32_t player, uint32_t input) {
    if (!StickLook::g.enabled.load(std::memory_order_relaxed) || StickLook::g.pointing.load(std::memory_order_relaxed)) return;
    if (s_mode == StickLook::Mode::Look) SetRaise(player, Raised(player, input));
    else if (s_mode == StickLook::Mode::VisorMenu) SetRaise(player, ReadF(player + 0x77Cu));
}

extern "C" void Prime3_LookYaw(CpuContext* ctx, uint32_t player, uint32_t stack) {
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    // Test aid PRIME_ROPE_TEST=<seconds until a yank counts>: a made-up lasso point, on for as long as the test runs, worked by
    // the game's own step 0x800DF758 with the stick and button as they are.
    static const char* ropeTest = std::getenv("PRIME_ROPE_TEST");
    if (ropeTest != nullptr) {
        static const ::GuestFunctions::Entry step = ::GuestFunctions::BaseTranslation(0x800DF758u);
        static uint32_t keep[12] = {};
        static int64_t first = 0, last = 0;
        static int yanks = 0;
        const int64_t t = StickLook::NowMs();
        if (first == 0) first = last = t;
        if (t - first > 3000) { // the button is first a throw
            const CpuContext before = *ctx;
            const uint32_t at = stack - 0x800u, rope = at, par = at + 0x40u, mgr = at + 0x80u, slot = at + 0xC0u;
            if (keep[1] == 0) keep[1] = 0xD0000000u; // on, got hold
            for (uint32_t i = 0; i < 12; ++i) Memory::Write32(rope + i * 4, keep[i]);
            for (uint32_t i = 0; i < 16; ++i) Memory::Write32(par + i * 4, 0);
            WriteF(par + 12, static_cast<float>(std::atof(ropeTest)));
            Memory::Write32(mgr + 40, slot - 8580u);
            Memory::Write32(slot, player);
            double tension = 0.0;
            Prime3_LassoPull(&tension);
            WriteF(rope + 12, static_cast<float>(tension));
            WriteF(rope + 24, 0.3f);
            WriteF(rope + 28, 0.7f);
            ctx->gpr[1] = stack - 0x1000u;
            ctx->gpr[3] = rope;
            ctx->gpr[4] = mgr;
            ctx->gpr[5] = par;
            ctx->fpr[1].d = static_cast<double>(t - last) / 1000.0;
            step(ctx);
            const uint32_t result = ctx->gpr[3];
            *ctx = before;
            Memory::Write32(rope + 36, result);
            for (uint32_t i = 0; i < 12; ++i) keep[i] = Memory::Read32(rope + i * 4);
            if (result != 0) std::printf("[ropetest] %lld result %u (yanks %d)\n", static_cast<long long>(t - first), result, yanks += result == 4);
        }
        last = t;
        static bool raw = true;
        if (raw) {
            raw = false;
            const uint32_t pad = Memory::Read32(Memory::Read32(ctx->gpr[13] - 9640u) + 2700u) + 65536u;
            std::printf("[ropetest] Nunchuk gravity %.2f %.2f %.2f\n", ReadF(pad - 6984u), ReadF(pad - 6980u), ReadF(pad - 6976u));
        }
    }
    static bool commands = std::getenv("PRIME_INPUT_TRACE") != nullptr; // once: what each command listens to
    if (commands) {
        commands = false;
        for (uint32_t a = 0x805932F8u; a < 0x80593700u && IsPointer(Memory::Read32(a)); a += 16) {
            std::printf("[check] %X ", a);
            for (uint32_t s = Memory::Read32(a); Memory::Read8(s) != 0; ++s) std::putchar(Memory::Read8(s));
            std::printf(" %X %X %X\n", Memory::Read32(a + 4), Memory::Read32(a + 8), Memory::Read32(a + 12));
        }
        static const ::GuestFunctions::Entry find = ::GuestFunctions::BaseTranslation(0x802E88C4u);
        for (uint32_t i = 0; i < 100; ++i) {
            const CpuContext before = *ctx;
            ctx->gpr[1] = stack;
            ctx->gpr[3] = Memory::Read32(ctx->gpr[13] - 10808u);
            ctx->gpr[4] = i;
            find(ctx);
            const uint32_t e = ctx->gpr[3];
            *ctx = before;
            if (!IsPointer(e)) continue;
            std::printf("[command] %u:", i);
            for (uint32_t k = 0; k < 48; ++k) std::printf(" %X", Memory::Read32(e + k * 4));
            {
                static const ::GuestFunctions::Entry ids = ::GuestFunctions::BaseTranslation(0x802E8D9Cu);
                const CpuContext again = *ctx;
                ctx->gpr[1] = stack;
                ctx->gpr[3] = stack + 0x90u;
                ctx->gpr[4] = Memory::Read32(ctx->gpr[13] - 10808u);
                ctx->gpr[5] = i;
                ids(ctx);
                *ctx = again;
                std::printf(" | ids %d %d %d", static_cast<int>(Memory::Read32(stack + 0x90u)), static_cast<int>(Memory::Read32(stack + 0x94u)), static_cast<int>(Memory::Read32(stack + 0x98u)));
            }
            std::printf("\n");
        }
    }
    if (s_mode != StickLook::Mode::Look && s_mode != StickLook::Mode::VisorMenu) return;
    if (StickLook::g.pointing.load(std::memory_order_relaxed)) return;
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
    return StickLook::g.enabled.load(std::memory_order_relaxed) && !StickLook::g.pointing.load(std::memory_order_relaxed) &&
                   StickLook::Current() == StickLook::Mode::Look ? 1u : state;
}
