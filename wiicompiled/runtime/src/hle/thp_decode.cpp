// The games' THPVideoDecode(file, y, u, v, work) done by thp_fast.cpp; scripts/patch_shards.py calls this at its start.
// perf.cfg `fast_movies 0` (PC: PRIME_THP=0): the translated decoder. PC test: PRIME_THP=2 runs both and compares.
#include "thp_fast.h"
#include "gx_guest_write.h"
#include "memory.h"
#include "ppc_runtime.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#if defined(__SWITCH__)
extern "C" int kartpad_opt(const char* key, int fallback);
#endif

namespace {
int Mode() {
#if defined(__SWITCH__)
    static const int mode = kartpad_opt("fast_movies", 1) != 0;
#else
    static const int mode = [] { const char* v = std::getenv("PRIME_THP"); return v ? std::atoi(v) : 1; }();
#endif
    return mode;
}
size_t Room(uint32_t addr) { // bytes from there to the end of its memory
    if (addr >= Memory::kMem1CachedBase && addr < Memory::kMem1CachedBase + Memory::kMem1Size) return Memory::kMem1CachedBase + Memory::kMem1Size - addr;
    if (addr >= Memory::kMem2CachedBase && addr < Memory::kMem2CachedEnd) return Memory::kMem2CachedEnd - addr;
    return 0;
}
using Clock = std::chrono::steady_clock;
struct { Clock::time_point start; uint32_t pictures = 0, refused = 0; double spent = 0, longest = 0; } g_stat;
void Count(double ms, bool done) {
    const auto now = Clock::now();
    if (g_stat.pictures == 0 || now - g_stat.start > std::chrono::seconds(60)) { g_stat = {}; g_stat.start = now; }
    ++g_stat.pictures;
    g_stat.refused += !done;
    g_stat.spent += ms;
    if (ms > g_stat.longest) g_stat.longest = ms;
    if (g_stat.pictures < 600) return;
    std::fprintf(stderr, "[film] 600 pictures in %.1f s, decoding %.2f ms each, longest %.1f, %u left to the game\n",
                 std::chrono::duration<double>(now - g_stat.start).count(), g_stat.spent / g_stat.pictures, g_stat.longest, g_stat.refused);
    g_stat = {};
}
bool Decode(const uint32_t* r) {
    uint32_t w = 0, h = 0;
    const uint32_t yAddr = r[4], uAddr = r[5], vAddr = r[6];
    const size_t limit = Room(r[3]);
    constexpr size_t kMost = 640 * 480; // the largest picture there is on the disc
    if (limit < 4096 || Room(yAddr) < kMost || Room(uAddr) < kMost / 4 || Room(vAddr) < kMost / 4) return false;
    const auto start = Clock::now();
    const bool done = ThpFastDecode(Memory::GetPointer(r[3]), limit, Memory::GetPointer(yAddr), Memory::GetPointer(uAddr), Memory::GetPointer(vAddr), &w, &h);
    if (done) {
        GxGuestWrite::NotifyWrite(yAddr, w * h);
        GxGuestWrite::NotifyWrite(uAddr, w * h / 4);
        GxGuestWrite::NotifyWrite(vAddr, w * h / 4);
    }
    Count(std::chrono::duration<double, std::milli>(Clock::now() - start).count(), done);
    return done;
}
} // namespace

