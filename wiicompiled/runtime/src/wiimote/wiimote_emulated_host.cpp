// Host input for the emulated Wii Remote: aurora's port 1 gamepad, the keyboard and the mouse.
//
// Default controls (Wii Remote + Nunchuk):
//   gamepad   left stick  Nunchuk stick        keyboard  W A S D       Nunchuk stick
//             right stick move the pointer               mouse         pointer (absolute, in the window)
//             RS click    centre the pointer             left button   A
//             RT          A                              right button  Z
//             LT          Z                              Space         B
//             South (A)   B                              Left Shift    C
//             East (B)    C                              Q             -
//             North (Y)   -                              Return        +
//             Start       +                              1 / 2         1 / 2
//             RB / Back   1 / 2                          H             HOME
//             Guide       HOME                           arrows        D-pad
//             D-pad       D-pad                          R             shake the Wii Remote
//             LB          shake the Wii Remote           E             shake the Nunchuk
//             West (X)    shake the Nunchuk              Tab           centre the pointer
//                                                        F / V         push the remote towards the screen / pull it back
//                                                        X / C         twist the remote left / right (held)
// The mouse takes the pointer while it moves or a button is held; the right stick takes it back.

#include "wiimote_emulated.h"

#include "game_build.h"
#include "input_bindings.h"
#include "lever_motion.h"
#include "port_menu.h"
#include "runtime_config.h"
#include "stick_look.h"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_video.h>
#if defined(__SWITCH__)
#include <switch.h>
extern "C" int kartpad_opt(const char* key, int fallback);
#endif

#include <dolphin/pad.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include "memory.h"
#include <cstdio>
#include <string>
#include <cstdlib>
#include <filesystem>
#include <utility>
#include <vector>

