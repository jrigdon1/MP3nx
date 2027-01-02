// "Is there a newer version?" in place of the WiiConnect24 connection: asked once per start of the program, when a save slot is loaded.
// All windows are the game's own: the "connecting" window, the one with Yes and No of the option "WiiConnect24", and the one of its
// error messages. Only their text is ours, in the game's five languages. What is loaded and how: switch/src/update_switch.cpp.
// The calls are put in by scripts/patch_shards.py.
#define RECOMP_GAME_NATIVE_SOURCE 1
#if !defined(RECOMP_GAME_PRIME3)
#error "Prime 3 natives belong in a RECOMP_GAME=prime3 build"
#endif
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <string>
#include <string_view>
#include "memory.h"
#include "guest_function_imports.h"
#include "hle_stubs.h"
#include "ppc_runtime.h"
#include "port_menu.h"
#include "port_update.h"

#if defined(__SWITCH__)
extern "C" int kartpad_opt(const char* key, int fallback);
namespace {
// RSO_ScriptGUIScreenFrontEndUI: the screen's open window and what it is for (the game uses 1 to 14)
constexpr uint32_t kWindow = 1024, kPurpose = 360;
enum Purpose : uint32_t { Searching = 90, Offer, Loading, Message };
constexpr uint32_t kStrings = 0x81BE729C, kKey = kStrings + 880; // "WiiConnectOptionText", the name all our texts go by
constexpr uint32_t kRoom = 1024;
using Clock = std::chrono::steady_clock;

uint32_t g_text = 0;               // our text, in the game's memory
uint32_t g_place = 0, g_former = 0; // the entry of the game's list of texts that points to it, and what it pointed to
bool g_asked = false, g_active = false, g_yes = false, g_answered = false;
int g_percent = -1;
Clock::time_point g_since;

bool Is(uint32_t at, std::string_view s) {
    for (uint32_t i = 0; i <= s.size(); ++i) if (Memory::Read8(at + i) != static_cast<uint8_t>(i < s.size() ? s[i] : 0)) return false;
    return true;
}
void Write(std::string s) {
    if (s.size() >= kRoom) s.resize(kRoom - 1);
    for (uint32_t i = 0; i <= s.size(); ++i) Memory::Write8(g_text + i, i < s.size() ? static_cast<uint8_t>(s[i]) : 0);
}
// Calls into the game from here leave its registers and stack as they were.
struct Guest {
    CpuContext* ctx; const CpuContext saved; uint32_t sp;
    explicit Guest(CpuContext* c) : ctx(c), saved(*c), sp(c->gpr[1] - 96) { Memory::Write32(sp, c->gpr[1]); c->gpr[1] = sp; }
    ~Guest() { *ctx = saved; }
    uint32_t operator()(uint32_t f, uint32_t a, uint32_t b = 0, uint32_t c = 0) {
        ctx->gpr[3] = a; ctx->gpr[4] = b; ctx->gpr[5] = c;
        InvokeIndirectCpu(f, ctx);
        return ctx->gpr[3];
    }
    uint32_t Method(uint32_t object, uint32_t slot, uint32_t b = 0, uint32_t c = 0) { return (*this)(Memory::Read32(Memory::Read32(object) + slot), object, b, c); }
};
void SetText(Guest& guest, uint32_t screen, const std::string& s) {
    Write(s);
    guest(0x803FC164u, guest.sp + 16, kKey, 0);                                   // a string of the game's
    guest.Method(Memory::Read32(screen + kWindow), 180, guest.sp + 16);           // the window's text
    guest(0x803FEFF0u, guest.sp + 16, 0xFFFFFFFFu);
}
void Close(Guest& guest, uint32_t screen) {
    const uint32_t w = Memory::Read32(screen + kWindow);
    Memory::Write32(screen + kPurpose, 0);
    Memory::Write32(screen + kWindow, 0);
    if (w != 0) guest.Method(w, 8, 1);
}
// "Connecting": a window without buttons
void OpenWaiting(Guest& guest, uint32_t screen, Purpose purpose, const std::string& s) {
    guest(0x81BE10C4u, screen);
    Memory::Write32(screen + kPurpose, purpose);
    SetText(guest, screen, s);
}
// "Connect with WiiConnect24?": Yes, No
void OpenQuestion(Guest& guest, uint32_t screen, const std::string& s) {
    guest(0x81BD6ACCu, screen);
    Memory::Write32(screen + kPurpose, Offer);
    SetText(guest, screen, s);
    guest.Method(Memory::Read32(screen + kWindow), 184, 0, 0); // on Yes
}
// An error message, closed with a button
void OpenMessage(Guest& guest, uint32_t screen, const std::string& s) {
    Write(s);
    guest.ctx->fpr[1].d = std::bit_cast<float>(Memory::Read32(0x81BE6518u + 3228)); // as for its own
    guest(0x81BE1204u, screen, kKey, Message);
}

int Language() { return std::clamp(PortMenu::g.startedLanguage, 0, 4); }
std::string Put(const char* f, auto... values) { char s[700]; std::snprintf(s, sizeof s, f, values...); return s; }
std::string SearchingText() {
    static constexpr const char* k[] = {"Checking for updates...", "Es wird nach Updates gesucht...", "Recherche de mises \xC3\xA0 jour...",
                                        "Buscando actualizaciones...", "Ricerca di aggiornamenti..."};
    return k[Language()];
}
std::string OfferText() {
    static constexpr const char* k[] = {"Version %s is available (%.1f MB).\nDo you want to download it now?",
                                        "Version %s ist verf\xC3\xBCgbar (%.1f MB).\nJetzt herunterladen?",
                                        "La version %s est disponible (%.1f Mo).\nVoulez-vous la t\xC3\xA9l\xC3\xA9" "charger maintenant ?",
                                        "Versi\xC3\xB3n %s disponible (%.1f MB).\n\xC2\xBF" "Descargarla ahora?",
                                        "Versione %s disponibile (%.1f MB).\nScaricarla ora?"};
    return Put(k[Language()], PortUpdate::NewVersion().c_str(), std::max(0.1f, PortUpdate::NewMegabytes()));
}
std::string LoadingText(int percent) {
    static constexpr const char* k[] = {"Updating... %d%%\nDo not turn off the console.", "Update l\xC3\xA4uft... %d%%\nDie Konsole nicht ausschalten.",
                                        "Mise \xC3\xA0 jour... %d%%\nN'\xC3\xA9teignez pas la console.", "Actualizando... %d%%\nNo apagues la consola.",
                                        "Aggiornamento... %d%%\nNon spegnere la console."};
    return Put(k[Language()], percent);
}
std::string DoneText() {
    static constexpr const char* k[] = {"The update is installed.\nPlease restart the game to use it.",
                                        "Das Update ist installiert.\nSpiel beenden und neu starten, um es zu nutzen.",
                                        "La mise \xC3\xA0 jour est install\xC3\xA9" "e.\nQuittez le jeu et relancez-le pour l'utiliser.",
                                        "La actualizaci\xC3\xB3n est\xC3\xA1 instalada.\nCierra el juego e in\xC3\xAD" "cialo de nuevo para usarla.",
                                        "L'aggiornamento \xC3\xA8 installato.\nChiudi il gioco e riavvialo per usarlo."};
    return k[Language()];
}
std::string FailedText() {
    static constexpr const char* k[] = {"The update did not work. Nothing was changed.\nYou can play on and try again at the next start.",
                                        "Das Update ist fehlgeschlagen. Nichts wurde ge\xC3\xA4ndert.\nDu kannst weiterspielen und es beim n\xC3\xA4" "chsten Start erneut versuchen.",
                                        "La mise \xC3\xA0 jour a \xC3\xA9" "chou\xC3\xA9. Rien n'a \xC3\xA9t\xC3\xA9 modifi\xC3\xA9.\nVous pouvez jouer et r\xC3\xA9" "essayer au prochain d\xC3\xA9marrage.",
                                        "La actualizaci\xC3\xB3n ha fallado. No se ha cambiado nada.\nPuedes jugar e intentarlo en el pr\xC3\xB3ximo inicio.",
                                        "L'aggiornamento non \xC3\xA8 riuscito. Non \xC3\xA8 cambiato nulla.\nPuoi giocare e riprovare al prossimo avvio."};
    return k[Language()];
}
void End() { g_active = g_answered = false; }
}

