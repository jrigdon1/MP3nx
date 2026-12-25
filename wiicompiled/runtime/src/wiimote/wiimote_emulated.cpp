#include "wiimote_emulated.h"

#include "audio_backend.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Wiimote::Emulated {
namespace Detail {

constexpr uint8_t kReportStatus = 0x20;
constexpr uint8_t kReportReadReply = 0x21;
constexpr uint8_t kReportAck = 0x22;

constexpr uint8_t kErrorNone = 0;
constexpr uint8_t kErrorNoRegister = 7; // read or write of a register block that is not there
constexpr uint8_t kErrorBadAddress = 8; // EEPROM address past the end

constexpr uint8_t kRegSpeaker = 0xA2;
constexpr uint8_t kRegExtension = 0xA4;
constexpr uint8_t kRegCamera = 0xB0;

constexpr uint8_t kExtKey = 0x40;
constexpr uint8_t kExtEncryption = 0xF0;
constexpr uint8_t kExtIdentifier = 0xFA;
constexpr uint8_t kEncryptionOn = 0xAA;
constexpr uint8_t kEncryptionOff = 0x55;
constexpr uint8_t kCameraMode = 0x33;

// Accelerometers: 10-bit samples, zero g at 0x200. The calibration below says one g is 0x1A (remote) and
// 0x33 (Nunchuk) counts above zero in the 8-bit form, so 104 and 204 in 10-bit units.
constexpr int kAccelZero = 0x200;
constexpr int kRemoteG = 0x1A * 4;
constexpr int kNunchukG = 0x33 * 4;

constexpr int kCameraWidth = 1024;
constexpr int kCameraHeight = 768;

constexpr float kShakePeriodUs = 120000.0f;

size_t DataReportSize(uint8_t id) {
    switch (id) {
    case 0x30: return 3;
    case 0x31: return 6;
    case 0x32: return 11;
    case 0x33: return 18;
    case 0x34: case 0x35: case 0x36: case 0x37: case 0x3D: return 22;
    default: return 0;
    }
}

struct Layout {
    bool buttons = true;
    bool accel = false;
    size_t irOffset = 0, irLength = 0;
    size_t extOffset = 0, extLength = 0;
};

Layout LayoutFor(uint8_t id) {
    Layout l;
    switch (id) {
    case 0x31: l.accel = true; break;
    case 0x32: l.extOffset = 3; l.extLength = 8; break;
    case 0x33: l.accel = true; l.irOffset = 6; l.irLength = 12; break;
    case 0x34: l.extOffset = 3; l.extLength = 19; break;
    case 0x35: l.accel = true; l.extOffset = 6; l.extLength = 16; break;
    case 0x36: l.irOffset = 3; l.irLength = 10; l.extOffset = 13; l.extLength = 9; break;
    case 0x37: l.accel = true; l.irOffset = 6; l.irLength = 10; l.extOffset = 16; l.extLength = 6; break;
    case 0x3D: l.buttons = false; l.extOffset = 1; l.extLength = 21; break;
    default: break;
    }
    return l;
}

int Clamp10(float value) {
    return std::clamp(static_cast<int>(std::lround(value)), 0, 0x3FF);
}

float Swing(uint64_t nowUs) {
    return std::sin(static_cast<float>(nowUs % static_cast<uint64_t>(kShakePeriodUs)) / kShakePeriodUs *
                    6.2831853f);
}

} // namespace Detail

using namespace Detail;

Remote::Remote(bool nunchuk) : m_hasNunchuk(nunchuk) {
    Reset();
}