namespace Wiimote::Emulated {
namespace HostDetail {

using Clock = std::chrono::steady_clock;

constexpr float kStickDeadzone = 0.15f;
constexpr float kPointerSpeed = 1.6f;   // pointer widths per second at full right-stick deflection
constexpr auto kMouseHold = std::chrono::seconds(3);

struct State {
    Clock::time_point last{};
    float cursorX = 0.0f, cursorY = 0.0f;
    float mouseX = -1.0f, mouseY = -1.0f;
    float depth = 0.0f;             // push/pull, -1..+1, follows the held key like a spring
    float depthVel = 0.0f;          // per second
    float roll = 0.0f;              // twist, radians, eases towards the held key's quarter turn
    Clock::time_point mouseActiveUntil{};
    bool rumble = false;
    Clock::time_point rumbleRefresh{};
};

State& Get() {
    static State state;
    return state;
}

SDL_Gamepad* Port1Gamepad() {
    const s32 index = PADGetIndexForPort(0);
    return index < 0 ? nullptr : PADGetSDLGamepadForIndex(static_cast<u32>(index));
}

float Axis(SDL_Gamepad* pad, SDL_GamepadAxis axis) {
    if (pad == nullptr) return 0.0f;
    const float v = SDL_GetGamepadAxis(pad, axis) / 32767.0f;
    if (std::fabs(v) < kStickDeadzone) return 0.0f;
    return std::clamp((v - std::copysign(kStickDeadzone, v)) / (1.0f - kStickDeadzone), -1.0f, 1.0f);
}

bool Pressed(SDL_Gamepad* pad, SDL_GamepadButton button) {
    return pad != nullptr && SDL_GetGamepadButton(pad, button);
}

// Test aid: PRIME_INPUT_SCRIPT=file, one line per span: from to buttons(hex) c z pointerX pointerY stickX stickY.
// Seconds count from the first call; between the spans nothing is pressed and the pointer rests in the middle.
bool InputScript(Clock::time_point now, Controls& c) {
    struct Span { double from, to; unsigned buttons; int c, z; float px, py, sx, sy; };
    const auto load = [](const char* name) {
        std::vector<Span> v;
        if (FILE* f = name != nullptr ? std::fopen(name, "r") : nullptr) {
            Span l{};
            while (std::fscanf(f, "%lf %lf %x %d %d %f %f %f %f", &l.from, &l.to, &l.buttons, &l.c, &l.z, &l.px, &l.py, &l.sx, &l.sy) == 9) v.push_back(l);
            std::fclose(f);
        }
        return v;
    };
    static std::vector<Span> spans = load(std::getenv("PRIME_INPUT_SCRIPT"));
    static Clock::time_point start = now;
    // PRIME_INPUT_LIVE=file: the same lines, read again whenever the file changes, seconds from then on; steers a running game.
    static const char* live = std::getenv("PRIME_INPUT_LIVE");
    if (live != nullptr) {
        static Clock::time_point look{};
        static std::filesystem::file_time_type seen{};
        std::error_code error;
        if (now - look > std::chrono::milliseconds(100)) {
            look = now;
            const auto changed = std::filesystem::last_write_time(live, error);
            if (!error && changed != seen) { seen = changed; spans = load(live); start = now; }
        }
    } else if (spans.empty()) return false;
    const double t = std::chrono::duration<double>(now - start).count();
    static const Span* last = nullptr;
    for (const Span& l : spans) {
        if (t < l.from || t >= l.to) continue;
        if (last != &l) {
            last = &l;
            std::printf("[input] %.3f span %.1f-%.1f starts\n", std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(), l.from, l.to);
            std::fflush(stdout);
        }
        // PRIME_INPUT_DUMP=folder: the game's memory one second into every span, as <from>.mem1 and <from>.mem2.
        static const char* dumpTo = std::getenv("PRIME_INPUT_DUMP");
        static const Span* dumped = nullptr;
        if (dumpTo != nullptr && dumped != &l && t > l.from + 1.0) {
            dumped = &l;
            const struct { uint32_t base, size; const char* ext; } parts[] = {{0x80000000u, 0x01800000u, "mem1"}, {0x90000000u, 0x04000000u, "mem2"}};
            for (const auto& part : parts) {
                char name[260];
                std::snprintf(name, sizeof name, "%s/%.0f.%s", dumpTo, l.from, part.ext);
                try {
                    const void* data = ::Memory::GetPointer(part.base, part.size);
                    if (FILE* f = std::fopen(name, "wb")) { std::fwrite(data, 1, part.size, f); std::fclose(f); }
                } catch (const ::Memory::AccessViolation&) { std::printf("[input] no dump of %08X\n", part.base); }
            }
        }
        c.buttons = static_cast<uint16_t>(l.buttons);
        c.c = l.c != 0; c.z = l.z != 0;
        c.pointerX = l.px; c.pointerY = l.py; c.stickX = l.sx; c.stickY = l.sy;
        break;
    }
    return true;
}

// Test aid: PRIME_AUTOPILOT="x,y;x,y;..." plays without a person. The pointer visits the positions in turn (two
// seconds each) and presses A on each, which walks through the menus; the stick is held so that, once a level runs,
// the same input walks, looks around and shoots. PRIME_AUTOPILOT_DELAY: seconds before the first press.
bool Autopilot(Clock::time_point now, Controls& c) {
    static const std::vector<std::pair<float, float>> spots = [] {
        std::vector<std::pair<float, float>> v;
        const char* p = std::getenv("PRIME_AUTOPILOT");
        float x = 0.0f, y = 0.0f;
        int used = 0;
        while (p != nullptr && std::sscanf(p, "%f,%f%n", &x, &y, &used) == 2) {
            v.emplace_back(x, y);
            p += used;
            if (*p == ';') ++p;
        }
        return v;
    }();
    if (spots.empty()) return false;
    static const Clock::time_point start = now;
    static const double delay = [] { const char* d = std::getenv("PRIME_AUTOPILOT_DELAY"); return d ? std::atof(d) : 0.0; }();
    const double t = std::chrono::duration<double>(now - start).count() - delay;
    if (t < 0.0) return true;
    const double phase = std::fmod(t, 2.0);
    // A spot with x above 5 ends the presses: whatever is on the screen then stays there.
    static const size_t end = static_cast<size_t>(std::find_if(spots.begin(), spots.end(), [](const auto& s) { return s.first > 5.0f; }) - spots.begin());
    const size_t step = static_cast<size_t>(t / 2.0);
    if (end < spots.size() && step >= end) return true;
    const auto& spot = spots[step % spots.size()];
    c.pointerX = spot.first;
    c.pointerY = spot.second;
    if (phase > 1.0 && phase < 1.2) c.buttons |= Button::A;
    static const double exitAt = [] { const char* d = std::getenv("PRIME_AUTOPILOT_B"); return d ? std::atof(d) : -9.0; }();
    if (t > exitAt && t < exitAt + 12.0) c.buttons = phase < 0.4 ? Button::B : 0; // leaves a panel
    const StickLook::Mode mode = StickLook::g.enabled ? StickLook::Current() : StickLook::Mode::Pointer;
    if (mode != StickLook::Mode::Pointer) c.pointerX = c.pointerY = 0.0f;
    StickLook::g.turn = mode == StickLook::Mode::Look ? static_cast<float>(1.2 * std::sin(t * 0.8)) : 0.0f;
    StickLook::g.raise = mode == StickLook::Mode::Look ? static_cast<float>(0.8 * std::sin(t * 1.3)) : 0.0f;
    c.stickY = 1.0f;
    c.stickX = static_cast<float>(0.5 * std::sin(t * 0.4));
    return true;
}

// The remote's own movement. target: +1 pushed towards the screen, -1 pulled back; twist: +1 a quarter turn right.
void Motion(State& s, float dt, float target, float twist, Controls& c) {
    // Push / pull: the remote's depth follows the key's target as a critically damped spring, so a press reads
    // as a real thrust: acceleration towards the screen, then braking. Full depth is kDepthMetres of travel.
    constexpr float kOmega = 12.0f;        // rad/s: settles in about 0.4 s, peaks near 4 g before the clamp
    constexpr float kDepthMetres = 0.3f;
    float accel = 0.0f;  // depth units per second squared
    if (dt > 0.0f) {
        accel = kOmega * kOmega * (target - s.depth) - 2.0f * kOmega * s.depthVel;
        s.depthVel += accel * dt;
        s.depth = std::clamp(s.depth + s.depthVel * dt, -1.0f, 1.0f);
    }
    c.pointerZ = s.depth;
    c.forwardAccelG = std::clamp(accel * kDepthMetres / 9.81f, -3.0f, 3.0f);

    // Twist: a quarter turn while the key is held, level again when it is let go; about 0.3 s each way.
    constexpr float kQuarterTurn = 1.5707963f;
    constexpr float kTwistRate = 10.0f;    // per second
    const float rollTarget = twist * kQuarterTurn;
    s.roll += (rollTarget - s.roll) * (1.0f - std::exp(-kTwistRate * dt));
    if (std::fabs(rollTarget - s.roll) < 0.002f) s.roll = rollTarget;
    c.roll = s.roll;
}

// A Switch-style controller, laid out like Metroid Prime 4's "Dual Stick":
//   left stick   move                          + (held)      Hypermode
//   right stick  look; cursor in menus         -             menu and map (1)
//   L            Grapple Lasso on foot: throw, again to yank; back in menus, boost in the ball
//   ZL (held)    lock on                       left stick pressed   2
//   ZR, A        fire, use, bomb; OK           right stick pressed  Grapple Lasso
//   R            missile                       D-pad up / down      push / pull a lever  } or motion, see
//   B            jump, boost; back             D-pad left / right   twist a lever        } lever_motion.h
//   Y            Morph Ball                    both sticks pressed  HOME of the Wii
//   X (held)     visor ring; jump in the ball
// In handheld mode, the layout many PrimeHack players use with an Xbox controller (by the names on the buttons):
//   ZR, A        fire                          D-pad up / down      1 / 2 (map / help)
//   B            jump                          D-pad left / right   - / + (visor ring / Hypermode)
//   R            missile                       -             1 (map)
//   Y            Morph Ball                    +             HOME of the Wii
//   X            jump in the ball (a shake of the remote)        ZL   scan, lock on
//   left stick pressed           Grapple Lasso: cast, again to pull (a shake of the Nunchuk)
//   right stick held and moved   up / down push / pull, left / right twist the remote
//   both sticks held             shake both, to get free
// Prime 1 and 2 of the Trilogy (StickLook::g.classic), the player's own list, the same in handheld mode and docked:
//   A, ZR  fire, OK (A)      ZL  lock on, scan (Z)       D-pad left (held)   visors (-)     L   1
//   B      jump, back (B)    Y   Morph Ball (C)          D-pad right (held)  beams (+)      +   2
//   R      missile, charge combo (D-pad down)            X   shake: ball jump               both sticks pressed  HOME
// Separate Joy-Cons with motion: the right one points, ZR is B instead of A, X brings the pointer back to the middle.
// with the sticks otherwise as above; while Samus has her hand on a lever the D-pad works it too. perf.cfg `buttons`: 1 this
// layout everywhere, 2 the first one everywhere.
enum PadBit : uint32_t {
    kA = 1, kB = 2, kX = 4, kY = 8, kL = 16, kR = 32, kZL = 64, kZR = 128, kPlus = 256, kMinus = 512,
    kLeftPress = 1024, kRightPress = 2048, kUp = 4096, kDown = 8192, kLeft = 16384, kRight = 32768,
};
struct PadInput {
    uint32_t down = 0;
    float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f; // up is positive
    LeverMotion::Reading motion;
    bool handheld = false;
    bool joyCons = false; // separate Joy-Cons, not a Pro Controller
};

struct PadSettings {
    float speed = 1.0f;   // of turning
    float upDown = 1.0f;  // -1: stick up looks down
    float motion = 1.0f;  // sensitivity of push, pull and twist by motion; 0: off
    int flip = 0;         // 1 swaps push and pull by motion, 2 left and right, 3 both
    bool trace = false;
    int buttons = 0;      // 0 the layout follows handheld or docked, 1 the handheld one, 2 the docked one
};

Controls FromPad(const PadInput& raw, const PadSettings& given, State& s, float dt) {
    using StickLook::Mode;
    PadSettings settings = given;
    settings.upDown = PortMenu::Get().invert != 0 ? -1.0f : 1.0f; // chosen on the options screen
    PadInput in = raw;
    const bool handheldLayout = settings.buttons == 1 || (settings.buttons == 0 && in.handheld);
    // The options screen (- and + together) takes the controller while it is open.
    bool menuOwns = false;
    // Separate Joy-Cons with their motion on: the user's own list (build 54), close to the Wii's buttons:
    //   A fire, bomb        Y, L Morph Ball            D-pad left (held)   visor ring     flick the right one: ball jump
    //   B, ZR jump, boost   R, D-pad down  missile     D-pad right (held)  Hypermode      flick / pull the left one: Grapple Lasso
    //   ZL lock on, scan    -, +, the sticks pressed: as with a controller      X the pointer back to the middle
    // Turning the right one points like the Wii Remote (build 57): the reticle goes where it points and the game itself turns the
    // view when it nears an edge. There is no sensor bar, so the middle is where the player says it is.
    const bool joyLayout = !handheldLayout && settings.buttons == 0 && in.joyCons && PortMenu::Get().motion != 0;
    if ((raw.down & 0x10000000u) != 0) { s.cursorX = raw.lx; s.cursorY = raw.ly; in.lx = in.ly = 0.0f; } // test (pad_live): the pointer goes there
    in.down = PortMenu::Update(raw.down & 0xFFFFFFFu, in.lx, in.ly, handheldLayout ? 0 : joyLayout ? 1 : 2,
                               {kMinus, kPlus, kA, kB, kUp, kDown, kLeft, kRight}, dt, menuOwns);
    if (menuOwns) {
        in = {};
        in.handheld = raw.handheld;
        in.joyCons = raw.joyCons;
    } else if (in.motion.kind == LeverMotion::Kind::Remote && PortMenu::Get().motion == 0) {
        in.motion = {}; // separate Joy-Cons, buttons only
    }
    // Handheld layout: the right stick held in moves the remote and not the view, until it is back in the middle.
    float stickPush = 0.0f, stickTwist = 0.0f;
    static bool stickMoves = false;
    const bool rightIn = handheldLayout && !StickLook::g.classic && (in.down & kRightPress) != 0, bothIn = rightIn && (in.down & kLeftPress) != 0;
    stickMoves = rightIn || (stickMoves && std::hypot(in.rx, in.ry) > 0.2f);
    if (stickMoves) {
        if (rightIn && !bothIn) {
            // One direction at a time, so that a push does not twist.
            if (std::fabs(raw.ry) > std::fabs(raw.rx)) stickPush = std::fabs(raw.ry) > 0.5f ? std::copysign(1.0f, raw.ry) : 0.0f;
            else if (std::fabs(raw.rx) > 0.3f) stickTwist = std::copysign(std::min((std::fabs(raw.rx) - 0.3f) / 0.6f, 1.0f), raw.rx);
        }
        in.rx = in.ry = 0.0f;
    }
    static float aimX = 0.0f, aimY = 0.0f;
    const auto held = [&in](uint32_t mask) { return (in.down & mask) != 0; };
    const Mode mode = StickLook::Current();
    // Turning the right Joy-Con aims, on top of the stick: the view on foot, the pointer in menus and while locked on. Not while
    // a lever is held, where its movement is the lever's.
    static LeverMotion::Aim aimer;
    LeverMotion::Aim::Output point = aimer.Update(joyLayout ? in.motion : LeverMotion::Reading{}, dt);
    {
        const float speed = StickLook::g.lever ? 0.0f : PortMenu::Get().aim / 100.0f;
        point.right *= speed;
        point.up *= speed;
        static float sign = 0.0f;
        if (joyLayout && aimer.Sign() != sign) std::printf("[motion] aiming with the right Joy-Con, sign %+.0f\n", sign = aimer.Sign());
    }
    constexpr float kPointPerRadian = 3.4f; // the pointer crosses half the picture in ~17 degrees

    Controls c;
    c.stickX = in.lx;
    c.stickY = in.ly;
    // Small movements turn slowly, full ones fast.
    const auto curve = [](float v) { return v * (0.35f + 0.65f * std::fabs(v)); };
    const bool pointing = joyLayout && in.motion.kind == LeverMotion::Kind::Remote && PortMenu::Get().aim > 0;
    if (pointing != StickLook::g.pointing.load()) std::printf("[motion] pointing as on the Wii: %d\n", pointing);
    StickLook::g.pointing = pointing;
    StickLook::g.turn = mode == Mode::Look ? curve(in.rx) * 2.8f * settings.speed + point.right * 1.3f : 0.0f;
    StickLook::g.raise = mode == Mode::Look ? curve(in.ry) * 1.9f * settings.speed * settings.upDown + point.up * 2.6f : 0.0f; // (the game side halves it)

    if (pointing) {
        // One pointer for everything. The right stick pushes it aside for as long as it is held, which turns at the edges; in
        // menus and the falling fight it moves it.
        static float pushX = 0.0f, pushY = 0.0f;
        const bool free = mode == Mode::Pointer || mode == Mode::Falling;
        const float x = mode == Mode::Pointer ? std::clamp(in.rx + in.lx, -1.0f, 1.0f) : mode == Mode::Falling ? in.rx : 0.0f;
        const float y = mode == Mode::Pointer ? std::clamp(in.ry + in.ly, -1.0f, 1.0f) : mode == Mode::Falling ? in.ry * settings.upDown : 0.0f;
        s.cursorX = std::clamp(s.cursorX + (x * kPointerSpeed + point.right * kPointPerRadian) * dt, -1.0f, 1.0f);
        s.cursorY = std::clamp(s.cursorY - (y * kPointerSpeed * 1.4f + point.up * kPointPerRadian * 1.6f) * dt, -1.0f, 1.0f);
        if (held(kX)) s.cursorX = s.cursorY = 0.0f;
        const float ease = 1.0f - std::exp(-14.0f * dt);
        pushX += ((free ? 0.0f : in.rx * settings.speed) - pushX) * ease;
        pushY += ((free ? 0.0f : -in.ry * settings.speed * settings.upDown) - pushY) * ease;
        c.pointerX = std::clamp(s.cursorX + pushX, -0.95f, 0.95f);
        c.pointerY = std::clamp(s.cursorY + pushY, -0.95f, 0.95f);
        aimX = aimY = 0.0f;
    } else if (mode == Mode::Pointer) {
        // A cursor that stays where it was left. Both sticks move it.
        const float x = std::clamp(in.rx + in.lx, -1.0f, 1.0f), y = std::clamp(in.ry + in.ly, -1.0f, 1.0f);
        s.cursorX = std::clamp(s.cursorX + x * kPointerSpeed * dt + point.right * kPointPerRadian * dt, -1.0f, 1.0f);
        s.cursorY = std::clamp(s.cursorY - y * kPointerSpeed * 1.4f * dt - point.up * kPointPerRadian * 1.6f * dt, -1.0f, 1.0f);
        c.pointerX = s.cursorX;
        c.pointerY = s.cursorY;
        aimX = aimY = 0.0f;
    } else if (mode == Mode::Falling) {
        // Only the right stick aims (the left one dodges), up and down as the player set it for looking.
        s.cursorX = std::clamp(s.cursorX + in.rx * kPointerSpeed * settings.speed * dt + point.right * kPointPerRadian * dt, -1.0f, 1.0f);
        s.cursorY = std::clamp(s.cursorY - in.ry * settings.upDown * kPointerSpeed * 1.4f * settings.speed * dt - point.up * kPointPerRadian * 1.6f * dt, -1.0f, 1.0f);
        c.pointerX = s.cursorX;
        c.pointerY = s.cursorY;
        aimX = aimY = 0.0f;
    } else {
        // In the middle; the stick leans it towards a visor of the ring, or off the target while locked on.
        const float reach = mode == Mode::VisorMenu ? 0.6f : mode == Mode::Locked ? 0.45f : 0.0f;
        const float ease = 1.0f - std::exp(-18.0f * dt);
        // Locked is also what swinging and riding a zip line look like (player+0x370 = 3): up and down as set for looking.
        const float upDown = mode == Mode::Locked ? settings.upDown : 1.0f;
        aimX += (in.rx * reach - aimX) * ease;
        aimY += (-in.ry * upDown * reach - aimY) * ease;
        // By turning the Joy-Con the pointer stays where it is put, and comes back to the middle by itself in a few seconds.
        static float pointX = 0.0f, pointY = 0.0f;
        if (reach == 0.0f) {
            aimX = aimY = pointX = pointY = 0.0f;
        } else {
            const float back = std::exp(-0.35f * dt);
            pointX = std::clamp((pointX + point.right * kPointPerRadian * dt) * back, -0.7f, 0.7f);
            pointY = std::clamp((pointY - point.up * kPointPerRadian * 1.6f * dt) * back, -0.7f, 0.7f);
        }
        c.pointerX = std::clamp(aimX + pointX, -0.8f, 0.8f);
        c.pointerY = std::clamp(aimY + pointY, -0.8f, 0.8f);
        s.cursorX = s.cursorY = 0.0f;
    }

    const bool classic = StickLook::g.classic;
    const bool home = (classic || !handheldLayout) && held(kLeftPress) && held(kRightPress);
    const bool ball = mode == Mode::Ball;
    uint16_t b = 0;
    uint32_t leverPad = 0; // D-pad directions that move a lever
    const auto set = [&b](bool on, uint16_t bit) {
        if (on) b |= bit;
    };
    if (classic) {
        set(held(joyLayout ? kA : kA | kZR), Button::A);
        set(held(joyLayout ? kB | kZR : kB), Button::B);
        set(held(kR | kDown), Button::Down);
        set(held(kUp), Button::Up);
        set(held(kLeft), Button::Minus);
        set(held(kRight), Button::Plus);
        set(held(kL), Button::One);
        set(held(kPlus), Button::Two);
        set(home, Button::Home);
        c.buttons = b;
        c.z = held(kZL);
        c.c = held(kY);
        c.shakeRemote = held(kX) && (ball || !pointing);
        Motion(s, dt, 0.0f, 0.0f, c);
        if (pointing && settings.motion > 0.0f) { // both move as the Wii's own, unchanged
            static LeverMotion::Hand hands;
            const LeverMotion::Hand::Output remote = hands.Update(in.motion, false, dt, settings.motion);
            c.realAccel = true;
            std::copy(std::begin(remote.accel), std::end(remote.accel), c.remoteAccel);
            if (in.motion.nunchuk) {
                c.nunchukAccel[0] = in.motion.nx;
                c.nunchukAccel[1] = -in.motion.ny;
                c.nunchukAccel[2] = -in.motion.nz;
            }
            if (c.shakeRemote) c.realAccel = false; // X shakes instead
        }
        if (settings.trace) {
            static uint32_t lastPad = ~0u;
            static Mode lastWas = Mode::Pointer;
            if (in.down != lastPad || mode != lastWas)
                std::printf("[pad] buttons %x mode %d sticks %.2f %.2f / %.2f %.2f pointer %.2f %.2f: wii %04x z %d c %d shake %d turn %+.2f\n", in.down,
                            static_cast<int>(mode), in.lx, in.ly, raw.rx, raw.ry, c.pointerX, c.pointerY, c.buttons, c.z, c.c, c.shakeRemote, StickLook::g.turn.load());
            lastPad = in.down;
            lastWas = mode;
        }
        return c;
    }
    set(held(joyLayout ? kA : kA | kZR), Button::A);
    // L: Grapple Lasso, throw and again to yank, while Samus walks or is locked on; else as B. What it means is settled
    // when it is pressed.
    static uint32_t lastDown = 0;
    static bool lassoL = false;
    const uint32_t pressedNow = in.down & ~lastDown;
    lastDown = in.down;
    const bool onFoot = mode == Mode::Look || mode == Mode::Locked;
    if ((pressedNow & kL) != 0) lassoL = onFoot && !joyLayout;
    const uint32_t lassoStick = handheldLayout ? kLeftPress : kRightPress; // the stick keeps doing it as well
    if (onFoot && (pressedNow & (joyLayout ? lassoStick : kL | lassoStick)) != 0 && !(held(kLeftPress) && held(kRightPress)))
        StickLook::g.lasso = StickLook::NowMs();
    StickLook::g.pull = onFoot ? std::clamp((-in.ly - 0.3f) / 0.4f, 0.0f, 1.0f) : 0.0f;
    set(held(joyLayout ? kB | kZR : kB) || (held(kL) && !lassoL && !joyLayout), Button::B);
    set(held(kR), Button::Down);
    set(held(kMinus), Button::One);
    set(held(kLeftPress) && !home && !handheldLayout, Button::Two);
    const bool atLever = mode != Mode::Falling && (StickLook::g.hand || StickLook::g.lever);
    // A direction already held when the hand goes to or leaves a lever does not change its meaning.
    static uint32_t leverKeys = 0, plainKeys = 0;
    const uint32_t dpad = in.down & (kUp | kDown | kLeft | kRight);
    leverKeys = (leverKeys & dpad) | (atLever ? dpad & ~plainKeys : 0);
    plainKeys = dpad & ~leverKeys;
    set((plainKeys & kUp) != 0, Button::One); // the map and missions, as the pictures on screen say; - does it too
    if (handheldLayout || joyLayout) {
        set((plainKeys & kDown) != 0, handheldLayout ? Button::Two : Button::Down);
        set((plainKeys & kLeft) != 0, Button::Minus);
        set((plainKeys & kRight) != 0, Button::Plus);
        if (joyLayout) {
            if (!pointing) set(held(kX) && !ball, Button::Minus);
            set(held(kPlus), Button::Plus);
            set(home, Button::Home);
        } else {
            set(held(kPlus), Button::Home);
        }
        leverPad = leverKeys;
    } else {
        set(held(kX) && !ball, Button::Minus);
        set(held(kPlus), Button::Plus);
        set(home, Button::Home);
        leverPad = in.down & ~(plainKeys & kUp);
    }
    c.buttons = b;
    c.z = held(kZL);
    c.c = held(joyLayout ? kY | kL : kY);
    c.shakeRemote = held(kX) && (ball || handheldLayout);
    // On foot the stick works the lasso itself (above); elsewhere it shakes the Nunchuk.
    c.shakeNunchuk = !onFoot && (handheldLayout ? held(kLeftPress) : held(kRightPress) && !home);
    if (bothIn) c.shakeRemote = c.shakeNunchuk = true;
    // Levers: the D-pad, or the controller's own movement while Samus has her hand out.
    static LeverMotion::Reader reader;
    const bool hand = atLever && settings.motion > 0.0f;
    LeverMotion::Output lever = reader.Update(in.motion, hand, dt, settings.motion);
    if ((settings.flip & 1) != 0) lever.push = -lever.push;
    if ((settings.flip & 2) != 0) lever.twist = -lever.twist;
    const auto leverKey = [leverPad](uint32_t mask) { return (leverPad & mask) != 0; };
    const float push = leverKey(kUp) ? 1.0f : leverKey(kDown) ? -1.0f : stickPush != 0.0f ? stickPush : lever.push;
    const float twist = leverKey(kLeft) ? -1.0f : leverKey(kRight) ? 1.0f : stickTwist != 0.0f ? stickTwist : lever.twist;
    Motion(s, dt, push, twist, c);
    // Joy-Cons: the right one moves as the Wii Remote, the left one as the Nunchuk, all the time and unchanged. The
    // D-pad takes the remote over while it is used.
    static LeverMotion::Hand joyCon;
    if (in.motion.kind == LeverMotion::Kind::Remote && settings.motion > 0.0f) {
        const LeverMotion::Hand::Output remote = joyCon.Update(in.motion, hand, dt, settings.motion);
        if (push == 0.0f && twist == 0.0f && std::fabs(s.depth) < 0.03f && std::fabs(s.roll) < 0.03f) {
            c.realAccel = true;
            std::copy(std::begin(remote.accel), std::end(remote.accel), c.remoteAccel);
            if (in.motion.nunchuk) {
                c.nunchukAccel[0] = in.motion.nx;
                c.nunchukAccel[1] = -in.motion.ny;
                c.nunchukAccel[2] = -in.motion.nz;
            }
            c.roll = remote.roll;
            c.pointerZ = remote.depth;
            c.forwardAccelG = 0.0f;
        }
    }
    // Twisted, the dots of the sensor bar leave the remote's view sooner.
    if (std::fabs(c.roll) > 0.2f) {
        c.pointerX = std::clamp(c.pointerX, -0.6f, 0.6f);
        c.pointerY = std::clamp(c.pointerY, -0.6f, 0.6f);
    }
    {
        static bool lastHand = false;
        static float lastPush = 0.0f, lastTwist = 0.0f;
        static int lines = 0; // for the log, not without end
        const float turned = std::round((c.realAccel ? c.roll / 1.5707963f : twist) * 2.0f) / 2.0f;
        const float pushed = c.realAccel ? std::round(c.pointerZ * 2.0f) / 2.0f : push;
        if ((hand != lastHand || pushed != lastPush || turned != lastTwist) && (hand || lastHand) && lines < 400) {
            ++lines;
            std::printf("[motion] hand %d push %+.1f twist %+.1f sensor %d: %+.2f %+.2f %+.2f\n", hand, pushed, turned,
                        static_cast<int>(in.motion.kind), in.motion.x, in.motion.y, in.motion.z);
        }
        lastHand = hand;
        lastPush = pushed;
        lastTwist = turned;
    }

    static const bool pointTrace = std::getenv("PRIME_POINT_TRACE") != nullptr; // test aid
    static float traceTime = 0.0f;
    if (pointTrace && (traceTime += dt) > 0.2f) {
        traceTime = 0.0f;
        std::printf("[point] mode %d pointer %+.2f %+.2f\n", static_cast<int>(mode), c.pointerX, c.pointerY);
    }
    if (settings.trace) {
        static uint32_t last = 0;
        static Mode lastMode = Mode::Pointer;
        static int lastDone = 0;
        const int done = (c.shakeRemote ? 1 : 0) | (c.shakeNunchuk ? 2 : 0) | static_cast<int>(push + 1.0f) << 2 |
                         static_cast<int>(std::round(twist) + 1.0f) << 4 | c.buttons << 8;
        if (in.down != last || mode != lastMode || done != lastDone)
            std::printf("[pad] buttons %x mode %d sticks %.2f %.2f / %.2f %.2f pointer %.2f %.2f: wii %04x shake %d %d push %+.0f twist %+.1f turn %+.2f\n",
                        in.down, static_cast<int>(mode), in.lx, in.ly, raw.rx, raw.ry, c.pointerX, c.pointerY, c.buttons,
                        c.shakeRemote, c.shakeNunchuk, push, twist, StickLook::g.turn.load());
        last = in.down;
        lastDone = done;
        lastMode = mode;
    }
    return c;
}

// Test aid: PRIME_PAD_SCRIPT names a file that plays the controller above. Lines "from to buttons lx ly rx ry", in
// seconds after the player first has control (the autopilot gets there); buttons are PadBit values in hex.
bool PadScript(PadInput& in) {
    struct Line { double from, to; PadInput pad; };
    const auto load = [](const char* name) {
        std::vector<Line> v;
        if (FILE* f = name != nullptr ? std::fopen(name, "r") : nullptr) {
            Line l{};
            unsigned down = 0;
            while (std::fscanf(f, "%lf %lf %x %f %f %f %f", &l.from, &l.to, &down, &l.pad.lx, &l.pad.ly, &l.pad.rx, &l.pad.ry) == 7) {
                l.pad.down = down;
                v.push_back(l);
            }
            std::fclose(f);
        }
        return v;
    };
    // PRIME_PAD_LIVE=file: the same lines, read again whenever the file changes, seconds from then on; steers a running game.
    static const char* live = std::getenv("PRIME_PAD_LIVE");
    if (live != nullptr) {
        static std::vector<Line> now;
        static int64_t since = 0, look = 0;
        static std::filesystem::file_time_type seen{};
        const int64_t ms = StickLook::NowMs();
        if (ms - look > 50) {
            look = ms;
#if defined(__SWITCH__) // the emulator gives no new time for a changed file: compare what is in it
            static std::string before;
            char text[1024];
            size_t n = 0;
            if (FILE* f = std::fopen(live, "r")) { n = std::fread(text, 1, sizeof text, f); std::fclose(f); }
            if (n != 0 && before != std::string(text, n)) { before.assign(text, n); now = load(live); since = ms; std::printf("[pad] live: %d lines\n", int(now.size())); }
#else
            std::error_code error;
            const auto changed = std::filesystem::last_write_time(live, error);
            if (!error && changed != seen) { seen = changed; now = load(live); since = ms; }
#endif
        }
        if (now.empty()) return false;
        for (const Line& l : now)
            if ((ms - since) / 1000.0 >= l.from && (ms - since) / 1000.0 < l.to) in = l.pad;
        in.handheld = true;
        return true;
    }
    static const std::vector<Line> lines = load(std::getenv("PRIME_PAD_SCRIPT"));
    // PRIME_PAD_SCRIPT_HAND=1: the seconds count from Samus' first use of a panel, and the autopilot plays between the lines.
    static const bool fromHand = std::getenv("PRIME_PAD_SCRIPT_HAND") != nullptr;
    static int64_t start = 0;
    if (lines.empty() || (start == 0 && (fromHand ? !StickLook::g.hand : StickLook::g.seen == 0))) return false;
    if (start == 0) start = StickLook::NowMs();
    const double t = (StickLook::NowMs() - start) / 1000.0;
    // PRIME_TILT_SCRIPT="from to back side;...": the console in handheld mode, held at 45 degrees, is tilted from..to
    // seconds by so many degrees (back: towards the player, side: right side down), taking half a second each way.
    static const auto tilts = [] {
        std::vector<std::array<float, 4>> v;
        const char* p = std::getenv("PRIME_TILT_SCRIPT");
        std::array<float, 4> a{};
        int used = 0;
        while (p != nullptr && std::sscanf(p, "%f %f %f %f%n", &a[0], &a[1], &a[2], &a[3], &used) == 4) {
            v.push_back(a);
            p += used;
            if (*p == ';') ++p;
        }
        return v;
    }();
    if (!tilts.empty()) {
        float back = 45.0f, side = 0.0f;
        for (const auto& a : tilts) {
            const float part = static_cast<float>(std::clamp(std::min(t - a[0], a[1] - t) / 0.5, 0.0, 1.0));
            back += a[2] * part;
            side += a[3] * part;
        }
        back *= 0.0174533f;
        side *= 0.0174533f;
        in.motion = {LeverMotion::Kind::Tilt, std::sin(side), -std::sin(back) * std::cos(side), -std::cos(back) * std::cos(side)};
    }
    // PRIME_JOYCON_SCRIPT="at seconds metres degrees;...": a right Joy-Con held at 30 degrees is thrust that far (minus:
    // pulled back), or turned that far to the right and left so until the end, taking so long.
    static const auto moves = [] {
        std::vector<std::array<float, 4>> v;
        const char* p = std::getenv("PRIME_JOYCON_SCRIPT");
        std::array<float, 4> a{};
        int used = 0;
        while (p != nullptr && std::sscanf(p, "%f %f %f %f%n", &a[0], &a[1], &a[2], &a[3], &used) == 4) {
            v.push_back(a);
            p += used;
            if (*p == ';') ++p;
        }
        return v;
    }();
    if (!moves.empty()) {
        float thrust = 0.0f, turn = 0.0f, spin = 0.0f;
        for (const auto& a : moves) {
            const float part = std::clamp((static_cast<float>(t) - a[0]) / a[1], 0.0f, 1.0f);
            turn += a[3] * 0.0174533f * part;
            if (part > 0.0f && part < 1.0f) {
                thrust += a[2] * 6.2831853f / (a[1] * a[1]) / 9.81f * std::sin(part * 6.2831853f);
                spin += std::fabs(a[3]) / 360.0f / a[1];
            }
        }
        const float y = -0.5f - thrust * 0.866f, z = -0.866f + thrust * 0.5f;
        in.motion = {LeverMotion::Kind::Remote, -z * std::sin(turn), y, z * std::cos(turn), spin};
    }
    // PRIME_TURN_SCRIPT="from to right up;...": that Joy-Con turns so many degrees a second to the right and upwards.
    static const auto turns = [] {
        std::vector<std::array<float, 4>> v;
        const char* p = std::getenv("PRIME_TURN_SCRIPT");
        std::array<float, 4> a{};
        int used = 0;
        while (p != nullptr && std::sscanf(p, "%f %f %f %f%n", &a[0], &a[1], &a[2], &a[3], &used) == 4) {
            v.push_back(a);
            p += used;
            if (*p == ';') ++p;
        }
        return v;
    }();
    for (const auto& a : turns) {
        if (t < a[0] || t >= a[1]) continue;
        in.motion.wx = a[3] / 360.0f; // held at 30 degrees: up is (0, 0.5, 0.866) in its frame
        in.motion.wy = -a[2] / 360.0f * 0.5f;
        in.motion.wz = -a[2] / 360.0f * 0.866f;
    }
    bool playing = !fromHand;
    for (const Line& l : lines)
        if (t >= l.from && t < l.to) {
            const LeverMotion::Reading motion = in.motion;
            in = l.pad;
            in.motion = motion;
            playing = true;
        }
    in.handheld = std::getenv("PRIME_PAD_HANDHELD") != nullptr;
    in.joyCons = in.motion.kind == LeverMotion::Kind::Remote;
    return playing;
}

#if defined(__SWITCH__)
struct SwitchPad {
    PadState pad{};
    HidVibrationDeviceHandle motors[2]{};
    int motorCount = 0;
    u32 motorStyle = 0;
    bool asked = false;
    HidSixAxisSensorHandle sensors[2]{};
    int sensorCount = 0; // a pair: left, right
    u32 sensorStyle = 0;
    bool sensorSeen = false;
};

SwitchPad& Pad() {
    static SwitchPad p;
    if (!p.asked) {
        p.asked = true;
        padConfigureInput(1, HidNpadStyleSet_NpadStandard);
        padInitializeDefault(&p.pad);
    }
    return p;
}

void ReadStick(const HidAnalogStickState& stick, float& x, float& y) {
    constexpr float kDead = 0.13f, kFull = 0.95f;
    x = stick.x / 32767.0f;
    y = stick.y / 32767.0f;
    const float length = std::sqrt(x * x + y * y);
    const float scale = length <= kDead ? 0.0f : std::min((length - kDead) / (kFull - kDead), 1.0f) / length;
    x *= scale;
    y *= scale;
}

// The accelerometer of what the player holds. The console and a Pro Controller are tilted, Joy-Cons move as a Wii
// Remote and a Nunchuk.
LeverMotion::Reading ReadMotion(SwitchPad& p) {
    using LeverMotion::Kind;
    const u32 set = padGetStyleSet(&p.pad);
    struct Source { u32 style; int count; Kind kind; const char* name; };
    static constexpr Source kSources[] = {
        {HidNpadStyleTag_NpadHandheld, 1, Kind::Tilt, "handheld"},
        {HidNpadStyleTag_NpadFullKey, 1, Kind::Tilt, "Pro Controller"},
        {HidNpadStyleTag_NpadJoyDual, 2, Kind::Remote, "two Joy-Cons"},
        {HidNpadStyleTag_NpadJoyRight, 1, Kind::Remote, "single right Joy-Con"}};
    const Source* source = nullptr;
    for (const Source& one : kSources)
        if ((set & one.style) != 0) { source = &one; break; }
    const u32 style = source == nullptr ? 0 : source->style;
    if (style != p.sensorStyle) {
        for (int i = 0; i < p.sensorCount; ++i) hidStopSixAxisSensor(p.sensors[i]);
        p.sensorStyle = style;
        p.sensorCount = 0;
        p.sensorSeen = false;
        if (source == nullptr) return {};
        const HidNpadIdType id = style == HidNpadStyleTag_NpadHandheld ? HidNpadIdType_Handheld : HidNpadIdType_No1;
        Result rc = hidGetSixAxisSensorHandles(p.sensors, source->count, id, static_cast<HidNpadStyleTag>(style));
        if (R_SUCCEEDED(rc)) {
            p.sensorCount = source->count;
            for (int i = 0; i < p.sensorCount; ++i) rc = hidStartSixAxisSensor(p.sensors[i]);
        }
        std::printf("[motion] %s, start 0x%x\n", source->name, rc);
    }
    if (p.sensorCount == 0) return {};
    HidSixAxisSensorState state{};
    if (hidGetSixAxisSensorStates(p.sensors[p.sensorCount - 1], &state, 1) == 0 ||
        (state.attributes & HidSixAxisSensorAttribute_IsConnected) == 0)
        return {};
    const HidVector& a = state.acceleration;
    if (!p.sensorSeen && (a.x != 0.0f || a.y != 0.0f || a.z != 0.0f)) {
        p.sensorSeen = true;
        std::printf("[motion] first reading %+.2f %+.2f %+.2f\n", a.x, a.y, a.z);
    }
    const HidVector& w = state.angular_velocity;
    LeverMotion::Reading r{source->kind, a.x, a.y, a.z, std::sqrt(w.x * w.x + w.y * w.y + w.z * w.z), w.x, w.y, w.z};
    HidSixAxisSensorState left{};
    if (p.sensorCount == 2 && hidGetSixAxisSensorStates(p.sensors[0], &left, 1) != 0 &&
        (left.attributes & HidSixAxisSensorAttribute_IsConnected) != 0) {
        r.nunchuk = true;
        r.nx = left.acceleration.x;
        r.ny = left.acceleration.y;
        r.nz = left.acceleration.z;
    }
    return r;
}

Controls SampleSwitch(State& s, float dt) {
    static const PadSettings settings{kartpad_opt("look_speed", 100) / 100.0f, 1.0f,
                                      kartpad_opt("motion", 100) / 100.0f, kartpad_opt("motion_flip", 0),
                                      kartpad_opt("pad_trace", 0) != 0, kartpad_opt("buttons", 0)};
    static constexpr std::pair<u64, uint32_t> kButtons[] = {
        {HidNpadButton_A, kA}, {HidNpadButton_B, kB}, {HidNpadButton_X, kX}, {HidNpadButton_Y, kY}, {HidNpadButton_L, kL},
        {HidNpadButton_R, kR}, {HidNpadButton_ZL, kZL}, {HidNpadButton_ZR, kZR}, {HidNpadButton_Plus, kPlus},
        {HidNpadButton_Minus, kMinus}, {HidNpadButton_StickL, kLeftPress}, {HidNpadButton_StickR, kRightPress},
        {HidNpadButton_Up, kUp}, {HidNpadButton_Down, kDown}, {HidNpadButton_Left, kLeft}, {HidNpadButton_Right, kRight}};
    SwitchPad& p = Pad();
    padUpdate(&p.pad);
    const u64 down = padGetButtons(&p.pad);
    PadInput in;
    for (const auto& [from, to] : kButtons)
        if ((down & from) != 0) in.down |= to;
    ReadStick(padGetStickPos(&p.pad, 0), in.lx, in.ly);
    ReadStick(padGetStickPos(&p.pad, 1), in.rx, in.ry);
    in.motion = ReadMotion(p);
    in.handheld = padIsHandheld(&p.pad);
    in.joyCons = !in.handheld && (padGetStyleSet(&p.pad) & (HidNpadStyleTag_NpadJoyDual | HidNpadStyleTag_NpadJoyRight)) != 0;
    return FromPad(in, settings, s, dt);
}

void RumbleSwitch(bool on) {
    SwitchPad& p = Pad();
    const u32 style = padGetStyleSet(&p.pad) | (padIsHandheld(&p.pad) ? 1u << 31 : 0u);
    if (style != p.motorStyle) {
        p.motorStyle = style;
        p.motorCount = 0;
        const HidNpadIdType id = padIsHandheld(&p.pad) ? HidNpadIdType_Handheld : HidNpadIdType_No1;
        for (u32 bit : {HidNpadStyleTag_NpadFullKey, HidNpadStyleTag_NpadHandheld, HidNpadStyleTag_NpadJoyDual}) {
            if ((style & bit) == 0) continue;
            if (R_SUCCEEDED(hidInitializeVibrationDevices(p.motors, 2, id, static_cast<HidNpadStyleTag>(bit)))) p.motorCount = 2;
            break;
        }
    }
    if (p.motorCount == 0) return;
    // Gentle: the motors of a Wii Remote are weak, and the game runs them often. perf.cfg `rumble` in percent.
    static const float level = std::clamp(kartpad_opt("rumble", 100) / 100.0f, 0.0f, 4.0f);
    const float strength = on ? 0.13f * level : 0.0f;
    const HidVibrationValue v{strength, 160.0f, strength, 320.0f};
    const HidVibrationValue values[2] = {v, v};
    hidSendVibrationValues(p.motors, values, p.motorCount);
}
#endif

} // namespace HostDetail

using namespace HostDetail;

bool Enabled() {
    // Off by default in Mario Kart, which plays with any controller; on where the pointer is the controls.
    return RuntimeConfigFile::EmulatedWiiRemoteEnabled(!RECOMP_GAME_IS_MKW);
}

#if !defined(__SWITCH__)
// Test aid: PRIME_VIRTUAL_PAD="lx ly rx ry" connects a controller that SDL plays itself, with the sticks held like that for
// two seconds out of four, so that the whole way from a real one is used.
void TestPad() {
    static const char* const text = std::getenv("PRIME_VIRTUAL_PAD");
    if (text == nullptr) return;
    static float v[4]{};
    static SDL_Joystick* const stick = [] {
        std::sscanf(text, "%f %f %f %f", &v[0], &v[1], &v[2], &v[3]);
        SDL_VirtualJoystickDesc d;
        SDL_INIT_INTERFACE(&d);
        d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        d.naxes = SDL_GAMEPAD_AXIS_COUNT;
        d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        d.name = "Test pad";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
        std::printf("[pad] test pad %u %s\n", id, id == 0 ? SDL_GetError() : "");
        return id == 0 ? nullptr : SDL_OpenJoystick(id);
    }();
    if (stick == nullptr) return;
    const bool on = (StickLook::NowMs() / 2000) % 2 == 0;
    for (int i = 0; i < 4; ++i) SDL_SetJoystickVirtualAxis(stick, i, on ? static_cast<Sint16>(v[i] * 32767.0f) : 0);
}
#endif

static Controls SampleSources() {
    State& s = Get();
    const auto now = Clock::now();
    const float dt = s.last.time_since_epoch().count() == 0
                         ? 0.0f
                         : std::min(std::chrono::duration<float>(now - s.last).count(), 0.1f);
    s.last = now;

    static const bool wantsLook = [] {
#if defined(__SWITCH__)
        const bool on = kartpad_opt("stick_look", 1) != 0;
#else
        const bool on = std::getenv("PRIME_STICK_LOOK") != nullptr; // test aid on the PC
#endif
        return on;
    }();
    StickLook::g.enabled = wantsLook;

    Controls c;
    if (PadInput script; PadScript(script)) {
        return FromPad(script, {.trace = true}, s, dt);
    }
    if (InputScript(now, c) || Autopilot(now, c)) return c;
#if defined(__SWITCH__)
    if (!InputBindings::InputBlocked()) return SampleSwitch(s, dt);
#endif
#if !defined(__SWITCH__)
    // With the mouse as the controls (PRIME_STICK_LOOK), a click keeps it in the window, or a shot while turning could land on
    // the desktop. Esc (the settings) lets it go.
    static SDL_Window* grabbed = nullptr;
    if (grabbed != nullptr && InputBindings::InputBlocked()) {
        SDL_SetWindowMouseGrab(grabbed, false);
        grabbed = nullptr;
    }
#endif
    if (InputBindings::InputBlocked()) {
        c.pointerX = s.cursorX;
        c.pointerY = s.cursorY;
        return c; // the settings overlay owns input: the remote is at rest
    }

    SDL_Gamepad* pad = Port1Gamepad();
    int keyCount = 0;
    const bool* keys = SDL_GetKeyboardState(&keyCount);
    const auto key = [&](SDL_Scancode code) { return keys != nullptr && code < keyCount && keys[code]; };
#if !defined(__SWITCH__)
    // PRIME_STICK_LOOK on the PC: a controller plays as on the Switch, by the places of the buttons (A is the right one).
    // Whoever uses the mouse or the keyboard instead gets the pointer, which turns the view at the edges.
    if (wantsLook) {
        TestPad();
        static bool usePad = true;
        float unusedX = 0.0f, unusedY = 0.0f;
        PadInput in;
        if (pad != nullptr) {
            static constexpr std::pair<SDL_GamepadButton, uint32_t> kButtons[] = {
                {SDL_GAMEPAD_BUTTON_EAST, kA}, {SDL_GAMEPAD_BUTTON_SOUTH, kB}, {SDL_GAMEPAD_BUTTON_NORTH, kX}, {SDL_GAMEPAD_BUTTON_WEST, kY},
                {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kL}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kR}, {SDL_GAMEPAD_BUTTON_START, kPlus},
                {SDL_GAMEPAD_BUTTON_BACK, kMinus}, {SDL_GAMEPAD_BUTTON_LEFT_STICK, kLeftPress}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, kRightPress},
                {SDL_GAMEPAD_BUTTON_DPAD_UP, kUp}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, kDown}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT, kLeft},
                {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kRight}};
            for (const auto& [from, to] : kButtons)
                if (SDL_GetGamepadButton(pad, from)) in.down |= to;
            if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 10000) in.down |= kZL;
            if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 10000) in.down |= kZR;
            in.lx = Axis(pad, SDL_GAMEPAD_AXIS_LEFTX);
            in.ly = -Axis(pad, SDL_GAMEPAD_AXIS_LEFTY);
            in.rx = Axis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
            in.ry = -Axis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
        }
        bool anyKey = SDL_GetMouseState(&unusedX, &unusedY) != 0;
        for (int i = 0; keys != nullptr && i < keyCount && !anyKey; ++i) anyKey = keys[i];
        if (in.down != 0 || in.lx != 0.0f || in.ly != 0.0f || in.rx != 0.0f || in.ry != 0.0f) usePad = true;
        else if (anyKey) usePad = false;
        const bool now2 = pad != nullptr && usePad;
        static int told = -1;
        if (told != static_cast<int>(now2)) {
            told = now2;
            std::printf("[pad] controls: %s\n", now2 ? SDL_GetGamepadName(pad) : "mouse and keyboard");
        }
        StickLook::g.enabled = now2;
        float atX = 0.0f, atY = 0.0f;
        if (SDL_Window* window = SDL_GetMouseFocus(); !now2 && grabbed == nullptr && window != nullptr && SDL_GetMouseState(&atX, &atY) != 0) {
            grabbed = window;
            std::printf("[pad] mouse kept in the window: %d\n", SDL_SetWindowMouseGrab(window, true));
        }
        if (now2) {
            static const int layout = [] { const char* e = std::getenv("PRIME_BUTTONS"); return e != nullptr ? std::atoi(e) : 0; }();
            return FromPad(in, {.buttons = layout}, s, dt);
        }
    }
