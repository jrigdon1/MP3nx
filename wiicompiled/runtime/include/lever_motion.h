#pragma once
// Motion for Metroid Prime 3.
//   Tilt     the console in handheld mode, a Pro Controller: top edge away = push, towards the player = pull,
//            right side down = twist right. Only while Samus has her hand on something; how the player holds the
//            controller at that moment counts as level. (Reader)
//   Remote   a right Joy-Con held like a Wii Remote: the game gets its movement as it is, all the time. (Hand)
// Readings are in g in the controller's own frame: x to its right, y to its top (a Joy-Con's top end), z out of its
// face; at rest they point the way gravity pulls (lying face up: 0, 0, -1), so a movement shows up reversed.
// No dependencies, so that it can be tested on its own (switch/lever_test.cpp).
#include <algorithm>
#include <cmath>

namespace LeverMotion {

enum class Kind { None, Tilt, Remote };

struct Reading {
    Kind kind = Kind::None;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float spin = 0.0f;                       // how fast it turns, about any axis, in turns per second
    float wx = 0.0f, wy = 0.0f, wz = 0.0f;   // the same turning about each axis, turns per second
    bool nunchuk = false;                    // the left Joy-Con's reading follows
    float nx = 0.0f, ny = 0.0f, nz = 0.0f;
};

struct Output {
    float push = 0.0f;  // +1 push, -1 pull, 0 neither
    float twist = 0.0f; // -1 left .. +1 right
};

class Reader {
public:
    // sensitivity: 1 normal, 2 needs half the movement.
    Output Update(const Reading& r, bool hand, float dt, float sensitivity) {
        if (r.kind != Kind::Tilt) hand = false;
        if (!hand || r.kind != m_kind) {
            *this = Reader{};
            m_kind = hand ? r.kind : Kind::None;
            if (m_kind == Kind::None) return {};
        }
        const float length = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
        if (!std::isfinite(length) || length < 0.05f || length > 16.0f) return m_out;

        // Gravity is what stays after smoothing.
        const float smooth = m_time <= 0.0f ? 1.0f : 1.0f - std::exp(-dt / 0.05f);
        m_gx += (r.x - m_gx) * smooth;
        m_gy += (r.y - m_gy) * smooth;
        m_gz += (r.z - m_gz) * smooth;
        m_time += dt;
        const float g = std::max(std::sqrt(m_gx * m_gx + m_gy * m_gy + m_gz * m_gz), 0.05f);

        // Sideways works both flat (right edge down) and upright (turned like a wheel). Forward and back cannot
        // be told once the controller stands on its side.
        const float side = std::asin(std::clamp(m_gx / g, -1.0f, 1.0f));
        if (std::hypot(m_gy, m_gz) > 0.4f * g) m_pitch = std::atan2(-m_gy, -m_gz); // 0 flat, a quarter turn upright
        if (m_time < kSettle) {
            m_side0 = side;
            m_pitch0 = m_pitch;
            return {};
        }
        const float forward = -Turn(m_pitch - m_pitch0) * sensitivity;
        // On or off, like a key: the game wants a thrust, not a slow drift.
        const float on = 18.0f * kDegree, off = 10.0f * kDegree;
        if (m_out.push == 0.0f ? std::fabs(forward) > on : forward * m_out.push < off)
            m_out.push = std::fabs(forward) > on ? std::copysign(1.0f, forward) : 0.0f;
        m_out.twist = Ramp((side - m_side0) * sensitivity, 12.0f * kDegree, 35.0f * kDegree);
        return m_out;
    }

private:
    static constexpr float kDegree = 3.14159265f / 180.0f;
    static constexpr float kSettle = 0.25f; // seconds after the hand comes out that count as level
    static float Turn(float a) { return std::remainder(a, 2.0f * 3.14159265f); }
    static float Ramp(float a, float from, float to) {
        return std::copysign(std::clamp((std::fabs(a) - from) / (to - from), 0.0f, 1.0f), a);
    }
    Kind m_kind = Kind::None;
    float m_gx = 0.0f, m_gy = 0.0f, m_gz = 0.0f, m_time = 0.0f;
    float m_side0 = 0.0f, m_pitch0 = 0.0f, m_pitch = 0.0f;
    Output m_out;
};

// Aiming with a right Joy-Con: how fast it turns to the right and upwards as the player sees it, however it is held.
class Aim {
public:
    struct Output { float right = 0.0f, up = 0.0f; }; // radians per second

