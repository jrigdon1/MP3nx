#pragma once

// An emulated Wii Remote with a Nunchuk, for games whose core controls are the pointer and the Nunchuk
// (Metroid Prime 3) when no real remote is passed through. It speaks the remote's HID protocol to the game's
// own WPAD stack over the emulated Bluetooth controller, like a physical remote would:
//   - output reports: rumble, LEDs, data reporting mode, IR camera enable, speaker enable/mute and speaker data (played on the host),
//     status request, memory/register write and read;
//   - EEPROM with accelerometer calibration, extension registers (Nunchuk identifier, calibration, the
//     first-party encryption when the game turns it on), IR camera registers (the mode decides the IR format);
//   - data reports 0x30..0x37 and 0x3D built from a Controls snapshot: buttons, accelerometer (held level and
//     pointing at the screen; "shake" adds a swing), two sensor-bar dots placed from the pointer, Nunchuk stick,
//     C, Z and its own shake.
// The core has no host dependencies: Controls come from wiimote_emulated_host.cpp (gamepad, keyboard, mouse).

#include "wiimote_ext_crypto.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace Wiimote::Emulated {

// Core button bits as the remote reports them (first byte << 8 | second byte).
namespace Button {
inline constexpr uint16_t Left = 0x0100;
inline constexpr uint16_t Right = 0x0200;
inline constexpr uint16_t Down = 0x0400;
inline constexpr uint16_t Up = 0x0800;
inline constexpr uint16_t Plus = 0x1000;
inline constexpr uint16_t Two = 0x0001;
inline constexpr uint16_t One = 0x0002;
inline constexpr uint16_t B = 0x0004;
inline constexpr uint16_t A = 0x0008;
inline constexpr uint16_t Minus = 0x0010;
inline constexpr uint16_t Home = 0x0080;
inline constexpr uint16_t Mask = 0x1F9F;
} // namespace Button

struct Controls {
    uint16_t buttons = 0;           // Button:: bits
    bool pointerValid = true;       // false: the remote points away from the screen (no dots)
    float pointerX = 0.0f;          // -1 left edge .. +1 right edge
    float pointerY = 0.0f;          // -1 top edge .. +1 bottom edge
    bool shakeRemote = false;
    float pointerZ = 0.0f;          // -1 pulled back .. 0 rest .. +1 pushed towards the screen (IR dot spacing)
    float forwardAccelG = 0.0f;     // acceleration towards the screen while pushing/pulling, in g
    float roll = 0.0f;              // twist about the pointing axis, radians, clockwise (to the right) is positive
    float stickX = 0.0f;            // Nunchuk stick, -1..+1, up is +1
    float stickY = 0.0f;
    bool c = false;
    bool z = false;
    bool shakeNunchuk = false;
    float nunchukThrow = 0.0f; // g: the Nunchuk thrown forward (+) or pulled back (-), added to its rest
    // What the accelerometers read, in g, where the host has real ones (the Switch's Joy-Cons); otherwise they are made
    // up from the values above. Axes of the Wii Remote: x to its left, y to its front, z up; level and at rest 0, 0, 1.
    bool realAccel = false;
    float remoteAccel[3] = {0.0f, 0.0f, 1.0f};
    float nunchukAccel[3] = {0.0f, 0.0f, 1.0f};
};

// How the pointer maps onto the IR camera (1024 x 768). Tunable until checked against a real boot.
struct PointerParams {
    float dotSpacing = 220.0f;      // distance between the two sensor-bar dots, camera pixels
    float rangeX = 400.0f;          // camera pixels from the centre at pointerX = +-1
    float rangeY = 300.0f;          // camera pixels from the centre at pointerY = +-1
    uint8_t dotSize = 3;            // extended-mode blob size
};

class Remote {
public:
    explicit Remote(bool nunchuk = true);

    // Back to power-on state; called when the game's link goes down.
    void Reset();

    // An output report from the game (report id first, no HID header).
    void HandleOutput(const uint8_t* report, size_t size);

    // The next input report for the game, if one is due at `nowUs`: replies and acknowledgements first,
    // then a data report (every periodUs in continuous mode, else when the data changed).
    bool NextInput(uint64_t nowUs, const Controls& controls, std::vector<uint8_t>& out);

    bool Rumble() const { return m_rumble; }
    uint8_t Leds() const { return m_leds; }
    uint8_t ReportMode() const { return m_mode; }
    bool IrEnabled() const { return m_irEnable1 && m_irEnable2; }
    bool ExtensionEncrypted() const { return m_extEncrypted; }

    PointerParams pointer;
    uint64_t periodUs = 5000;       // continuous reporting rate (200 Hz, like Dolphin's emulated remote)

private:
    void QueueAck(uint8_t reportId, uint8_t error);
    void QueueStatus();
    void HandleWrite(const uint8_t* report, size_t size);
    void HandleRead(const uint8_t* report, size_t size);
    uint8_t* RegisterBlock(uint32_t address);
    void BuildData(const Controls& controls, uint64_t nowUs, std::vector<uint8_t>& out) const;
    void WriteAccel(const Controls& controls, uint64_t nowUs, std::vector<uint8_t>& out) const;
    void WriteIr(const Controls& controls, uint8_t* dst, size_t length) const;
    void WriteExtension(const Controls& controls, uint64_t nowUs, uint8_t* dst, size_t length) const;
    uint16_t CoreButtons() const { return m_lastButtons; }

    bool m_hasNunchuk;
    bool m_rumble = false;
    uint8_t m_leds = 0;
    uint8_t m_mode = 0x30;
    bool m_continuous = false;
    bool m_irEnable1 = false;
    bool m_irEnable2 = false;
    bool m_speakerEnabled = false;
    bool m_speakerMuted = false;
    // Yamaha 4-bit ADPCM decoder state for speaker data, reset whenever the game writes the speaker registers.
    int32_t m_adpcmPredictor = 0;
    int32_t m_adpcmStep = 127;
    void HandleSpeakerData(const uint8_t* data, size_t length);
    bool m_extEncrypted = false;
    std::optional<ExtCrypto::Tables> m_extTables;

    std::array<uint8_t, 0x1700> m_eeprom{};
    std::array<uint8_t, 0x100> m_extRegs{};
    std::array<uint8_t, 0x100> m_irRegs{};
    std::array<uint8_t, 0x100> m_speakerRegs{};

    std::deque<std::vector<uint8_t>> m_replies;
    std::vector<uint8_t> m_lastData;
    uint64_t m_lastDataUs = 0;
    bool m_sentData = false;
    uint16_t m_lastButtons = 0;
};

// Host side (wiimote_emulated_host.cpp).
// True when the emulated remote stands in for remote 1 ([controller] emulated_wii_remote).
bool Enabled();
// Samples the host's gamepad (aurora's port 1), keyboard and mouse. Emulation thread.
Controls SampleHost();
// Mirrors the game's rumble on the gamepad.
void SetHostRumble(bool on);

} // namespace Wiimote::Emulated
