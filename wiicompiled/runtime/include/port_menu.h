#pragma once
// The folder on the card: the Trilogy's, or prime3 for the standalone Prime 3 (switch/gen_runtime.py).
#ifndef PRIME_FOLDER
#define PRIME_FOLDER "primetrilogy"
#endif
// The port's own options screen for Metroid Prime 3: - and + pressed together open and close it. Language, which button does
// what (for the layout in use), and whether separate Joy-Cons act as a Wii Remote and Nunchuk. The game keeps running below it,
// with the controls at rest. Kept in options.cfg ("name number" lines) next to perf.cfg; the PC build uses UserData.
// The game's thread both samples the controller and draws, so there is no locking.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "port_update.h"

#if defined(__SWITCH__)
extern "C" int kartpad_opt(const char* key, int fallback); // perf.cfg
#endif

namespace PortMenu {

// Of the Trilogy's programs only Prime 3 has a language and 60 fps to choose (its natives set this to 0): the others' list starts
// at the fifth row.
#if defined(RECOMP_TRILOGY)
inline int firstRow = 4;
#else
inline int firstRow = 0;
#endif
// The Trilogy's menu chooses the language too (its natives set this): the list starts with that row, then goes on at firstRow.
// Kept in options.cfg, so the choice is the same one for the menu and all three games.
inline bool languageRow = false;
inline bool Shown(int row) { return row >= firstRow || (row == 0 && languageRow); }
inline int Next(int row, int step) {
    do row = (row + 9 + step) % 9; while (!Shown(row));
    return row;
}

struct Options {
    int language = 0; // the game's own numbers: 0 English, 1 German, 2 French, 3 Spanish, 4 Italian
    int motion = 1;   // separate Joy-Cons: 1 their movement counts, 0 buttons only
    int aim = 100;    // how far turning the right one aims, percent; 0 it does not aim
    int fps60 = 0;    // Prime 3: 1 every picture as soon as it is ready, up to 60 a second; 0 a steady 30 (perf.cfg `steady`)
    int showFps = 0;  // Prime 3: the pictures per second in the corner
    int textures = 1; // Prime 3: the player's own texture pack (port_textures.cpp), if there is one
    int invert = 0;   // the right stick up looks down: on foot, locked on, swinging and falling; menus and the rings stay
};
struct State {
    Options options;
    int startedLanguage = 0; // the one this run of the game uses; read once at the start
    bool loaded = false, open = false, changed = false;
    int row = 4, page = 0;   // page 0 the options, 1 the buttons, 2 the update page
    int shownLayout = 0;     // 0 handheld, 1 separate Joy-Cons with motion, 2 controller
    int layout = 0;          // the one in use
    uint32_t last = 0;
    bool swallow = false;    // until - and + are both let go
    bool stopping = false, rest = false; // the update page: waiting for its worker to end; closed, until A and B are let go
    double alone[2] = {}, pulse[2] = {};
};
inline State g;

inline const char* Path() {
#if defined(__SWITCH__)
    return "sdmc:/switch/" PRIME_FOLDER "/options.cfg";
#else
    return "UserData/options.cfg";
#endif
}

// 60 fps has its own file: the menu, Prime 1 and Prime 2 write options.cfg too and would drop a line they do not know.
inline const char* Path60() {
#if defined(__SWITCH__)
    return "sdmc:/switch/" PRIME_FOLDER "/prime3.cfg";
#else
    return "UserData/prime3.cfg";
#endif
}

inline const Options& Get() {
    if (!g.loaded) {
        g.loaded = true;
#if defined(__SWITCH__)
        g.options.invert = kartpad_opt("look_invert", 0) != 0; // until it has been chosen here
#else
        g.options.invert = std::getenv("PRIME_LOOK_INVERT") != nullptr;
#endif
        if (FILE* f = std::fopen(Path(), "r")) {
            char name[64], line[160];
            int value = 0;
            while (std::fgets(line, sizeof line, f)) {
                if (std::sscanf(line, "%63s %d", name, &value) != 2) continue;
                if (std::strcmp(name, "language") == 0 && value >= 0 && value <= 4) g.options.language = value;
                if (std::strcmp(name, "joycon_motion") == 0) g.options.motion = value != 0;
                if (std::strcmp(name, "joycon_aim") == 0) g.options.aim = std::clamp(value, 0, 500);
                if (std::strcmp(name, "look_invert") == 0) g.options.invert = value != 0;
            }
            std::fclose(f);
        }
        if (firstRow == 0) {
#if defined(__SWITCH__)
            g.options.fps60 = kartpad_opt("steady", 1) == 0; // until it has been chosen here
            g.options.textures = kartpad_opt("texture_pack", 1) != 0;
#endif
            if (FILE* f = std::fopen(Path60(), "r")) {
                char name[64];
                int value = 0;
                while (std::fscanf(f, "%63s %d", name, &value) == 2) {
                    if (std::strcmp(name, "fps60") == 0) g.options.fps60 = value != 0;
                    if (std::strcmp(name, "show_fps") == 0) g.options.showFps = value != 0;
                    if (std::strcmp(name, "texture_pack") == 0) g.options.textures = value != 0;
                }
                std::fclose(f);
            }
        }
        g.startedLanguage = g.options.language;
        std::printf("[options] language %d, Joy-Con motion %d, aim %d, up/down %s\n", g.options.language, g.options.motion, g.options.aim, g.options.invert ? "inverted" : "normal");
        if (firstRow == 0) std::printf("[options] 60 fps %s\n", g.options.fps60 ? "on" : "off");
    }
    return g.options;
}

inline void Save() {
    if (!g.changed) return;
    g.changed = false;
    FILE* f = std::fopen(Path(), "w");
    if (f == nullptr) {
        std::printf("[options] cannot write %s\n", Path());
        return;
    }
    std::fprintf(f, "language %d\njoycon_motion %d\njoycon_aim %d\nlook_invert %d\n", g.options.language, g.options.motion, g.options.aim, g.options.invert);
    std::fclose(f);
    if (firstRow != 0) return;
    if ((f = std::fopen(Path60(), "w")) == nullptr) {
        std::printf("[options] cannot write %s\n", Path60());
        return;
    }
    std::fprintf(f, "fps60 %d\nshow_fps %d\ntexture_pack %d\n", g.options.fps60, g.options.showFps, g.options.textures);
    std::fclose(f);
}

// "Check for Update" was chosen in the Trilogy menu.
inline void OpenUpdate() {
    if (PortUpdate::Busy()) return;
    g.open = true;
    g.page = 2;
    g.stopping = false;
    PortUpdate::Begin();
}
// The update page's buttons. Its worker must have ended before the page closes: a game may be started next.
inline void UpdatePage(bool a, bool b) {
    using PortUpdate::State;
    const State state = PortUpdate::Get().state;
    bool close = false;
    if (PortUpdate::Busy()) {
        if (b) { g.stopping = true; PortUpdate::Stop(); }
    } else if (g.stopping) close = true;
    else if (state == State::Offer) { if (a) PortUpdate::Accept(); close = b; }
    else if (state == State::Failed) { if (a) PortUpdate::Begin(); close = b; }
    else close = a || b;
    if (!close) return;
    g.open = g.stopping = false;
    g.page = 0;
    g.rest = true;
}

// The buttons the menu knows, as in wiimote_emulated_host.cpp's PadBit.
struct Keys { uint32_t minus, plus, a, b, up, down, left, right; };

// Takes the controller's state; what comes back is what the game may see. `owns`: the game's controls are at rest.
inline uint32_t Update(uint32_t down, float stickX, float stickY, int layout, const Keys& k, float dt, bool& owns) {
    Get();
    g.layout = layout;
    const uint32_t both = k.minus | k.plus;
    if (g.rest && (down & (k.a | k.b)) == 0) g.rest = false;
    if ((down & both) == both && !g.swallow && !(g.open && g.page == 2)) {
        g.swallow = true;
        g.open = !g.open;
        g.page = 0;
        g.row = languageRow ? 0 : firstRow;
        g.shownLayout = layout;
        g.alone[0] = g.alone[1] = g.pulse[0] = g.pulse[1] = 0.0;
        if (!g.open) Save();
    }
    if (g.swallow && (down & both) == 0) g.swallow = false;
    owns = g.open || g.swallow || g.rest;
    uint32_t dirs = down;
    if (stickY > 0.6f) dirs |= k.up;
    if (stickY < -0.6f) dirs |= k.down;
    if (stickX > 0.6f) dirs |= k.right;
    if (stickX < -0.6f) dirs |= k.left;
    const uint32_t pressed = dirs & ~g.last;
    g.last = dirs;
    if (owns) {
        if (!g.open) return 0;
        if (g.page == 2) {
            UpdatePage((pressed & k.a) != 0, (pressed & k.b) != 0);
            return 0;
        }
        if (g.page == 1) {
            if ((pressed & k.right) != 0) g.shownLayout = (g.shownLayout + 1) % 3;
            if ((pressed & k.left) != 0) g.shownLayout = (g.shownLayout + 2) % 3;
            if ((pressed & (k.b | k.a)) != 0) g.page = 0;
            return 0;
        }
        if ((pressed & k.up) != 0) g.row = Next(g.row, -1);
        if ((pressed & k.down) != 0) g.row = Next(g.row, 1);
        const int step = (pressed & (k.right | k.a)) != 0 ? 1 : (pressed & k.left) != 0 ? -1 : 0;
        if (step != 0 && g.row == 0) { g.options.language = (g.options.language + 5 + step) % 5; g.changed = true; }
        if (step != 0 && g.row == 1) { g.options.fps60 ^= 1; g.changed = true; }
        if (step != 0 && g.row == 2) { g.options.showFps ^= 1; g.changed = true; }
        if (step != 0 && g.row == 3) { g.options.textures ^= 1; g.changed = true; }
        if (step != 0 && g.row == 4) { g.options.motion ^= 1; g.changed = true; }
        if (step != 0 && g.row == 5) { g.options.aim = std::clamp(g.options.aim + 25 * step, 0, 500); g.changed = true; }
        if (step != 0 && g.row == 6) { g.options.invert ^= 1; g.changed = true; }
        if ((pressed & k.a) != 0 && g.row == 7) g.page = 1;
        if ((pressed & k.b) != 0 || ((pressed & k.a) != 0 && g.row == 8)) {
            g.open = false;
            g.swallow = true; // the button that closed it does not reach the game: see below
            Save();
        }
        return 0;
    }
    // One of the two alone reaches the game a tenth of a second later, so that pressing both does not open the map or the
    // Wii's HOME menu first. A shorter tap still arrives, as a press of that length.
    constexpr double kWait = 0.1;
    const uint32_t bits[2] = {k.minus, k.plus};
    for (int i = 0; i < 2; ++i) {
        if ((down & bits[i]) != 0) {
            g.alone[i] += dt;
            if (g.alone[i] < kWait) down &= ~bits[i];
        } else {
            if (g.alone[i] > 0.0 && g.alone[i] < kWait) g.pulse[i] = kWait;
            g.alone[i] = 0.0;
            if (g.pulse[i] > 0.0) { g.pulse[i] -= dt; down |= bits[i]; }
        }
    }
    return down;
}

} // namespace PortMenu