    Output Update(const Reading& r, float dt) {
        const float length = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
        if (r.kind != Kind::Remote || !std::isfinite(length) || length < 0.05f || dt <= 0.0f) {
            m_started = false;
            return {};
        }
        constexpr float kTurn = 6.2831853f;
        const float w[3] = {r.wx * kTurn * m_sign, r.wy * kTurn * m_sign, r.wz * kTurn * m_sign};
        const float a[3] = {r.x, r.y, r.z};
        if (!m_started) std::copy(a, a + 3, m_g);
        // Gravity turns the other way round in the Joy-Con's frame: g' = g x w. The sensor corrects it slowly, so a flick
        // does not tilt it. How well the two agree also tells whether the sensor counts its turns the way assumed here.
        const float d[3] = {m_g[1] * w[2] - m_g[2] * w[1], m_g[2] * w[0] - m_g[0] * w[2], m_g[0] * w[1] - m_g[1] * w[0]};
        if (m_started && std::fabs(length - 1.0f) < 0.15f && r.spin > 0.05f) {
            for (int i = 0; i < 3; ++i) m_agree += (a[i] - m_last[i]) * d[i] * m_sign;
            m_agree = std::clamp(m_agree, -1.0f, 1.0f);
            if (m_agree * m_sign < -0.02f) m_sign = -m_sign;
        }
        std::copy(a, a + 3, m_last);
        const float pull = m_started ? 1.0f - std::exp(-dt * (std::fabs(length - 1.0f) < 0.15f ? 3.0f : 0.3f)) : 1.0f;
        m_started = true;
        for (int i = 0; i < 3; ++i) m_g[i] += d[i] * dt;
        for (int i = 0; i < 3; ++i) m_g[i] += (a[i] - m_g[i]) * pull;
        const float g = std::max(std::sqrt(m_g[0] * m_g[0] + m_g[1] * m_g[1] + m_g[2] * m_g[2]), 0.05f);
        const float u[3] = {-m_g[0] / g, -m_g[1] / g, -m_g[2] / g};
        // The level axis to the right of where it points (its y axis): y x u. Standing on its end it has none; then its own x.
        float rx = u[2], rz = -u[0];
        const float flat = std::hypot(rx, rz);
        if (flat > 0.1f) { rx /= flat; rz /= flat; } else { rx = 1.0f; rz = 0.0f; }
        Output o{-(w[0] * u[0] + w[1] * u[1] + w[2] * u[2]), w[0] * rx + w[2] * rz};
        // An unsteady hand and the sensor's rest value: nothing below ~1 degree a second, all of it from ~4.
        const float speed = std::hypot(o.right, o.up), keep = std::clamp((speed - 0.017f) / 0.053f, 0.0f, 1.0f);
        o.right *= keep;
        o.up *= keep;
        return o;
    }
    float Sign() const { return m_sign; }

private:
    bool m_started = false;
    float m_g[3] = {}, m_last[3] = {}, m_agree = 0.0f, m_sign = 1.0f;
};

// A right Joy-Con as the Wii Remote. The accelerometer goes to the game unchanged, which is all a flick or a shake needs.
// The remote's camera also shows how far it is turned and how near it is to the screen; there is no sensor bar here, so
// both are worked out from the same readings.
class Hand {
public:
    struct Output {
        float accel[3] = {0.0f, 0.0f, 1.0f}; // x to the left, y to the front, z up, in g
        float roll = 0.0f;                   // right side down is positive, radians
        float depth = 0.0f;                  // -1 pulled back .. +1 pushed towards the screen
    };