extern "C" bool Film_Decode(CpuContext* ctx, uint32_t self) {
    static bool inside = false;
    const int mode = Mode();
    if (mode == 0 || inside) return false;
    const uint32_t r[8] = {0, 0, 0, ctx->gpr[3], ctx->gpr[4], ctx->gpr[5], ctx->gpr[6], 0};
    const bool done = Decode(r);
#if !defined(__SWITCH__)
    static const int late = [] { const char* v = std::getenv("PRIME_THP_LATE"); return v ? std::atoi(v) : 0; }(); // test: ms more per picture
    for (const auto end = Clock::now() + std::chrono::milliseconds(late); Clock::now() < end;) {}
    if (mode == 2 && done) {
        const uint8_t* f = Memory::GetPointer(r[3]);
        size_t at = 2;
        while (!(f[at] == 0xFF && f[at + 1] == 0xC0)) at += 2 + (f[at + 2] << 8 | f[at + 3]);
        const size_t size = static_cast<size_t>(f[at + 5] << 8 | f[at + 6]) * (f[at + 7] << 8 | f[at + 8]);
        std::vector<uint8_t> mine;
        for (int i = 0; i < 3; ++i) { const uint8_t* p = Memory::GetPointer(r[4 + i]); mine.insert(mine.end(), p, p + (i ? size / 4 : size)); }
        inside = true;
        const auto start = Clock::now();
        InvokeIndirectCpu(self, ctx);
        static double theirs = 0;
        theirs += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        inside = false;
        static uint32_t pictures = 0, unequal = 0, worst = 0;
        static uint64_t differing = 0;
        size_t k = 0, n = 0;
        for (int i = 0; i < 3; ++i) {
            const uint8_t* p = Memory::GetPointer(r[4 + i]);
            for (size_t j = 0; j < (i ? size / 4 : size); ++j, ++k) if (p[j] != mine[k]) { ++n; worst = std::max<uint32_t>(worst, std::abs(p[j] - mine[k])); }
        }
        differing += n;
        unequal += n != 0;
        if (++pictures % 300 == 0) std::fprintf(stderr, "[film] compared %u pictures: %u differ, %.4f%% of the points, by at most %u; the game's decoder %.2f ms each, result %d\n",
            pictures, unequal, 100.0 * differing / (1.5 * size * pictures), worst, theirs / pictures, static_cast<int>(ctx->gpr[3]));
        return true;
    }
#endif
    if (done) ctx->gpr[3] = 0;
    return done;
}

// ---- The films' own sound. ----
// The player keeps the decoded sound of at most three pictures: 50 ms where a film has 60 pictures a second. At a steady 30 two game
// steps run at once and then nothing for 33 ms, so it ran dry several times a second in Prime 2's opening; the player then puts
// silence and goes on with the next place of its ring: a click each time (console, build 6). Two things here:
// Film_Step, at the start of the player's step: takes away the mark (flag 8) that shows a picture one step longer for the fields of an
// interlaced television (as fe_movie_natives.cpp does in the menu); it made the film 2-4% slower than its sound.
// Film_Mix, in place of the player's mixing: starts with 75 ms in hand, never goes past what has been decoded, follows the film's
// pace by at most 0.8% and fades where it runs dry all the same. perf.cfg `film_sound 0` (PC: PRIME_FILM_SOUND=0): the game's own.
// Player: +0x90 places in the ring, +0x98 the ring (0x14 bytes: +4 samples, +8 how many, +0xC how many played), +0xE4 sounds decoded so
// far, +0xEC place being played (-1: not begun), +0x120 flags, +0x12C volume, +0x130 fade.
namespace {
bool SoundOn() {
#if defined(__SWITCH__)
    static const bool on = kartpad_opt("film_sound", 1) != 0;
#else
    static const bool on = [] { const char* v = std::getenv("PRIME_FILM_SOUND"); return !v || v[0] != '0'; }();
#endif
    return on;
}
constexpr int kReserve = 2400; // samples, 75 ms: one picture that comes late takes 33 ms of it
struct FilmSound {
    uint32_t player = 0, decoded = 0, blocks = 0, dry = 0, held = 0, steps = 0;
    bool playing = false;
    double level = kReserve, phase = 0;
    int a[2] = {}, b[2] = {}, fade = 0, least = 1 << 30, most = 0;
};
FilmSound g_sound;
void ReportSound() {
    if (g_sound.blocks > 200)
        std::fprintf(stderr, "[film] sound: %.1f s, ran dry %u times, %.0f to %.0f ms in hand; %u of %u steps held a picture (%s)\n", g_sound.blocks * 0.005,
                     g_sound.dry, g_sound.least / 32.0, g_sound.most / 32.0, g_sound.held, g_sound.steps, SoundOn() ? "taken away" : "left");
}
} // namespace