// A save slot was loaded: where the game went on to connect to WiiConnect24.
extern "C" void Prime3_UpdateAsk(CpuContext* ctx, uint32_t screen) {
    if (g_asked || g_active || Memory::Read32(screen + kWindow) != 0 || !PortUpdate::Exists() || !Is(kKey, "WiiConnectOptionText")) return;
    g_asked = true;
    if (kartpad_opt("update_check", 1) == 0) return; // perf.cfg: update_check 0
    if (!PortUpdate::Connected()) {
        std::printf("[update] not on the internet: not asked\n");
        return;
    }
    Guest guest(ctx);
    if (g_text == 0) g_text = guest(0x803826BCu, kRoom, kStrings + 19, 0);
    if (g_text == 0) return;
    g_active = true;
    g_answered = false;
    PortUpdate::Begin();
    g_since = Clock::now();
    OpenWaiting(guest, screen, Searching, SearchingText());
}

// The front end's step of its WiiConnect24 part, once per game step.
extern "C" void Prime3_UpdateStep(CpuContext* ctx, uint32_t screen) {
    if (!g_active) return;
    using PortUpdate::State;
    const uint32_t window = Memory::Read32(screen + kWindow), purpose = window != 0 ? Memory::Read32(screen + kPurpose) : 0;
    const double seconds = std::chrono::duration<double>(Clock::now() - g_since).count();
    const State state = PortUpdate::Get().state;
    Guest guest(ctx);
    if (purpose == Searching) {
        if (PortUpdate::Busy() && seconds < 15) return; // longer: play on without it
        if (seconds < 1) return; // long enough to read
        const bool offer = !PortUpdate::Busy() && state == State::Offer;
        if (!offer) PortUpdate::Stop();
        Close(guest, screen);
        if (offer) OpenQuestion(guest, screen, OfferText()); else End();
    } else if (purpose == Loading) {
        if (PortUpdate::Busy()) {
            const int percent = std::clamp(static_cast<int>(PortUpdate::Get().part * 100), 0, 99);
            if (percent != g_percent) SetText(guest, screen, LoadingText(g_percent = percent));
            return;
        }
        Close(guest, screen);
        OpenMessage(guest, screen, state == State::Done ? DoneText() : FailedText());
    } else if (purpose == 0) { // the game closed the window: the question was answered, or the message read
        if (!g_answered) return End();
        g_answered = false;
        if (!g_yes) { std::printf("[update] not now\n"); return End(); }
        PortUpdate::Accept();
        OpenWaiting(guest, screen, Loading, LoadingText(g_percent = 0));
    } else if (purpose != Offer && purpose != Message) End(); // a window of the game's own
}