    // hand: Samus holds something. Otherwise the pointer matters, and the hold of the Joy-Con is taken out of the
    // readings: a remote lying a little on its side would move the sensor bar out of its own view.
    Output Update(const Reading& r, bool hand, float dt, float sensitivity) {
        const float length = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
        if (!std::isfinite(length) || length < 0.001f || length > 16.0f) return m_out;
        // Gravity: quick while the Joy-Con turns, slow while it only moves, so that a thrust is not taken for a tilt.
        // m_calm: after turning it has to settle first.
        m_calm = r.spin > 0.1f ? 0.0f : m_calm + dt;
        const float rate = std::min(m_calm < 0.15f ? 16.0f : 0.5f + 30.0f * std::max(r.spin - 0.02f, 0.0f), 16.0f);
        const float smooth = m_started ? 1.0f - std::exp(-dt * rate) : 1.0f;
        m_started = true;
        m_gx += (r.x - m_gx) * smooth;
        m_gy += (r.y - m_gy) * smooth;
        m_gz += (r.z - m_gz) * smooth;
        const float g = std::max(std::sqrt(m_gx * m_gx + m_gy * m_gy + m_gz * m_gz), 0.05f);
        // The turn about its length; gravity does not show it when the Joy-Con stands on its end.
        if (std::hypot(m_gx, m_gz) > 0.3f * g) m_wrist = std::atan2(m_gx, -m_gz);

        // Movement towards the screen, level with the floor: along the Joy-Con when it points there, out of its back
        // when it is held upright.
        const float bx = std::sin(m_wrist), bz = -std::cos(m_wrist);
        const float up = std::atan2(-m_gy, m_gx * bx + m_gz * bz);
        const float back = (r.x - m_gx) * bx + (r.z - m_gz) * bz;
        float away = -((r.y - m_gy) * std::cos(up) + back * std::sin(up)) * 9.81f; // m/s2
        away -= std::clamp(away, -1.0f, 1.0f); // an unsteady hand
        if (!hand) {
            m_speed = m_place = m_still = 0.0f;
        } else {
            m_speed = (m_speed + away * dt) * std::exp(-dt / 1.2f);
            m_still = away == 0.0f ? m_still + dt : 0.0f;
            if (m_still > 0.08f) m_speed *= std::exp(-dt / 0.03f); // the hand has stopped
            m_place = std::clamp((m_place + m_speed * dt * sensitivity / kReach) * std::exp(-dt / 6.0f), -1.0f, 1.0f);
        }
        m_grip += ((hand ? 1.0f : 0.0f) - m_grip) * (1.0f - std::exp(-dt / 0.08f));
        if (m_grip > 0.99f) m_grip = 1.0f;
        if (m_grip < 0.01f) m_grip = 0.0f;

        // Turned back by the part of the roll that is not shown.
        const float hidden = m_wrist * (1.0f - m_grip), c = std::cos(hidden), s = std::sin(hidden);
        const float x = r.x * c + r.z * s, z = r.z * c - r.x * s;
        m_out.accel[0] = x;
        m_out.accel[1] = -r.y;
        m_out.accel[2] = -z;
        m_out.roll = m_wrist * m_grip;
        m_out.depth = m_place;
        return m_out;
    }

private:
    static constexpr float kReach = 0.16f; // metres for the full way
    bool m_started = false;
    float m_gx = 0.0f, m_gy = 0.0f, m_gz = 0.0f, m_wrist = 0.0f;
    float m_speed = 0.0f, m_place = 0.0f, m_still = 0.0f, m_grip = 0.0f, m_calm = 1.0f;
    Output m_out;
};

} // namespace LeverMotion
