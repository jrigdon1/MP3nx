#pragma once
// The Switch's Miis for a Wii game: turns the console's own records (libnx MiiCharInfo) into the Wii's RFL_DB.dat. No
// dependencies, so that it can be tested on the PC (switch/mii_test.cpp). Layout of the file read from Prime 3's 0x8054BAA0,
// the limits from its check 0x8054B4E0: a record outside them is left out by the game, so everything is clamped.
// The Switch has more hair, eyes, mouths, noses, beards, glasses and colours than the Wii. What the Wii does not have
// becomes a plain one of the same kind.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace MiiConvert {

struct CharInfo { // as MiiCharInfo, 0x58 bytes
    uint8_t id[16];
    uint16_t name[11];
    uint8_t font, color, girl, height, build, type, region;
    uint8_t face, skin, wrinkles, makeup, hair, hairColor, hairFlip;
    uint8_t eye, eyeColor, eyeSize, eyeAspect, eyeRotate, eyeX, eyeY;
    uint8_t brow, browColor, browSize, browAspect, browRotate, browX, browY;
    uint8_t nose, noseSize, noseY;
    uint8_t mouth, mouthColor, mouthSize, mouthAspect, mouthY;
    uint8_t beardColor, beard, mustache, mustacheSize, mustacheY;
    uint8_t glasses, glassesColor, glassesSize, glassesY;
    uint8_t mole, moleSize, moleX, moleY, unused;
};
static_assert(sizeof(CharInfo) == 0x58);

constexpr size_t kFileSize = 0x1F1E0, kRecord = 0x4A;
constexpr int kMost = 100;
constexpr char kMark[8] = {'N', 'X', '-', 'M', 'I', 'I', 'S', '1'}; // in unused bytes: the file is ours and may be replaced

struct Bits {
    std::vector<uint8_t>& out;
    uint32_t value = 0;
    int count = 0;
    void Put(uint32_t v, int width) {
        for (int i = width - 1; i >= 0; --i) {
            value = (value << 1) | ((v >> i) & 1u);
            if (++count == 8) { out.push_back(static_cast<uint8_t>(value)); value = 0; count = 0; }
        }
    }
};

inline uint32_t Kind(uint32_t v, uint32_t most, uint32_t plain) { return v <= most ? v : plain; }
inline uint32_t Limit(uint32_t v, uint32_t low, uint32_t high) { return std::clamp(v, low, high); }

// The Switch has one list of 100 colours for everything but the skin. These are the console's own tables for the older
// format of the 3DS and Wii U, whose hair, eye and glasses colours are the Wii's.
inline constexpr uint8_t kHairColor[100] = {0, 1, 2, 3, 4, 5, 6, 7, 0, 4, 3, 5, 4, 4, 6, 2, 0, 6, 4, 3, 2, 2, 7, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 4, 4, 4, 4, 4, 4, 4, 0, 0, 4, 4, 4, 4, 4, 4, 0, 0, 0, 4, 4, 4, 4, 4, 4, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 5, 7, 5, 7, 7, 7, 7, 7, 6, 7, 7, 7, 7, 7, 3, 7, 7, 7, 7, 7, 0, 4, 4, 4, 4};
inline constexpr uint8_t kEyeColor[100] = {0, 2, 2, 2, 1, 3, 2, 3, 0, 1, 2, 3, 4, 5, 2, 2, 4, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 4, 4, 4, 4, 4, 4, 4, 1, 0, 4, 4, 4, 4, 4, 4, 4, 0, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 3, 3, 3, 3, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1};
inline constexpr uint8_t kMouthColor[100] = {4, 4, 4, 4, 4, 4, 4, 3, 4, 4, 4, 4, 4, 4, 4, 1, 4, 4, 4, 0, 1, 2, 3, 4, 4, 2, 3, 3, 4, 4, 4, 4, 1, 4, 4, 2, 3, 3, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 4, 4, 4, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 3, 3, 3, 3, 4, 4, 4, 4, 3, 3, 3, 3, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 4, 3, 3, 3, 3, 3, 4, 0, 3, 3, 3, 3, 4, 3, 3, 3, 3};
inline constexpr uint8_t kGlassesColor[100] = {0, 1, 1, 1, 5, 1, 1, 4, 0, 5, 1, 1, 3, 5, 1, 2, 3, 4, 5, 4, 2, 2, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 5, 5, 5, 5, 5, 5, 0, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 1, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5};
inline constexpr uint8_t kGlasses[20] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 1, 3, 7, 7, 6, 7, 8, 7, 7};
inline uint32_t Hair(uint32_t c) { return kHairColor[std::min(c, 99u)]; }
inline uint32_t Eye(uint32_t c) { return kEyeColor[std::min(c, 99u)]; }
inline uint32_t Mouth(uint32_t c) { const uint32_t v = kMouthColor[std::min(c, 99u)]; return v <= 2 ? v : 0; } // 3 and 4 came later
inline uint32_t Glasses(uint32_t c) { return kGlassesColor[std::min(c, 99u)]; }

