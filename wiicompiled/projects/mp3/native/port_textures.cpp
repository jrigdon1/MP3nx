// Prime 3's pictures from outside the disc: the Switch's buttons in place of the Wii's (switch/prompts/make_icons.py) and the player's
// own texture pack. Both go by the fingerprint of the disc's texture; nothing of the game is changed. Runs on the drawing thread, once a frame.
// The folder on the card: the Trilogy's, or prime3 for the standalone Prime 3 (switch/gen_runtime.py).
#ifndef PRIME_FOLDER
#define PRIME_FOLDER "primetrilogy"
#endif
#include <dolphin/gx.h>
#include <aurora/texture.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "port_menu.h"

#if defined(PORT_MENU_ICONS) // the Trilogy's menu (projects/fe/native/port_textures.cpp): its own buttons, no pack
#define PROMPT_ICONS "icons_fe.bin"
#else
#define PROMPT_ICONS "icons.bin"
#endif

namespace aurora::gx::texture { extern void (*g_frameHook)(); }
namespace aurora::gfx::texture_replacement { void set_limits(uint32_t maxDimension, uint64_t cacheBytes) noexcept; }

__asm__(
#if defined(__SWITCH__)
    ".section .rodata.prompt_icons,\"a\"\n"
#else
    ".section .rdata,\"dr\"\n"
#endif
    ".balign 16\n.globl prompt_icons\nprompt_icons:\n.incbin \"D:/mptrilogy/switch/prompts/" PROMPT_ICONS "\"\n.globl prompt_icons_end\nprompt_icons_end:\n.text\n");
extern "C" const uint8_t prompt_icons[], prompt_icons_end[];

namespace {
struct Icon { uint64_t hash; uint16_t w, h, format, ourW, ourH; int32_t at[3]; }; // at: by layout, handheld / Joy-Cons with motion / controller
constexpr Icon kIcons[] = {
#if defined(PORT_MENU_ICONS)
#include "../../../../switch/prompts/icons_fe.inc"
#else
#include "../../../../switch/prompts/icons.inc"
#endif
};
int Opt(const char* key, int fallback) {
#if defined(__SWITCH__)
    return kartpad_opt(key, fallback);
#else
    const char* v = std::getenv((std::string("PRIME_") + key).c_str());
    return v != nullptr ? std::atoi(v) : fallback;
#endif
}

void Icons() {
    static const bool on = Opt("button_icons", 1) != 0;
    static const int fixed = Opt("icon_layout", -1); // test
    static aurora::texture::ReplacementGroup group;
    static int shown = -1;
    const int layout = fixed >= 0 && fixed <= 2 ? fixed : PortMenu::g.layout;
    if (!on || layout == shown || layout < 0 || layout > 2) return;
    aurora::texture::unregister_replacements(group);
    group = {};
    for (const Icon& i : kIcons) {
        if (i.at[layout] < 0) continue;
        aurora::texture::TextureSourceKey key;
        key.textureHash = i.hash;
        key.width = i.w;
        key.height = i.h;
        key.format = i.format;
        group.registrations.push_back(aurora::texture::register_replacement(
            key, {.bytes = {prompt_icons + i.at[layout], size_t(i.ourW) * i.ourH * 4}, .width = i.ourW, .height = i.ourH, .gxFormat = GX_TF_RGBA8_PC, .label = "button"},
            {.priority = 2})); // above a pack: a pack knows only the Wii's buttons
    }
    shown = layout;
    std::printf("[textures] %zu button pictures, %s\n", group.registrations.size(), layout == 0 ? "handheld" : layout == 1 ? "separate Joy-Cons" : "controller");
}

#if !defined(PORT_MENU_ICONS)
void Pack() {
    static aurora::texture::ReplacementGroup group;
    static bool loaded = false;
    const bool want = PortMenu::Get().textures != 0;
    if (want == loaded) return;
    loaded = want;
    if (!want) {
        aurora::texture::unregister_replacements(group);
        std::printf("[textures] pack off (%zu files)\n", group.registrations.size());
        group = {};
        return;
    }
#if defined(__SWITCH__)
    const char* const folder = "sdmc:/switch/" PRIME_FOLDER "/textures/prime3";
#else
    const char* const folder = "UserData/textures/prime3";
#endif
    aurora::gfx::texture_replacement::set_limits(uint32_t(std::max(0, Opt("texture_max", 1024))), uint64_t(std::clamp(Opt("texture_mb", 384), 64, 768)) << 20);
    const auto start = std::chrono::steady_clock::now();
    group = aurora::texture::load_replacement_directory(folder, {.priority = 1});
    std::printf("[textures] pack: %zu files in %s, %lld ms\n", group.registrations.size(), folder,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()));
}

#else
void Pack() {}
#endif

const bool g_hooked = (aurora::gx::texture::g_frameHook = [] { Icons(); Pack(); }, true);
} // namespace