#endif

    // Mouse: absolute pointer inside the focused window.
    float mx = 0.0f, my = 0.0f;
    const SDL_MouseButtonFlags mouse = SDL_GetMouseState(&mx, &my);
    if (SDL_Window* window = SDL_GetMouseFocus()) {
        int w = 0, h = 0;
        SDL_GetWindowSize(window, &w, &h);
        if (w > 0 && h > 0) {
            const float nx = std::clamp(mx / static_cast<float>(w) * 2.0f - 1.0f, -1.0f, 1.0f);
            const float ny = std::clamp(my / static_cast<float>(h) * 2.0f - 1.0f, -1.0f, 1.0f);
            if (nx != s.mouseX || ny != s.mouseY || mouse != 0) {
                s.mouseActiveUntil = now + kMouseHold;
            }
            s.mouseX = nx;
            s.mouseY = ny;
        }
    }

    // Right stick: a cursor that moves at kPointerSpeed and stays where it was left.
    const float rx = Axis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
    const float ry = Axis(pad, SDL_GAMEPAD_AXIS_RIGHTY);
    if (rx != 0.0f || ry != 0.0f) {
        s.mouseActiveUntil = {};
        s.cursorX = std::clamp(s.cursorX + rx * kPointerSpeed * 2.0f * dt, -1.0f, 1.0f);
        s.cursorY = std::clamp(s.cursorY + ry * kPointerSpeed * 2.0f * dt, -1.0f, 1.0f);
    }
    if (Pressed(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK) || key(SDL_SCANCODE_TAB)) {
        s.cursorX = s.cursorY = 0.0f;
        s.mouseActiveUntil = {};
    }
    if (now < s.mouseActiveUntil) {
        s.cursorX = s.mouseX;
        s.cursorY = s.mouseY;
    }
    c.pointerX = s.cursorX;
    c.pointerY = s.cursorY;

    // Nunchuk stick: gamepad left stick or WASD (up is positive on the Nunchuk, down on SDL).
    float sx = Axis(pad, SDL_GAMEPAD_AXIS_LEFTX);
    float sy = -Axis(pad, SDL_GAMEPAD_AXIS_LEFTY);
    if (key(SDL_SCANCODE_A)) sx = -1.0f;
    if (key(SDL_SCANCODE_D)) sx = 1.0f;
    if (key(SDL_SCANCODE_W)) sy = 1.0f;
    if (key(SDL_SCANCODE_S)) sy = -1.0f;
    c.stickX = sx;
    c.stickY = sy;

    const bool rt = pad != nullptr && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000;
    const bool lt = pad != nullptr && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000;
    uint16_t b = 0;
    const auto set = [&b](bool on, uint16_t bit) {
        if (on) b |= bit;
    };
    set(rt || (mouse & SDL_BUTTON_LMASK) != 0, Button::A);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_SOUTH) || key(SDL_SCANCODE_SPACE), Button::B);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_NORTH) || key(SDL_SCANCODE_Q), Button::Minus);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_START) || key(SDL_SCANCODE_RETURN), Button::Plus);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) || key(SDL_SCANCODE_1), Button::One);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_BACK) || key(SDL_SCANCODE_2), Button::Two);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_GUIDE) || key(SDL_SCANCODE_H), Button::Home);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_DPAD_UP) || key(SDL_SCANCODE_UP), Button::Up);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || key(SDL_SCANCODE_DOWN) || key(SDL_SCANCODE_R), Button::Down);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || key(SDL_SCANCODE_LEFT), Button::Left);
    set(Pressed(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || key(SDL_SCANCODE_RIGHT), Button::Right);
    c.buttons = b;
    c.z = lt || (mouse & SDL_BUTTON_RMASK) != 0;
    c.c = Pressed(pad, SDL_GAMEPAD_BUTTON_EAST) || key(SDL_SCANCODE_LSHIFT);
    c.shakeRemote = Pressed(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) || key(SDL_SCANCODE_G);
    c.shakeNunchuk = Pressed(pad, SDL_GAMEPAD_BUTTON_WEST) || key(SDL_SCANCODE_E);

    Motion(s, dt, key(SDL_SCANCODE_F) ? 1.0f : key(SDL_SCANCODE_V) ? -1.0f : 0.0f,
           key(SDL_SCANCODE_X) ? -1.0f : key(SDL_SCANCODE_C) ? 1.0f : 0.0f, c);
    return c;
}