void Remote::Reset() {
    m_rumble = false;
    m_leds = 0;
    m_mode = 0x30;
    m_continuous = false;
    m_irEnable1 = m_irEnable2 = false;
    m_speakerEnabled = false;
    m_extEncrypted = false;
    m_extTables.reset();
    m_replies.clear();
    m_lastData.clear();
    m_sentData = false;
    m_lastDataUs = 0;
    m_lastButtons = 0;

    m_eeprom.fill(0);
    // Accelerometer calibration at 0x16 and its copy at 0x20: zero g, one g, then volume/motor and the sum.
    const uint8_t accel[9] = {0x80, 0x80, 0x80, 0x00, 0x80 + 0x1A, 0x80 + 0x1A, 0x80 + 0x1A, 0x00, 0x40};
    uint8_t sum = 0x55;
    for (uint8_t b : accel) sum = static_cast<uint8_t>(sum + b);
    for (uint32_t base : {0x16u, 0x20u}) {
        std::memcpy(&m_eeprom[base], accel, sizeof(accel));
        m_eeprom[base + 9] = sum;
    }

    m_extRegs.fill(0);
    if (m_hasNunchuk) {
        // Zero g, one g, then the stick's max / min / centre per axis, then two checksums.
        const uint8_t cal[14] = {0x80, 0x80, 0x80, 0x00, 0x80 + 0x33, 0x80 + 0x33, 0x80 + 0x33, 0x00,
                                 0xE0, 0x20, 0x80, 0xE0, 0x20, 0x80};
        uint8_t s = 0;
        for (uint8_t b : cal) s = static_cast<uint8_t>(s + b);
        for (uint32_t base : {0x20u, 0x30u}) { // calibration and its copy
            std::memcpy(&m_extRegs[base], cal, sizeof(cal));
            m_extRegs[base + 14] = static_cast<uint8_t>(s + 0x55);
            m_extRegs[base + 15] = static_cast<uint8_t>(s + 0xAA);
        }
        const uint8_t id[6] = {0x00, 0x00, 0xA4, 0x20, 0x00, 0x00};
        std::memcpy(&m_extRegs[kExtIdentifier], id, sizeof(id));
    }
    m_irRegs.fill(0);
    m_speakerRegs.fill(0);
}

void Remote::QueueAck(uint8_t reportId, uint8_t error) {
    m_replies.push_back({kReportAck, static_cast<uint8_t>(m_lastButtons >> 8), static_cast<uint8_t>(m_lastButtons),
                         reportId, error});
}

void Remote::QueueStatus() {
    uint8_t flags = static_cast<uint8_t>(m_leds << 4);
    if (m_hasNunchuk) flags |= 0x02;
    if (m_speakerEnabled) flags |= 0x04;
    if (m_irEnable1) flags |= 0x08;
    m_replies.push_back({kReportStatus, static_cast<uint8_t>(m_lastButtons >> 8), static_cast<uint8_t>(m_lastButtons),
                         flags, 0x00, 0x00, 0xC0});
}

void Remote::HandleOutput(const uint8_t* report, size_t size) {
    if (report == nullptr || size < 2) return;
    const uint8_t id = report[0];
    const uint8_t flags = report[1];
    m_rumble = (flags & 0x01) != 0;
    const bool ack = (flags & 0x02) != 0;
    const bool enable = (flags & 0x04) != 0;
    switch (id) {
    case 0x10:
        break;
    case 0x11:
        m_leds = flags >> 4;
        if (ack) QueueAck(id, kErrorNone);
        break;
    case 0x12:
        if (size < 3) return;
        m_continuous = enable;
        m_mode = report[2];
        m_sentData = false;
        if (ack) QueueAck(id, kErrorNone);
        break;
    case 0x13:
        m_irEnable1 = enable;
        if (ack) QueueAck(id, kErrorNone);
        break;
    case 0x14:
        m_speakerEnabled = enable;
        if (ack) QueueAck(id, kErrorNone);
        break;
    case 0x15:
        QueueStatus();
        break;
    case 0x16:
        HandleWrite(report, size);
        break;
    case 0x17:
        HandleRead(report, size);
        break;
    case 0x18:
        // Speaker data: the length in bytes sits in the top five bits of the flags byte.
        if (size > 2) HandleSpeakerData(report + 2, std::min<size_t>({static_cast<size_t>(flags >> 3), 20, size - 2}));
        break;
    case 0x19:
        m_speakerMuted = enable;
        if (ack) QueueAck(id, kErrorNone);
        break;
    case 0x1A:
        m_irEnable2 = enable;
        if (ack) QueueAck(id, kErrorNone);
        break;
    default:
        break;
    }
}

