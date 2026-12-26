// mii_test <out>: made-up Switch Miis, among them ones with parts and colours the Wii does not have and with every value at its highest, as RFL_DB.dat
#include "../wiicompiled/runtime/include/mii_convert.h"
#include <cstdio>
int main(int, char** a) {
    using MiiConvert::CharInfo; std::vector<CharInfo> v;
    const auto add = [&](int n, auto f) { CharInfo m{}; for (int i = 0; i < 16; ++i) m.id[i] = uint8_t(n * 37 + i); const char* s = "Mii"; for (int i = 0; i < 3; ++i) m.name[i] = s[i]; m.height = m.build = 64; m.hair = 33; m.hairColor = 1; m.eye = 2; m.eyeColor = 8; m.eyeSize = 4; m.eyeRotate = 4; m.eyeX = 2; m.eyeY = 12; m.brow = 6; m.browColor = 1; m.browSize = 4; m.browRotate = 6; m.browX = 2; m.browY = 10; m.nose = 1; m.noseSize = 4; m.noseY = 9; m.mouth = 23; m.mouthColor = 19; m.mouthSize = 4; m.mouthY = 13; m.mustacheSize = 4; m.mustacheY = 10; m.glassesSize = 4; m.glassesY = 10; m.moleSize = 4; m.moleX = 2; m.moleY = 20; m.glassesColor = 8; m.beardColor = 1; f(m); v.push_back(m); };
    add(1, [](CharInfo&) {});
    add(2, [](CharInfo& m) { m.girl = 1; m.hair = 12; m.eye = 4; m.brow = 0; m.browRotate = 6; m.eyeRotate = 3; m.eyeColor = 12; m.hairColor = 6; m.browColor = 6; });
    add(3, [](CharInfo& m) { m.hair = 120; m.eye = 58; m.mouth = 34; m.nose = 16; m.hairColor = 60; m.browColor = 60; m.skin = 8; m.glasses = 15; m.glassesColor = 15; m.beard = 5; m.mustache = 5; });
    add(4, [](CharInfo& m) { for (uint8_t* p = &m.face; p <= &m.moleY; ++p) *p = 255; m.girl = 1; });
    add(5, [](CharInfo& m) { m.glasses = 1; m.glassesColor = 14; m.mole = 1; m.hairColor = 8; m.browColor = 8; m.skin = 4; m.hair = 40; });
    const auto f = MiiConvert::Database(v.data(), int(v.size())); FILE* o = std::fopen(a[1], "wb"); std::fwrite(f.data(), 1, f.size(), o); std::fclose(o); std::printf("%zu Miis, %zu bytes\n", v.size(), f.size());
}