extern "C" void Film_Step(uint32_t player, double seconds) {
#if !defined(__SWITCH__)
    if (static int once = std::getenv("PRIME_FILM_STACK") ? 1 : 0; once) { once = 0;
        for (uint32_t sp = GetPersistentCpuContext().gpr[1], i = 0; i < 24 && sp >= 0x80000000u; ++i, sp = Memory::Read32(sp)) std::fprintf(stderr, "[stack] %08X\n", Memory::Read32(sp + 4)); }
    static std::FILE* const trace = [] { const char* f = std::getenv("PRIME_FILM_TRACE"); return f ? std::fopen(f, "w") : nullptr; }(); // test: every step
    if (trace) std::fprintf(trace, "%.3f %.6f waiting %d decoded %u shown %d read %08X loaded %d\n",
        std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count(), seconds, (int)Memory::Read32(player + 0xF0), Memory::Read32(player + 0xE4),
        (int)Memory::Read32(player + 0xDC), Memory::Read32(player + 0xA4), (int)Memory::Read32(player + 0xD4));
#endif
    const uint8_t flags = Memory::Read8(player + 0x120);
    if (player == g_sound.player) { ++g_sound.steps; g_sound.held += (flags & 8) != 0; }
    if ((flags & 8) && SoundOn()) Memory::Write8(player + 0x120, flags & ~8);
}

// mute, volume: distances below r13; table: the game's volume curve
extern "C" bool Film_Mix(CpuContext* ctx, uint32_t mute, uint32_t volume, uint32_t table) {
    const uint32_t player = ctx->gpr[3], out = ctx->gpr[4], in = ctx->gpr[5], count = ctx->gpr[6], r13 = ctx->gpr[13];
    const uint32_t places = Memory::Read32(player + 0x90), ring = Memory::Read32(player + 0x98), decoded = Memory::Read32(player + 0xE4);
    int32_t at = static_cast<int32_t>(Memory::Read32(player + 0xEC));
    if (at < 0 || places == 0 || places > 64 || static_cast<uint32_t>(at) >= places || count == 0 || count > 4096) return false; // the game copies its other sound
    if (player != g_sound.player || decoded < g_sound.decoded) { ReportSound(); g_sound = {}; g_sound.player = player; }
    FilmSound& s = g_sound;
    s.decoded = decoded;
    ++s.blocks;
    int have = 0;
    for (uint32_t i = at; i != decoded % places; i = (i + 1) % places)
        have += static_cast<int>(Memory::Read32(ring + i * 0x14 + 8) - Memory::Read32(ring + i * 0x14 + 0xC));
    if (s.playing) { s.least = std::min(s.least, have); s.most = std::max(s.most, have); }
    if (!SoundOn()) return false; // only counted

    int gain = 0;
    if (static_cast<int32_t>(Memory::Read32(r13 - mute)) > 0) {
        Memory::Write32(player + 0x130, 0);
    } else {
        const uint32_t bits = Memory::Read32(player + 0x130);
        float fade;
        std::memcpy(&fade, &bits, 4);
        const int v = static_cast<int>(127.0f * (fade * (Memory::Read8(player + 0x12C) / 127.0f) * (Memory::Read8(r13 - volume) / 100.0f)));
        gain = Memory::Read16(table + 2 * std::clamp(v, 0, 127));
    }
    if (!s.playing && have >= kReserve) { s.playing = true; s.level = have; s.phase = 0; s.fade = 0; s.a[0] = s.a[1] = s.b[0] = s.b[1] = 0; }
    const uint8_t* other = in ? Memory::GetPointer(in) : nullptr;
    uint8_t* to = Memory::GetPointer(out);
    s.level += (have - s.level) * 0.005; // over about a second
    const double rate = 1.0 + std::clamp((s.level - kReserve) / 534.0 * 0.005, -0.008, 0.008);
    const int usable = s.playing ? static_cast<int>((have - 1) / rate) : 0; // how far it lasts
    const bool dry = s.playing && usable < static_cast<int>(count);
    auto next = [&](int* v) {
        const uint32_t e = ring + at * 0x14, done = Memory::Read32(e + 0xC), addr = Memory::Read32(e + 4) + done * 4;
        v[0] = static_cast<int16_t>(Memory::Read16(addr)); v[1] = static_cast<int16_t>(Memory::Read16(addr + 2));
        Memory::Write32(e + 0xC, done + 1);
        if (done + 1 >= Memory::Read32(e + 8)) at = (at + 1) % static_cast<int32_t>(places);
    };
    int left = have;
    for (int i = 0; i < static_cast<int>(count); ++i) {
        int v[2] = {};
        if (s.playing && (!dry || i < usable)) {
            for (s.phase += rate; s.phase >= 1.0 && left > 0; s.phase -= 1.0, --left) { s.a[0] = s.b[0]; s.a[1] = s.b[1]; next(s.b); }
            if (s.fade < 128) ++s.fade;
            const double f = s.fade / 128.0 * (dry ? static_cast<double>(usable - i) / usable : 1.0);
            for (int c = 0; c < 2; ++c) v[c] = static_cast<int>((s.a[c] + (s.b[c] - s.a[c]) * s.phase) * f);
        }
        for (int c = 0; c < 2; ++c, to += 2) {
            int x = (gain * v[c]) >> 15;
            if (other) { x += static_cast<int16_t>(other[0] << 8 | other[1]); other += 2; }
            x = std::clamp(x, -32768, 32767);
            to[0] = static_cast<uint8_t>(x >> 8); to[1] = static_cast<uint8_t>(x);
        }
    }
    if (dry) { s.playing = false; ++s.dry; }
    Memory::Write32(player + 0xEC, static_cast<uint32_t>(at));
    if (s.blocks % 6000 == 0) ReportSound();
    return true;
}