uint8_t* Remote::RegisterBlock(uint32_t address) {
    switch ((address >> 16) & 0xFE) {
    case kRegSpeaker: return m_speakerRegs.data();
    case kRegExtension: return m_hasNunchuk ? m_extRegs.data() : nullptr;
    case kRegCamera: return m_irRegs.data();
    default: return nullptr;
    }
}

// The remote's speaker plays what the game streams to it. Register 0x02 selects the format (0x40 = signed 8-bit
// PCM, otherwise Yamaha 4-bit ADPCM, high nibble first), 0x03-0x04 hold a little-endian clock divider (0x07D0 =
// 3000 Hz ADPCM) and 0x05 the volume. The decoded samples go to the host as a separate mono stream. Prime 3 keeps
// the speaker muted and streams encoded silence (0x08) whenever it has nothing to play there.
void Remote::HandleSpeakerData(const uint8_t* data, size_t length) {
    if (!m_speakerEnabled || m_speakerMuted || data == nullptr || length == 0) return;
    const bool pcm8 = m_speakerRegs[0x02] == 0x40;
    const uint32_t divider = static_cast<uint32_t>(m_speakerRegs[0x03]) | (static_cast<uint32_t>(m_speakerRegs[0x04]) << 8);
    uint32_t rate = divider != 0 ? (pcm8 ? 12000000u : 6000000u) / divider : 0;
    if (rate < 1000 || rate > 48000) rate = pcm8 ? 6000 : 3000;
    const float volume = std::clamp(m_speakerRegs[0x05] / (pcm8 ? 255.0f : 64.0f), 0.0f, 1.0f);

    int16_t samples[40];
    size_t count = 0;
    auto put = [&](int32_t value) {
        samples[count++] = static_cast<int16_t>(std::clamp(static_cast<int32_t>(value * volume), -32768, 32767));
    };
    if (pcm8) {
        for (size_t i = 0; i < length; ++i) put(static_cast<int8_t>(data[i]) * 256);
    } else {
        static constexpr int32_t kStepScale[8] = {230, 230, 230, 230, 307, 409, 512, 614};
        auto decode = [&](uint8_t nibble) {
            const int32_t magnitude = ((nibble & 7) * 2 + 1) * m_adpcmStep / 8;
            m_adpcmPredictor = std::clamp(m_adpcmPredictor + ((nibble & 8) ? -magnitude : magnitude), -32768, 32767);
            m_adpcmStep = std::clamp(m_adpcmStep * kStepScale[nibble & 7] / 256, 127, 24576);
            put(m_adpcmPredictor);
        };
        for (size_t i = 0; i < length; ++i) {
            decode(static_cast<uint8_t>(data[i] >> 4));
            decode(static_cast<uint8_t>(data[i] & 0x0F));
        }
    }
    AudioBackend::Instance().PushSpeakerSamples(samples, count, rate);
}