// Test aid PRIME_THROW_TEST="seconds g cycles;...": one of these Nunchuk throws after the other, every two seconds.
void ThrowTest(Controls& c) {
    static const auto throws = [] {
        std::vector<std::array<float, 3>> v;
        const char* p = std::getenv("PRIME_THROW_TEST");
        std::array<float, 3> a{};
        int used = 0;
        while (p != nullptr && std::sscanf(p, "%f %f %f%n", &a[0], &a[1], &a[2], &used) == 3) {
            v.push_back(a);
            p += used;
            if (*p == ';') ++p;
        }
        return v;
    }();
    static int64_t start = 0;
    if (throws.empty() || StickLook::g.seen == 0) return;
    if (start == 0) start = StickLook::NowMs();
    const float t = (StickLook::NowMs() - start) / 1000.0f - 3.0f;
    if (t < 0.0f) return;
    const size_t which = static_cast<size_t>(t / 2.0f);
    if (which >= throws.size()) return;
    const float at = std::fmod(t, 2.0f);
    const auto& one = throws[which];
    static size_t last = ~size_t{0};
    if (which != last) std::printf("[throw] %lld %.2f s %.1f g %.1f cycles\n", static_cast<long long>(StickLook::NowMs()), one[0], one[1], one[2]);
    last = which;
    if (at < one[0]) c.nunchukThrow = one[1] * std::sin(at / one[0] * one[2] * 6.2831853f);
}

