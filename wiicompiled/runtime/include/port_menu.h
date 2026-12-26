#pragma once
// The port's own options screen for Metroid Prime 3: - and + pressed together open and close it. Language, which button does
// what (for the layout in use), and whether separate Joy-Cons act as a Wii Remote and Nunchuk. The game keeps running below it,
// with the controls at rest. Kept in options.cfg ("name number" lines) next to perf.cfg; the PC build uses UserData.
// The game's thread both samples the controller and draws, so there is no locking.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace PortMenu {

struct Options {
    int language = 0; // the game's own numbers: 0 English, 1 German, 2 French, 3 Spanish, 4 Italian
    int motion = 1;   // separate Joy-Cons: 1 their movement counts, 0 buttons only
    int aim = 100;    // how far turning the right one aims, percent; 0 it does not aim
};
struct State {
    Options options;
    int startedLanguage = 0; // the one this run of the game uses; read once at the start
    bool loaded = false, open = false, changed = false;
    int row = 0, page = 0;   // page 0 the options, 1 the buttons
    int shownLayout = 0;     // 0 handheld, 1 separate Joy-Cons with motion, 2 controller
    int layout = 0;          // the one in use
    uint32_t last = 0;
    bool swallow = false;    // until - and + are both let go
    double alone[2] = {}, pulse[2] = {};
};
inline State g;

inline const char* Path() {
#if defined(__SWITCH__)
    return "sdmc:/switch/prime3/options.cfg";
#else
    return "UserData/options.cfg";
#endif
}

inline const Options& Get() {
    if (!g.loaded) {
        g.loaded = true;
        if (FILE* f = std::fopen(Path(), "r")) {
            char name[64], line[160];
            int value = 0;
            while (std::fgets(line, sizeof line, f)) {
                if (std::sscanf(line, "%63s %d", name, &value) != 2) continue;
                if (std::strcmp(name, "language") == 0 && value >= 0 && value <= 4) g.options.language = value;
                if (std::strcmp(name, "joycon_motion") == 0) g.options.motion = value != 0;
                if (std::strcmp(name, "joycon_aim") == 0) g.options.aim = std::clamp(value, 0, 500);
            }
            std::fclose(f);
        }
        g.startedLanguage = g.options.language;
        std::printf("[options] language %d, Joy-Con motion %d, aim %d\n", g.options.language, g.options.motion, g.options.aim);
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
    std::fprintf(f, "language %d\njoycon_motion %d\njoycon_aim %d\n", g.options.language, g.options.motion, g.options.aim);
    std::fclose(f);
}

// The buttons the menu knows, as in wiimote_emulated_host.cpp's PadBit.
struct Keys { uint32_t minus, plus, a, b, up, down, left, right; };

// Takes the controller's state; what comes back is what the game may see. `owns`: the game's controls are at rest.
inline uint32_t Update(uint32_t down, float stickX, float stickY, int layout, const Keys& k, float dt, bool& owns) {
    Get();
    g.layout = layout;
    const uint32_t both = k.minus | k.plus;
    if ((down & both) == both && !g.swallow) {
        g.swallow = true;
        g.open = !g.open;
        g.page = g.row = 0;
        g.shownLayout = layout;
        g.alone[0] = g.alone[1] = g.pulse[0] = g.pulse[1] = 0.0;
        if (!g.open) Save();
    }
    if (g.swallow && (down & both) == 0) g.swallow = false;
    owns = g.open || g.swallow;
    uint32_t dirs = down;
    if (stickY > 0.6f) dirs |= k.up;
    if (stickY < -0.6f) dirs |= k.down;
    if (stickX > 0.6f) dirs |= k.right;
    if (stickX < -0.6f) dirs |= k.left;
    const uint32_t pressed = dirs & ~g.last;
    g.last = dirs;
    if (owns) {
        if (!g.open) return 0;
        if (g.page == 1) {
            if ((pressed & k.right) != 0) g.shownLayout = (g.shownLayout + 1) % 3;
            if ((pressed & k.left) != 0) g.shownLayout = (g.shownLayout + 2) % 3;
            if ((pressed & (k.b | k.a)) != 0) g.page = 0;
            return 0;
        }
        constexpr int kRows = 5;
        if ((pressed & k.up) != 0) g.row = (g.row + kRows - 1) % kRows;
        if ((pressed & k.down) != 0) g.row = (g.row + 1) % kRows;
        const int step = (pressed & (k.right | k.a)) != 0 ? 1 : (pressed & k.left) != 0 ? -1 : 0;
        if (step != 0 && g.row == 0) { g.options.language = (g.options.language + 5 + step) % 5; g.changed = true; }
        if (step != 0 && g.row == 1) { g.options.motion ^= 1; g.changed = true; }
        if (step != 0 && g.row == 2) { g.options.aim = std::clamp(g.options.aim + 25 * step, 0, 500); g.changed = true; }
        if ((pressed & k.a) != 0 && g.row == 3) g.page = 1;
        if ((pressed & k.b) != 0 || ((pressed & k.a) != 0 && g.row == 4)) {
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