void Remote::HandleWrite(const uint8_t* report, size_t size) {
    if (size < 6) return;
    const bool registers = (report[1] & 0x04) != 0;
    const uint32_t address = (report[2] << 16) | (report[3] << 8) | report[4];
    const size_t length = std::min<size_t>({report[5], 16, size - 6});
    const uint8_t* data = report + 6;
    if (!registers) {
        if ((address & 0xFFFF) + length > m_eeprom.size()) {
            QueueAck(0x16, kErrorBadAddress);
            return;
        }
        std::memcpy(&m_eeprom[address & 0xFFFF], data, length);
        QueueAck(0x16, kErrorNone);
        return;
    }
    uint8_t* block = RegisterBlock(address);
    if (block == nullptr) {
        QueueAck(0x16, kErrorNoRegister);
        return;
    }
    if (block == m_speakerRegs.data()) {
        // The SDK writes the speaker configuration before each sound; start its ADPCM stream afresh.
        m_adpcmPredictor = 0;
        m_adpcmStep = 127;
    }
    bool keyTouched = false;
    for (size_t i = 0; i < length; ++i) {
        const size_t reg = ((address & 0xFF) + i) & 0xFF;
        block[reg] = data[i];
        if (block == m_extRegs.data()) {
            if (reg >= kExtKey && reg < kExtKey + 16) keyTouched = true;
            if (reg == kExtEncryption) {
                if (data[i] == kEncryptionOn) m_extEncrypted = true;
                if (data[i] == kEncryptionOff) {
                    m_extEncrypted = false;
                    m_extTables.reset();
                }
            }
        }
    }
    if (keyTouched) {
        // A key write turns the extension's encryption on (0x55 at 0xF0 turns it off again). The SDK's old
        // init writes a single 0x00 to 0x40, leaving the whole key zero: that key is outside the first-party
        // schedule FromKey knows, and the Nunchuk answers it with a fixed 0x17 subtract/XOR on every byte.
        std::array<uint8_t, 16> key{};
        std::memcpy(key.data(), &m_extRegs[kExtKey], key.size());
        m_extEncrypted = true;
        m_extTables = ExtCrypto::FromKey(key);
        if (!m_extTables && std::all_of(key.begin(), key.end(), [](uint8_t b) { return b == 0; })) {
            ExtCrypto::Tables zero;
            zero.ft.fill(0x17);
            zero.sb.fill(0x17);
            m_extTables = zero;
        }
    }
    QueueAck(0x16, kErrorNone);
}

void Remote::HandleRead(const uint8_t* report, size_t size) {
    if (size < 7) return;
    const bool registers = (report[1] & 0x04) != 0;
    const uint32_t address = (report[2] << 16) | (report[3] << 8) | report[4];
    const size_t total = static_cast<size_t>((report[5] << 8) | report[6]);
    const auto reply = [&](uint32_t at, const uint8_t* data, size_t n, uint8_t error) {
        std::vector<uint8_t> out(22, 0);
        out[0] = kReportReadReply;
        out[1] = static_cast<uint8_t>(m_lastButtons >> 8);
        out[2] = static_cast<uint8_t>(m_lastButtons);
        out[3] = static_cast<uint8_t>(((n == 0 ? 0 : n - 1) << 4) | error);
        out[4] = static_cast<uint8_t>(at >> 8);
        out[5] = static_cast<uint8_t>(at);
        if (data != nullptr) std::memcpy(&out[6], data, n);
        m_replies.push_back(std::move(out));
    };
    uint8_t* block = registers ? RegisterBlock(address) : nullptr;
    if (registers && block == nullptr) {
        reply(address, nullptr, 0, kErrorNoRegister);
        return;
    }
    for (size_t done = 0; done < total; done += 16) {
        const size_t n = std::min<size_t>(16, total - done);
        const uint32_t at = address + static_cast<uint32_t>(done);
        std::array<uint8_t, 16> chunk{};
        if (!registers) {
            if ((at & 0xFFFF) + n > m_eeprom.size()) {
                reply(at, nullptr, 0, kErrorBadAddress);
                return;
            }
            std::memcpy(chunk.data(), &m_eeprom[at & 0xFFFF], n);
        } else {
            for (size_t i = 0; i < n; ++i) chunk[i] = block[(at + i) & 0xFF];
            if (block == m_extRegs.data() && m_extEncrypted && m_extTables) {
                m_extTables->Encrypt(chunk.data(), at & 0xFF, n);
            }
        }
        reply(at, chunk.data(), n, kErrorNone);
    }
}

