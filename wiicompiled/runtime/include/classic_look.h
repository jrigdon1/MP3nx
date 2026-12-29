#pragma once
// Looking with a stick in Prime 1 and 2 of the Trilogy (stick_look.h), shared by mp1_look_natives.cpp and
// mp2_look_natives.cpp: the two games run the same code with moved fields. Calls inserted by scripts/patch_shards.py:
//   Begin  start of the free-look function (r3 player, r4 state manager, f1 seconds): the up/down angle
//   Yaw    in the walking function, after the game has set its own turn speed from the pointer
//   Input  end of the input record's constructor, as Prime3_InputRecord
// Where the fields are was learned from zebes (GPL-3.0) and PrimeHack (GPL-2.0+) and checked in the disassembly.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include "memory.h"
#include "stick_look.h"

namespace ClassicLook {

struct Fields {
    uint32_t menuState, cameras, cameraId, objects;           // in the state manager
    uint32_t menuBase, ringState;                              // beam and visor ring: pointer to it, 1 = open
    uint32_t transform, ball, orbit, pitch, wantedPitch, pitchSpeed, frozen; // in the player
    uint32_t mass, turnWorld, turn;                            // moment of inertia, turn speed (z), the same times the first
    float limit;                                               // how far up and down the camera goes, radians: no further, or it lags on the way back
};

struct State {
    StickLook::Mode mode = StickLook::Mode::Pointer;
    float raise = 0.0f;
    bool holds = false;
    int frames = 0;
};
inline State s;

inline float ReadF(uint32_t a) { return std::bit_cast<float>(Memory::Read32(a)); }
inline void WriteF(uint32_t a, float v) { Memory::Write32(a, std::bit_cast<uint32_t>(v)); }
inline bool IsPointer(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0x94000000u); }

inline bool RingOpen(const Fields& f) {
    const uint32_t ring = Memory::Read32(f.menuBase);
    return IsPointer(ring) && Memory::Read32(ring + f.ringState) == 1;
}
inline bool CameraRaise(const Fields& f, uint32_t manager, float& out) {
    const uint32_t cameras = Memory::Read32(manager + f.cameras), objects = Memory::Read32(manager + f.objects);
    if (!IsPointer(cameras) || !IsPointer(objects)) return false;
    const uint32_t camera = Memory::Read32(objects + ((Memory::Read16(cameras + f.cameraId) & 0x3FFu) << 3) + 4);
    if (!IsPointer(camera)) return false;
    const float z = ReadF(camera + f.transform + 0x24u); // rows of 4: right, forward, up, place; forward.z
    if (!(std::fabs(z) <= 1.0f)) return false;
    out = std::asin(z);
    return true;
}
inline void SetRaise(const Fields& f, uint32_t player, float v) {
    WriteF(player + f.pitch, v);
    WriteF(player + f.wantedPitch, v);
    WriteF(player + f.pitchSpeed, 0.0f);
    s.raise = v;
    s.holds = true;
}

inline void Begin(const Fields& f, uint32_t player, uint32_t manager, float dt) {
    using StickLook::Mode;
    const int64_t now = StickLook::NowMs();
    if (now - StickLook::g.seen.load(std::memory_order_relaxed) > 200) s.holds = false;
    StickLook::g.seen.store(now, std::memory_order_relaxed);
    if (!StickLook::g.enabled.load(std::memory_order_relaxed)) return;
    const uint32_t orbit = Memory::Read32(player + f.orbit);
    if (Memory::Read32(manager + f.menuState) != 0) s.mode = Mode::Pointer;
    else if (RingOpen(f)) s.mode = Mode::VisorMenu;
    else if (Memory::Read32(player + f.ball) != 0) s.mode = Mode::Ball;
    else if (orbit != 0) s.mode = Mode::Locked;
    else s.mode = Mode::Look;
    static const bool force = std::getenv("PRIME_FORCE_LOCK") != nullptr; // test aid: as if locked on to something
    if (force && s.mode == Mode::Look) s.mode = Mode::Locked;
    StickLook::g.mode.store(static_cast<int>(s.mode), std::memory_order_relaxed);
    float camera = 0.0f;
    const bool known = CameraRaise(f, manager, camera);
    static const bool trace = std::getenv("PRIME_LOOK_TRACE") != nullptr;
    if (trace && ++s.frames % 15 == 0)
        std::printf("[look] mode %d menu %u orbit %u ball %u pitch %.3f wanted %.3f speed %.3f camera %.3f heading %.1f turn %.2f spin %.3f / %.3f mass %.1f frozen %.2f dt %.4f\n",
                    static_cast<int>(s.mode), Memory::Read32(manager + f.menuState), orbit, Memory::Read32(player + f.ball),
                    ReadF(player + f.pitch), ReadF(player + f.wantedPitch), ReadF(player + f.pitchSpeed), camera,
                    std::atan2(ReadF(player + f.transform + 4), ReadF(player + f.transform + 0x14)) * 57.2958f,
                    StickLook::g.turn.load(std::memory_order_relaxed), ReadF(player + f.turnWorld), ReadF(player + f.turn),
                    ReadF(player + f.mass), ReadF(player + f.frozen), dt);
    if (StickLook::g.pointing.load(std::memory_order_relaxed) || s.mode == Mode::Ball || s.mode == Mode::Pointer) {
        s.holds = false;
        return;
    }
    if (s.mode == Mode::Locked) {
        if (known) SetRaise(f, player, std::clamp(camera, -f.limit, f.limit));
        return;
    }
    // Somebody else set the angle since (a script): go on from there.
    if (!s.holds || std::fabs(ReadF(player + f.pitch) - s.raise) > 0.001f) s.raise = ReadF(player + f.pitch);
    // Half of what the stick asks for, as in Prime 3 (its camera follows no faster).
    const float rate = s.mode == Mode::Look ? StickLook::g.raise.load(std::memory_order_relaxed) * 0.5f : 0.0f;
    SetRaise(f, player, std::clamp(s.raise + rate * std::clamp(dt, 0.0f, 0.1f), -f.limit, f.limit));
}

inline void Yaw(const Fields& f, uint32_t player) {
    if (!StickLook::g.enabled.load(std::memory_order_relaxed) || StickLook::g.pointing.load(std::memory_order_relaxed)) return;
    if (s.mode != StickLook::Mode::Look && s.mode != StickLook::Mode::VisorMenu) return;
    const float turn = s.mode == StickLook::Mode::Look ? -StickLook::g.turn.load(std::memory_order_relaxed) : 0.0f;
    WriteF(player + f.turnWorld, turn);
    WriteF(player + f.turn, turn * ReadF(player + f.mass));
}

// See Prime3_InputRecord in prime3_look_natives.cpp: at 30 pictures a second one press counted in several game steps.
inline void Input(uint32_t record) {
    static uint32_t last[4] = {};
    uint32_t& seen = last[Memory::Read32(record + 4) & 3];
    const uint32_t count = Memory::Read32(record + 0x18u);
    if (count == 0) return;
    if (count != seen) {
        seen = count;
        return;
    }
    for (const auto& [at, signals] : {std::pair{244u, 64u}, {440u, 16u}, {492u, 12u}})
        for (uint32_t i = 0; i < signals; ++i) {
            const uint32_t b = record + at + i * 3;
            if (Memory::Read8(b + 1) != 0) Memory::Write8(b + 1, 0);
            if (Memory::Read8(b + 2) != 0) Memory::Write8(b + 2, 0);
        }
}

} // namespace ClassicLook
