// Feeds made-up accelerometer readings to lever_motion.h. Build: clang++ -std=c++20 -O2 switch/lever_test.cpp -o tmp/lever_test.exe
#include "../wiicompiled/runtime/include/lever_motion.h"
#include <cstdio>
#include <functional>
#include <random>
using namespace LeverMotion;
static int bad = 0;
static const float D = 3.14159265f / 180;
struct Seen { float push = 0, first = 0, twistMin = 0, twistMax = 0, lastTwist = 0, lastPush = 0; int changes = 0; float lowest = 0, highest = 0, accel[3] = {}; };
// pose(t) gives pitch (0 flat, 90 upright), side/wrist turn, thrust (g, away from the player); hand from t = 1
static Seen Run(Kind k, float seconds, float hz, std::function<void(float, float&, float&, float&)> pose, float noise = 0.02f) {
    Reader reader; std::mt19937 rng(7); std::normal_distribution<float> n(0, noise); Seen s; float last = 0;
    for (float t = 0; t < seconds; t += 1 / hz) {
        float p = 0, w = 0, a = 0; pose(t, p, w, a); p *= D; w *= D;
        Reading r{k};
        // gravity g and the direction "away" in the controller's frame, turned by w about its length
        float gx = 0, gy = -std::sin(p), gz = -std::cos(p), ax = 0, ay = std::cos(p), az = -std::sin(p);
        { float l = std::cos(w); gx = std::sin(w); gy *= l; gz *= l; }
        r.x = gx - a * ax + n(rng); r.y = gy - a * ay + n(rng); r.z = gz - a * az + n(rng);
        Output o = reader.Update(r, t >= 1, 1 / hz, 1);
        if (o.push != last) { ++s.changes; if (s.first == 0) s.first = o.push; last = o.push; }
        s.twistMin = std::min(s.twistMin, o.twist); s.twistMax = std::max(s.twistMax, o.twist); s.lastTwist = o.twist; s.lastPush = o.push;
    }
    return s;
}
static void Check(const char* what, bool ok, const Seen& s) {
    if (!ok) ++bad;
    std::printf("%-4s %-52s first push %+.0f, changes %d, end %+.2f, twist %+.2f..%+.2f end %+.2f\n", ok ? "ok" : "BAD", what, s.first, s.changes, s.lastPush, s.twistMin, s.twistMax, s.lastTwist);
}
// The same for a Joy-Con: lastPush is the depth, lastTwist the roll in radians.
static Seen RunHand(float seconds, float hz, std::function<void(float, float&, float&, float&)> pose, bool grip = true) {
    Hand hand; std::mt19937 rng(7); std::normal_distribution<float> n(0, .02f); Seen s; float op = 0, ow = 0;
    for (float t = 0; t < seconds; t += 1 / hz) {
        float p = 0, w = 0, a = 0; pose(t, p, w, a); p *= D; w *= D;
        if (t == 0) { op = p; ow = w; }
        float gx = 0, gy = -std::sin(p), gz = -std::cos(p), ax = 0, ay = std::cos(p), az = -std::sin(p);
        auto turn = [&](float& x, float& z) { float X = x * std::cos(w) - z * std::sin(w), Z = x * std::sin(w) + z * std::cos(w); x = X; z = Z; };
        turn(gx, gz); turn(ax, az);
        Reading r{Kind::Remote, gx - a * ax + n(rng), gy - a * ay + n(rng), gz - a * az + n(rng), std::hypot(p - op, w - ow) * hz / 6.2832f};
        op = p; ow = w;
        auto o = hand.Update(r, grip && t >= 1, 1 / hz, 1);
        s.lastPush = o.depth; s.lastTwist = o.roll; s.lowest = std::min(s.lowest, o.depth); s.highest = std::max(s.highest, o.depth);
        std::copy(o.accel, o.accel + 3, s.accel);
    }
    return s;
}
static float Ease(float t, float from, float len) { return 0.5f - 0.5f * std::cos(std::clamp((t - from) / len, 0.f, 1.f) * 3.14159265f); }
// a real thrust of `metres` in `len` seconds: speeds up, then brakes
static float Thrust(float t, float from, float len, float metres) { return t < from || t > from + len ? 0 : metres * 2 * 3.14159265f / (len * len) / 9.81f * std::sin((t - from) / len * 2 * 3.14159265f); }
int main() {
    for (float hz : {30.f, 60.f, 200.f}) {
        std::printf("-- %.0f readings a second\n", hz);
        for (float base : {15.f, 45.f, 80.f}) {
            std::printf("handheld, held at %.0f degrees\n", base);
            auto s = Run(Kind::Tilt, 6, hz, [&](float t, float& p, float& w, float&) { p = base + 4 * std::sin(t * 2); w = 4 * std::sin(t * 1.3f); });
            Check("small unsteady movements", s.changes == 0 && s.twistMin == 0 && s.twistMax == 0, s);
            s = Run(Kind::Tilt, 5, hz, [&](float t, float& p, float&, float&) { p = base - 28 * Ease(t, 2, .5f); });
            Check("top edge away: push", s.first == 1 && s.changes == 1 && s.lastPush == 1, s);
            s = Run(Kind::Tilt, 6, hz, [&](float t, float& p, float&, float&) { p = base + 28 * (Ease(t, 2, .5f) - Ease(t, 4, .5f)); });
            Check("top edge towards the player and back: pull", s.first == -1 && s.changes == 2 && s.lastPush == 0, s);
            s = Run(Kind::Tilt, 5, hz, [&](float t, float& p, float& w, float&) { p = base; w = 38 * Ease(t, 2, .5f); });
            Check("right side down: twist right, no push", s.twistMax > .99f && s.twistMin == 0 && s.changes == 0, s);
            s = Run(Kind::Tilt, 6, hz, [&](float t, float& p, float& w, float&) { p = base; w = -38 * (Ease(t, 2, .5f) - Ease(t, 4, .5f)); });
            Check("left side down and back: twist left, then level", s.twistMin < -.99f && s.twistMax == 0 && s.lastTwist == 0 && s.changes == 0, s);
        }
        for (float base : {0.f, 35.f, 60.f, 85.f}) {
            std::printf("Joy-Con, held at %.0f degrees\n", base);
            auto s = RunHand(6, hz, [&](float t, float& p, float& w, float& a) { p = base + 4 * std::sin(t * 2); w = 5 * std::sin(t * 1.3f); a = .04f * std::sin(t * 9); });
            Check("small unsteady movements", s.lowest > -.35f && s.highest < .35f, s);
            for (float len : {.25f, .4f}) for (float sign : {1.f, -1.f}) {
                s = RunHand(3, hz, [&](float t, float& p, float&, float& a) { p = base; a = sign * Thrust(t, 2, len, .18f); });
                Check(sign > 0 ? "thrust away: nearer" : "pulled back: further", sign * s.lastPush > .4f && (sign > 0 ? s.lowest > -.3f : s.highest < .3f), s);
            }
            if (base < 70) for (float sign : {1.f, -1.f}) {
                s = RunHand(5, hz, [&](float t, float& p, float& w, float&) { p = base; w = sign * 70 * Ease(t, 2, .4f); });
                Check(sign > 0 ? "wrist right" : "wrist left", std::fabs(s.lastTwist - sign * 70 * D) < .1f, s);
                s = RunHand(5, hz, [&](float t, float& p, float& w, float&) { p = base; w = sign * 40; }, false);
                Check("held on its side, no lever: level for the pointer", std::fabs(s.lastTwist) < .02f && std::fabs(s.accel[0]) < .1f && std::fabs(s.accel[1] - std::sin(base * D)) < .1f && std::fabs(s.accel[2] - std::cos(base * D)) < .1f, s);
            }
        }
    }
    std::printf("%d bad\n", bad);
    return bad != 0;
}