void Remote::WriteAccel(const Controls& controls, uint64_t nowUs, std::vector<uint8_t>& out) const {
    // Pointing at the screen: gravity along +Z when level. Twisted to the right, the remote's left side (+X) comes
    // up and takes over the pull. A shake swings Y and Z by three g.
    float x = kAccelZero + std::sin(controls.roll) * kRemoteG;
    float y = kAccelZero;
    float z = kAccelZero + std::cos(controls.roll) * kRemoteG;
    if (controls.realAccel) {
        x = kAccelZero + controls.remoteAccel[0] * kRemoteG;
        y = kAccelZero + controls.remoteAccel[1] * kRemoteG;
        z = kAccelZero + controls.remoteAccel[2] * kRemoteG;
    }
    if (controls.shakeRemote) {
        const float s = Swing(nowUs) * 3.0f * kRemoteG;
        y += s;
        z += s;
    }
    // Pushing towards the screen accelerates along the remote's pointing axis (+Y).
    if (!controls.realAccel) y += std::clamp(controls.forwardAccelG, -3.0f, 3.0f) * kRemoteG;
    const int ax = Clamp10(x), ay = Clamp10(y), az = Clamp10(z);
    out[1] = static_cast<uint8_t>(out[1] | ((ax & 0x3) << 5));
    out[2] = static_cast<uint8_t>(out[2] | (((ay >> 1) & 1) << 5) | (((az >> 1) & 1) << 6));
    out[3] = static_cast<uint8_t>(ax >> 2);
    out[4] = static_cast<uint8_t>(ay >> 2);
    out[5] = static_cast<uint8_t>(az >> 2);
}

void Remote::WriteIr(const Controls& controls, uint8_t* dst, size_t length) const {
    std::fill(dst, dst + length, 0xFF);
    if (!IrEnabled() || m_irRegs[kCameraMode] == 0 || !controls.pointerValid) return;

    // Two sensor-bar dots. Turning the remote right moves the bar left in the camera's view; turning it down
    // moves the bar up, which is towards larger y in the camera's report (y grows upwards there). The first
    // Prime 3 boot showed the pointer inverted vertically with the opposite sign.
    const float cx = kCameraWidth / 2.0f - std::clamp(controls.pointerX, -1.0f, 1.0f) * pointer.rangeX;
    const float cy = kCameraHeight / 2.0f + std::clamp(controls.pointerY, -1.0f, 1.0f) * pointer.rangeY;
    struct Dot {
        int x, y;
        bool valid;
    };
    // A remote closer to the bar sees the dots further apart: Prime 3 reads that distance for pushing
    // buttons and pulling levers.
    const float spacing = pointer.dotSpacing * std::pow(1.6f, std::clamp(controls.pointerZ, -1.0f, 1.0f));
    const float cosRoll = std::cos(controls.roll), sinRoll = std::sin(controls.roll);
    Dot dots[2];
    for (int i = 0; i < 2; ++i) {
        // Twisting the remote turns the whole view the other way about the camera's centre.
        const float dx = cx + (i == 0 ? -0.5f : 0.5f) * spacing - kCameraWidth / 2.0f;
        const float dy = cy - kCameraHeight / 2.0f;
        const int x = static_cast<int>(std::lround(kCameraWidth / 2.0f + dx * cosRoll - dy * sinRoll));
        const int y = static_cast<int>(std::lround(kCameraHeight / 2.0f + dx * sinRoll + dy * cosRoll));
        dots[i] = {x, y, x >= 0 && x < kCameraWidth && y >= 0 && y < kCameraHeight};
    }

    if (length >= 12) {
        // Extended: three bytes per dot, four dots.
        for (int i = 0; i < 2; ++i) {
            if (!dots[i].valid) continue;
            uint8_t* p = dst + i * 3;
            p[0] = static_cast<uint8_t>(dots[i].x);
            p[1] = static_cast<uint8_t>(dots[i].y);
            p[2] = static_cast<uint8_t>(((dots[i].y >> 8) & 3) << 6 | ((dots[i].x >> 8) & 3) << 4 |
                                        (pointer.dotSize & 0x0F));
        }
    } else if (length >= 10) {
        // Basic: two dots in five bytes per pair; a missing dot reads 0x3FF on both axes.
        const int x1 = dots[0].valid ? dots[0].x : 0x3FF, y1 = dots[0].valid ? dots[0].y : 0x3FF;
        const int x2 = dots[1].valid ? dots[1].x : 0x3FF, y2 = dots[1].valid ? dots[1].y : 0x3FF;
        dst[0] = static_cast<uint8_t>(x1);
        dst[1] = static_cast<uint8_t>(y1);
        dst[2] = static_cast<uint8_t>(((y1 >> 8) & 3) << 6 | ((x1 >> 8) & 3) << 4 | ((y2 >> 8) & 3) << 2 |
                                      ((x2 >> 8) & 3));
        dst[3] = static_cast<uint8_t>(x2);
        dst[4] = static_cast<uint8_t>(y2);
    }
}

