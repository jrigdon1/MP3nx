#pragma once
// Looking with a stick in Metroid Prime 3 (projects/prime3/native/prime3_look_natives.cpp). The game itself only turns
// when the pointer leaves the middle of the picture. With `enabled`, the host keeps the pointer in the middle and gives
// the stick here; the natives turn the player. Without it nothing in the game changes.
#include <atomic>
#include <chrono>
#include <cstdint>

namespace StickLook {

enum class Mode : int {
    Pointer,   // menus, cutscenes, cockpits: the pointer is free
    Look,      // walking, looking around: the stick turns the view
    Locked,    // locked on: the view follows the target, the pointer aims around it
    Ball,      // Morph Ball: the game steers the camera
    VisorMenu, // visor select held: the pointer picks from the ring
    Falling,   // the fall with Meta Ridley: the left stick moves Samus, the right one the pointer, which aims
};

struct Shared {
    std::atomic<bool> enabled{false};
    std::atomic<bool> classic{false};  // Prime 1, Prime 2 and the Trilogy's menu: their own button list (FromPad)
    std::atomic<bool> pointing{false}; // a Joy-Con points as the Wii Remote: the game turns by itself, as on the Wii
    std::atomic<float> turn{0.0f};  // radians per second, to the right
    std::atomic<float> raise{0.0f}; // radians per second, up
    std::atomic<int> mode{0};
    std::atomic<int64_t> lasso{-10000}; // when the Grapple Lasso button was last pressed, ms
    std::atomic<float> pull{0.0f};      // the left stick pulled back on foot, 0 to 1: tightens the lasso's rope
    std::atomic<bool> hand{false};  // Samus works a panel: the pointer is her hand
    std::atomic<bool> lever{false}; // the game waits for a lever to be pushed, pulled or turned
    std::atomic<int64_t> seen{0};   // when the game last ran the player's controls, ms
    std::atomic<int64_t> falling{-1000}; // when a frame of the falling fight last ended, ms
};
inline Shared g;

inline int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The state for the host: free pointer unless the player's controls ran in the last moment.
inline Mode Current() {
    if (NowMs() - g.falling.load(std::memory_order_relaxed) <= 200) return Mode::Falling;
    if (NowMs() - g.seen.load(std::memory_order_relaxed) > 200) return Mode::Pointer;
    return static_cast<Mode>(g.mode.load(std::memory_order_relaxed));
}

} // namespace StickLook