// The Wii has one list for wrinkles and make-up.
inline uint32_t Feature(uint32_t wrinkles, uint32_t makeup) {
    if (makeup == 1) return 1;
    if (makeup == 6) return 2;
    if (makeup == 9) return 3;
    if (makeup == 10) return 9;
    switch (wrinkles) {
    case 5: return 4;
    case 2: return 5;
    case 3: return 6;
    case 7: return 7;
    case 8: return 8;
    case 9: return 10;
    case 11: return 11;
    default: return 0;
    }
}

inline void Record(const CharInfo& m, std::vector<uint8_t>& out) {
    static constexpr uint8_t kSkin[10] = {0, 1, 2, 3, 4, 5, 0, 1, 5, 5};
    static constexpr uint8_t kFace[12] = {0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 3, 4};
    const bool girl = m.girl != 0;
    Bits b{out};
    const auto text = [&out](const uint16_t* s) {
        // The service gives the letters in the processor's order; its header says the other way round. Letters with nothing in
        // the lower byte but something in the upper one do not happen, so they tell.
        bool swapped = false;
        for (int i = 0; i < 10 && s[i] != 0; ++i) swapped |= (s[i] & 0xFF) == 0;
        bool end = false;
        for (int i = 0; i < 10; ++i) {
            uint16_t c = end ? 0 : s[i];
            end |= c == 0;
            if (swapped) c = static_cast<uint16_t>(c << 8 | c >> 8);
            out.push_back(static_cast<uint8_t>(c >> 8));
            out.push_back(static_cast<uint8_t>(c));
        }
    };
    b.Put(0, 1); b.Put(girl, 1); b.Put(0, 4); b.Put(0, 5); b.Put(Limit(m.color, 0, 11), 4); b.Put(0, 1);
    text(m.name);
    out.push_back(static_cast<uint8_t>(Limit(m.height, 0, 127)));
    out.push_back(static_cast<uint8_t>(Limit(m.build, 0, 127)));
    // The Wii knows a Mii by these two numbers, and a save slot keeps them: the same Mii gets the same ones every time.
    uint32_t id = 2166136261u;
    for (uint8_t v : m.id) id = (id ^ v) * 16777619u;
    b.Put(0x80000000u | (id & 0x1FFFFFFFu), 32);
    b.Put(0xECFF82D2u, 32);
    b.Put(kFace[Limit(m.face, 0, 11)], 3); b.Put(kSkin[Limit(m.skin, 0, 9)], 3); b.Put(Feature(m.wrinkles, m.makeup), 4); b.Put(0, 6);
    b.Put(Kind(m.hair, 71, girl ? 12 : 33), 7); b.Put(Hair(m.hairColor), 3); b.Put(m.hairFlip != 0, 1); b.Put(0, 5);
    b.Put(Kind(m.brow, 23, 0), 5); b.Put(0, 1); b.Put(Limit(m.browRotate, 0, 11), 4); b.Put(0, 6); b.Put(Hair(m.browColor), 3);
    b.Put(Limit(m.browSize, 0, 8), 4); b.Put(Limit(m.browY, 3, 18), 5); b.Put(Limit(m.browX, 0, 12), 4);
    b.Put(Kind(m.eye, 47, girl ? 4 : 2), 6); b.Put(0, 2); b.Put(Limit(m.eyeRotate, 0, 7), 3); b.Put(Limit(m.eyeY, 0, 18), 5);
    b.Put(Eye(m.eyeColor), 3); b.Put(0, 1); b.Put(Limit(m.eyeSize, 0, 7), 3); b.Put(Limit(m.eyeX, 0, 12), 4); b.Put(0, 5);
    b.Put(Kind(m.nose, 11, 1), 4); b.Put(Limit(m.noseSize, 0, 8), 4); b.Put(Limit(m.noseY, 0, 18), 5); b.Put(0, 3);
    b.Put(Kind(m.mouth, 23, 23), 5); b.Put(Mouth(m.mouthColor), 2); b.Put(Limit(m.mouthSize, 0, 8), 4); b.Put(Limit(m.mouthY, 0, 18), 5);
    b.Put(kGlasses[Limit(m.glasses, 0, 19)], 4); b.Put(Glasses(m.glassesColor), 3); b.Put(0, 1); b.Put(Limit(m.glassesSize, 0, 7), 3);
    b.Put(Limit(m.glassesY, 0, 20), 5);
    // The Switch's beards 4 and 5 are full ones, 5 closed round the mouth (picked by eye against a Mii with it): the Wii's
    // full beard, and its horseshoe moustache large and just over the mouth.
    const bool round = m.beard == 5 && m.mustache == 0;
    b.Put(round ? 3 : Kind(m.mustache, 3, 1), 2); b.Put(Kind(m.beard, 3, 3), 2); b.Put(Hair(m.beardColor), 3);
    b.Put(round ? 7 : Limit(m.mustacheSize, 0, 8), 4);
    b.Put(round ? Limit(m.mouthY >= 3 ? m.mouthY - 3u : 0u, 0, 16) : Limit(m.mustacheY, 0, 16), 5);
    b.Put(m.mole != 0, 1); b.Put(Limit(m.moleSize, 0, 8), 4); b.Put(Limit(m.moleY, 0, 30), 5); b.Put(Limit(m.moleX, 0, 16), 5); b.Put(0, 1);
    for (int i = 0; i < 20; ++i) out.push_back(0); // the creator's name
}