// Before the game deals with a window the player is done with: what was chosen.
extern "C" void Prime3_UpdateAnswer(CpuContext* ctx, uint32_t screen) {
    const uint32_t window = Memory::Read32(screen + kWindow);
    if (!g_active || window == 0 || Memory::Read32(screen + kPurpose) != Offer) return;
    Guest guest(ctx);
    if (guest.Method(window, 172) == 0) return;
    g_answered = true;
    g_yes = Memory::Read8(window + 400) != 0 && Memory::Read32(window + 396) == 0;
}

// 0x803CDBD4, a text by its name. Table: +4 number of texts, +8 of names, +20 names (name, number), +28 texts.
extern "C" void Prime3_UpdateText(uint32_t table, uint32_t name) {
    if (g_text == 0 || Memory::Read8(name) != 'W' || Memory::Read8(name + 10) != 'O' || !Is(name, "WiiConnectOptionText")) return;
    const uint32_t texts = Memory::Read32(table + 4), names = Memory::Read32(table + 8), list = Memory::Read32(table + 20);
    for (uint32_t i = 0; i < names; ++i) {
        if (!Is(Memory::Read32(list + 8 * i), "WiiConnectOptionText")) continue;
        const uint32_t number = Memory::Read32(list + 8 * i + 4);
        if (number >= texts) return;
        const uint32_t place = Memory::Read32(table + 28) + 4 * number, now = Memory::Read32(place);
        if (g_active && now != g_text) { g_place = place; g_former = now; Memory::Write32(place, g_text); }
        else if (!g_active && now == g_text && place == g_place) Memory::Write32(place, g_former); // the option's own question again
        return;
    }
}
#else // the PC build has no updates
extern "C" void Prime3_UpdateAsk(CpuContext*, uint32_t) {}
extern "C" void Prime3_UpdateStep(CpuContext*, uint32_t) {}
extern "C" void Prime3_UpdateAnswer(CpuContext*, uint32_t) {}
extern "C" void Prime3_UpdateText(uint32_t, uint32_t) {}
#endif