Controls SampleHost() {
    Controls c = SampleSources();
    ThrowTest(c);
    // The game takes the Nunchuk stick's middle when the Nunchuk connects, so a stick held during the start would
    // leave Samus walking for the whole session. It is not needed before the player first has control.
#if defined(RECOMP_TRILOGY)
    // These programs do not report first control (Prime 3's natives do), so go by time: the Nunchuk connects in the first seconds.
    static const Clock::time_point first = Clock::now();
    if (Clock::now() - first < std::chrono::seconds(8)) c.stickX = c.stickY = 0.0f;
#else
    if (StickLook::g.seen == 0) c.stickX = c.stickY = 0.0f;
#endif
    return c;
}

void SetHostRumble(bool on) {
    State& s = Get();
    on = on && RuntimeConfigFile::WiiRumbleEnabled();
    const auto now = Clock::now();
    // Refresh a held rumble before SDL's duration runs out; stop it once.
    if (on == s.rumble && (!on || now < s.rumbleRefresh)) return;
    s.rumble = on;
    s.rumbleRefresh = now + std::chrono::milliseconds(150);
#if defined(__SWITCH__)
    RumbleSwitch(on);
    return;
#endif
    if (SDL_Gamepad* pad = Port1Gamepad()) {
        SDL_RumbleGamepad(pad, on ? 0x8000 : 0, on ? 0x8000 : 0, on ? 250 : 0);
    }
}

} // namespace Wiimote::Emulated