void Remote::WriteExtension(const Controls& controls, uint64_t nowUs, uint8_t* dst, size_t length) const {
    std::fill(dst, dst + length, 0x00);
    if (!m_hasNunchuk || length < 6) return;
    const auto stick = [](float v) {
        return static_cast<uint8_t>(std::clamp(0x80 + static_cast<int>(std::lround(std::clamp(v, -1.0f, 1.0f) * 0x60)),
                                               0, 0xFF));
    };
    float x = kAccelZero, y = kAccelZero, z = kAccelZero + kNunchukG;
    if (controls.realAccel) {
        x = kAccelZero + controls.nunchukAccel[0] * kNunchukG;
        y = kAccelZero + controls.nunchukAccel[1] * kNunchukG;
        z = kAccelZero + controls.nunchukAccel[2] * kNunchukG;
    }
    if (controls.shakeNunchuk) {
        const float s = Swing(nowUs) * 3.0f * kNunchukG;
        y += s;
        z -= s;
    }
    y += controls.nunchukThrow * kNunchukG;
    z -= controls.nunchukThrow * kNunchukG;
    const int ax = Clamp10(x), ay = Clamp10(y), az = Clamp10(z);
    dst[0] = stick(controls.stickX);
    dst[1] = stick(controls.stickY);
    dst[2] = static_cast<uint8_t>(ax >> 2);
    dst[3] = static_cast<uint8_t>(ay >> 2);
    dst[4] = static_cast<uint8_t>(az >> 2);
    // C and Z are active low; the accelerometer's low bits follow.
    dst[5] = static_cast<uint8_t>((controls.z ? 0 : 0x01) | (controls.c ? 0 : 0x02) | (ax & 3) << 2 |
                                  (ay & 3) << 4 | (az & 3) << 6);
    if (m_extEncrypted && m_extTables) {
        m_extTables->Encrypt(dst, 0, length);
    }
}

void Remote::BuildData(const Controls& controls, uint64_t nowUs, std::vector<uint8_t>& out) const {
    uint8_t id = m_mode;
    size_t size = DataReportSize(id);
    if (size == 0) {
        id = 0x30; // a mode this remote does not offer (interleaved full IR): buttons only
        size = 3;
    }
    const Layout layout = LayoutFor(id);
    out.assign(size, 0);
    out[0] = id;
    if (layout.buttons) {
        out[1] = static_cast<uint8_t>(m_lastButtons >> 8);
        out[2] = static_cast<uint8_t>(m_lastButtons);
    }
    if (layout.accel) WriteAccel(controls, nowUs, out);
    if (layout.irLength) WriteIr(controls, out.data() + layout.irOffset, layout.irLength);
    if (layout.extLength) WriteExtension(controls, nowUs, out.data() + layout.extOffset, layout.extLength);
}

bool Remote::NextInput(uint64_t nowUs, const Controls& controls, std::vector<uint8_t>& out) {
    m_lastButtons = controls.buttons & Button::Mask;
    if (!m_replies.empty()) {
        out = std::move(m_replies.front());
        m_replies.pop_front();
        return true;
    }
    std::vector<uint8_t> data;
    BuildData(controls, nowUs, data);
    const bool due = m_continuous ? (!m_sentData || nowUs - m_lastDataUs >= periodUs)
                                  : (!m_sentData || data != m_lastData);
    if (!due) return false;
    m_lastData = data;
    m_lastDataUs = nowUs;
    m_sentData = true;
    out = std::move(data);
    return true;
}

} // namespace Wiimote::Emulated