// The Wii has no bright red hair (20 on the Switch); its reddish brown, number 2, is the nearest. When nobody else needs that
// one, the file says so and the game's colour lists get the red in its place (Prime3_LookFrame).
constexpr size_t kRedAt = 0x1F1D0;
constexpr uint8_t kRed = 20;
constexpr uint32_t kRedColor = 0xC80E09FFu;
inline bool RedIsFree(const CharInfo* miis, int count) {
    bool wanted = false;
    for (int i = 0; i < count; ++i)
        for (uint8_t c : {miis[i].hairColor, miis[i].browColor, miis[i].beardColor}) {
            if (c == kRed) wanted = true;
            else if (Hair(c) == 2) return false;
        }
    return wanted;
}

inline std::vector<uint8_t> Database(const CharInfo* miis, int count) {
    std::vector<uint8_t> f;
    f.reserve(kFileSize);
    for (char c : {'R', 'N', 'O', 'D'}) f.push_back(static_cast<uint8_t>(c));
    for (int i = 0; i < std::min(count, kMost); ++i) Record(miis[i], f);
    f.resize(kFileSize);
    f[0x1CEC] = 0x80;
    std::memcpy(&f[0x1D00], "RNHD\xFF\xFF\xFF\xFF", 8);
    for (size_t i = 0; i < 10000; ++i) {
        uint8_t* e = &f[0x1D08 + 12 * i + 8];
        e[0] = e[2] = 0x7F;
        e[1] = e[3] = 0xFF;
    }
    std::memcpy(&f[0x1F1C8], kMark, sizeof kMark);
    f[kRedAt] = RedIsFree(miis, std::min(count, kMost)) ? 1 : 0;
    uint32_t crc = 0;
    for (size_t i = 0; i < kFileSize - 2; ++i) {
        crc ^= static_cast<uint32_t>(f[i]) << 8;
        for (int k = 0; k < 8; ++k) crc = (crc & 0x8000u) != 0 ? (crc << 1 ^ 0x1021u) & 0xFFFFu : crc << 1 & 0xFFFFu;
    }
    f[kFileSize - 2] = static_cast<uint8_t>(crc >> 8);
    f[kFileSize - 1] = static_cast<uint8_t>(crc);
    return f;
}

} // namespace MiiConvert