// ---- Two game steps for every picture at a steady 30 (Prime 1 and 2). ----
// The game measures the time since its last picture and runs a step for every 1/60 s of it, but takes more than 35 ms for a hitch and
// then runs a single step and forgets the rest. A picture at 30 is 33.3 ms, so the clock's small unevenness gave 1, 2 or 3 steps in
// turn and lost 2-3% of the time: uneven motion, and films slower than their sound (Prime 2's crackling opening). Here the screen's
// refreshes since the last picture are counted instead; three or more are left to the game's own rule. perf.cfg `even_steps 0`
// (PC: PRIME_EVEN_STEPS=0): as before. Called by scripts/patch_shards.py where the time has been measured; rest: the time kept over.
uint32_t VI_HLE_RetraceCount();
extern "C" double Game_StepTime(double seconds, uint32_t rest) {
#if defined(__SWITCH__)
    static const bool on = kartpad_opt("even_steps", 1) != 0;
#else
    static const bool on = [] { const char* v = std::getenv("PRIME_EVEN_STEPS"); return !v || v[0] != '0'; }();
#endif
    static uint32_t last = VI_HLE_RetraceCount(), pictures = 0, one = 0, two = 0, over = 0;
    const uint32_t now = VI_HLE_RetraceCount(), n = now - last;
    last = now;
    one += n == 1; two += n == 2; over += n <= 2 && seconds > 0.035;
    if (++pictures == 1800) {
        std::fprintf(stderr, "[steps] 1800 pictures: %u of one refresh, %u of two, %u of others; %u the game would have taken for hitches (%s)\n",
                     one, two, 1800 - one - two, over, on ? "evened" : "left");
        pictures = one = two = over = 0;
    }
    if (!on || (n != 1 && n != 2)) return seconds;
    Memory::Write32(rest, 0);
    return n == 2 ? static_cast<double>(1.0f / 30.0f) : static_cast<double>(1.0f / 60.0f);
}
