// mii_beards <out>: one bald, bearded Mii with every Wii beard (and with/without moustache), then the red-ish hair colours: to pick replacements by eye
#include "../wiicompiled/runtime/include/mii_convert.h"
#include <cstdio>
#include <functional>
int main(int, char** a) {
    using MiiConvert::CharInfo; std::vector<CharInfo> v; int n = 0;
    const auto add = [&](std::function<void(CharInfo&)> f) { CharInfo m{}; ++n; for (int i = 0; i < 16; ++i) m.id[i] = uint8_t(n * 41 + i); m.name[0] = 'A' + n; m.height = m.build = 64; m.hair = 30; m.eye = 5; m.eyeColor = 11; m.eyeSize = 4; m.eyeRotate = 4; m.eyeX = 2; m.eyeY = 12; m.brow = 6; m.browSize = 4; m.browRotate = 6; m.browX = 2; m.browY = 10; m.nose = 1; m.noseSize = 4; m.noseY = 9; m.mouth = 23; m.mouthColor = 19; m.mouthSize = 4; m.mouthY = 13; m.mustacheSize = 4; m.mustacheY = 10; m.glassesColor = 8; m.browColor = m.beardColor = m.hairColor = 2; f(m); v.push_back(m); };
    // the user's kind of face (log of build 57): full beard joined to a moustache
    add([](CharInfo& m) { m.eye = 43; m.eyeColor = 13; m.brow = 12; m.browColor = m.beardColor = m.hairColor = 20; m.beard = 5; }); // as in the user's log
    add([](CharInfo& m) { m.browColor = m.beardColor = m.hairColor = 1; m.beard = 5; });
    const auto f = MiiConvert::Database(v.data(), int(v.size())); FILE* o = std::fopen(a[1], "wb"); std::fwrite(f.data(), 1, f.size(), o); std::fclose(o); std::printf("%zu\n", v.size());
}
