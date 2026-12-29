#include "audio_backend.h"

#include "runtime_log.h"

#include <climits>
#include <chrono>
#include <cstdio>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>

#include <SDL3/SDL_init.h>

#if defined(__SWITCH__)
// Switch: SDL is built there with only its dummy driver, so nothing was heard. The streams are plain SDL audio
// streams (they still convert rate and channels), and one thread pulls 48 kHz stereo from them, mixes the game
// and the Wii Remote speaker, and hands it to the system's audio output (audout).
#include <switch.h>
#include <atomic>
#include <cstring>
#include <thread>

extern "C" int kartpad_opt(const char* key, int fallback);
extern "C" void prime_switch_audio_thread(const char* name);

namespace {
constexpr int kOutRate = 48000;
constexpr int kOutFrames = 960;  // 20 ms
constexpr int kOutBuffers = 7;  // 140 ms in the system's hands (100 ms ran dry after long frames, build 36)
constexpr size_t kOutBytes = kOutFrames * 2 * sizeof(int16_t);
constexpr size_t kOutAlloc = (kOutBytes + 0xFFF) & ~size_t(0xFFF);

std::mutex g_feedMutex;  // held while the feeder reads the streams, and to change them
SDL_AudioStream* g_main = nullptr;
SDL_AudioStream* g_speaker = nullptr;
std::thread g_feeder;
std::atomic<bool> g_feederStop{false};
bool g_audoutReady = false;
AudioOutBuffer g_outBuf[kOutBuffers];
void* g_outMem[kOutBuffers];

void Feed() {
    prime_switch_audio_thread("audio-out");
    std::vector<int16_t> extra(kOutFrames * 2);
    uint64_t underruns = 0, blocks = 0, dropouts = 0, held = 0;
    int peak = 0, lowest = INT32_MAX;
    bool primed = false;
    // Buffers the system has played wait here until there is sound for them. What the system still holds (up to 140 ms)
    // is the reserve for a slow picture: silence is queued only when that is nearly used up. It used to be queued the
    // moment a block was missing, so the reserve was delay and nothing else.
    constexpr int kKeepQueued = 2;
    AudioOutBuffer* idle[kOutBuffers];
    int idleCount = 0;
    for (int i = 0; i < kOutBuffers; ++i) audoutAppendAudioOutBuffer(&g_outBuf[i]);
    while (!g_feederStop.load()) {
        AudioOutBuffer* back = nullptr;
        u32 count = 0;
        if (idleCount == 0) {
            if (R_FAILED(audoutWaitPlayFinish(&back, &count, 100'000'000ull)) || !back || count == 0) continue;
        } else if (R_FAILED(audoutGetReleasedAudioOutBuffer(&back, &count)) || count == 0) {
            back = nullptr;
        }
        if (back != nullptr && idleCount < kOutBuffers) idle[idleCount++] = back;
        if (primed && kOutBuffers - idleCount > kKeepQueued) {
            bool enough;
            {
                std::lock_guard<std::mutex> lock(g_feedMutex);
                enough = g_main && SDL_GetAudioStreamAvailable(g_main) >= int(kOutBytes);
            }
            if (!enough) {
                ++held;
                svcSleepThread(3'000'000);
                continue;
            }
        }
        AudioOutBuffer* done = idle[0];
        for (int i = 1; i < idleCount; ++i) idle[i - 1] = idle[i];
        --idleCount;
        auto* out = static_cast<int16_t*>(done->buffer);
        int got = 0;
        {
            std::lock_guard<std::mutex> lock(g_feedMutex);
            // A cushion: after a shortfall, play silence until 80 ms is queued again, instead of a fragment and
            // silence every block (which sounded crunchy on the console).
            const int avail = g_main ? SDL_GetAudioStreamAvailable(g_main) : 0;
            if (primed) lowest = std::min(lowest, avail);
            if (!primed && avail >= 4 * int(kOutBytes)) primed = true;
            if (primed && g_main) got = std::max(0, SDL_GetAudioStreamData(g_main, out, int(kOutBytes)));
            if (got < int(kOutBytes) && primed) ++dropouts;
            if (got < int(kOutBytes)) primed = false;
            if (got < int(kOutBytes)) std::memset(reinterpret_cast<uint8_t*>(out) + got, 0, kOutBytes - got);
            if (g_speaker) {
                const int s = SDL_GetAudioStreamData(g_speaker, extra.data(), int(kOutBytes));
                for (int i = 0; i < s / int(sizeof(int16_t)); ++i)
                    out[i] = int16_t(std::clamp(int(out[i]) + int(extra[i]), -32768, 32767));
            }
        }
        if (g_main && got < int(kOutBytes)) ++underruns;
        for (int i = 0; i < kOutFrames * 2; i += 8) peak = std::max(peak, std::abs(int(out[i])));
        static uint64_t reported = 0;
        ++blocks;
        // Every 30 s, and every 5 s while there are new dropouts.
        if (blocks % 1500 == 0 || (blocks % 250 == 0 && dropouts != reported)) {
            reported = dropouts;
            RT_LOG(RT_TAG_AUDIO) << "[audio] switch output: " << underruns << " short blocks of " << blocks
                                 << ", loudest sample " << peak << " of 32767; " << dropouts
                                 << " dropouts, least queued " << (lowest == INT32_MAX ? -1 : lowest / int(kOutBytes / 20))
                                 << " ms, held back " << held << std::endl;
            peak = 0;
            lowest = INT32_MAX;
        }
        done->data_size = kOutBytes;
        audoutAppendAudioOutBuffer(done);
    }
}

bool StartOutput() {
    if (g_audoutReady) return true;
    if (kartpad_opt("sound", 1) == 0) {
        RT_LOG(RT_TAG_AUDIO) << "[audio] switch output off (perf.cfg sound 0)" << std::endl;
        return false;
    }
    Result rc = audoutInitialize();
    if (R_SUCCEEDED(rc)) rc = audoutStartAudioOut();
    if (R_FAILED(rc)) {
        RT_LOG(RT_TAG_AUDIO) << "[audio] switch output failed to start: 0x" << std::hex << rc << std::dec << std::endl;
        return false;
    }
    for (int i = 0; i < kOutBuffers; ++i) {
        g_outMem[i] = std::aligned_alloc(0x1000, kOutAlloc);
        std::memset(g_outMem[i], 0, kOutAlloc);
        g_outBuf[i] = {};
        g_outBuf[i].buffer = g_outMem[i];
        g_outBuf[i].buffer_size = kOutAlloc;
        g_outBuf[i].data_size = kOutBytes;
    }
    g_audoutReady = true;
    g_feederStop = false;
    g_feeder = std::thread(Feed);
    RT_LOG(RT_TAG_AUDIO) << "[audio] switch output started: " << audoutGetSampleRate() << " Hz, "
                         << audoutGetChannelCount() << " channels, " << kOutBuffers << " x 20 ms" << std::endl;
    return true;
}

void StopOutput() {
    if (!g_audoutReady) return;
    g_feederStop = true;
    if (g_feeder.joinable()) g_feeder.join();
    audoutStopAudioOut();
    audoutExit();
    for (auto* m : g_outMem) std::free(m);
    g_audoutReady = false;
}

SDL_AudioStream* OpenPlayback(const SDL_AudioSpec* spec, bool speaker) {
    if (!StartOutput()) return nullptr;
    const SDL_AudioSpec out{SDL_AUDIO_S16, 2, kOutRate};
    SDL_AudioStream* s = SDL_CreateAudioStream(spec, &out);
    if (s) {
        std::lock_guard<std::mutex> lock(g_feedMutex);
        (speaker ? g_speaker : g_main) = s;
    }
    return s;
}

void ClosePlayback(SDL_AudioStream* s) {
    {
        std::lock_guard<std::mutex> lock(g_feedMutex);
        if (g_main == s) g_main = nullptr;
        if (g_speaker == s) g_speaker = nullptr;
    }
    SDL_DestroyAudioStream(s);
}
} // namespace
#define RECOMP_OPEN_PLAYBACK(spec, speaker) OpenPlayback(spec, speaker)
#define RECOMP_CLOSE_PLAYBACK(s) ClosePlayback(s)
#define RECOMP_RESUME_PLAYBACK(s) true
#else
#define RECOMP_OPEN_PLAYBACK(spec, speaker) SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, spec, nullptr, nullptr)
#define RECOMP_CLOSE_PLAYBACK(s) SDL_DestroyAudioStream(s)
#define RECOMP_RESUME_PLAYBACK(s) SDL_ResumeAudioStreamDevice(s)
#endif

AudioBackend& AudioBackend::Instance() {
    static AudioBackend instance;
    return instance;
}

float AudioBackend::EffectiveGainLocked() const {
    return m_muted || m_silenced ? 0.0f : m_masterVolume;
}

void AudioBackend::ApplyGainLocked() {
    if (m_stream && !SDL_SetAudioStreamGain(m_stream, EffectiveGainLocked())) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_SetAudioStreamGain failed: " << SDL_GetError() << std::endl;
    }
    if (m_speakerStream) {
        SDL_SetAudioStreamGain(m_speakerStream, EffectiveGainLocked());
    }
}

bool AudioBackend::PushSpeakerSamples(const int16_t* samples, size_t sampleCount, uint32_t sampleRate) {
    if (!samples || sampleCount == 0 || sampleRate == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_audioSubsystemReady) {
        // The AI stream opens the audio subsystem; until then there is nowhere to play the speaker.
        return false;
    }
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = 1;
    spec.freq = static_cast<int>(sampleRate);
    if (!m_speakerStream) {
        m_speakerStream = RECOMP_OPEN_PLAYBACK(&spec, true);
        if (!m_speakerStream) {
            RT_LOG(RT_TAG_AUDIO) << "speaker stream: SDL_OpenAudioDeviceStream failed: " << SDL_GetError() << std::endl;
            return false;
        }
        SDL_SetAudioStreamGain(m_speakerStream, EffectiveGainLocked());
        (void)RECOMP_RESUME_PLAYBACK(m_speakerStream);
        m_speakerRate = sampleRate;
        RT_LOG(RT_TAG_AUDIO) << "Wii Remote speaker stream opened at " << sampleRate << " Hz" << std::endl;
    } else if (m_speakerRate != sampleRate) {
        SDL_SetAudioStreamFormat(m_speakerStream, &spec, nullptr);
        m_speakerRate = sampleRate;
    }
    // Keep at most a quarter of a second queued so the voice stays in step with the subtitles.
    const int queued = SDL_GetAudioStreamQueued(m_speakerStream);
    const int bytes = static_cast<int>(sampleCount * sizeof(int16_t));
    if (queued >= 0 && queued + bytes > static_cast<int>(sampleRate / 4 * sizeof(int16_t))) {
        return true;
    }
    return SDL_PutAudioStreamData(m_speakerStream, samples, bytes);
}

void AudioBackend::SetMasterVolume(float volume) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_masterVolume = std::clamp(volume, 0.0f, 1.0f);
    ApplyGainLocked();
}

void AudioBackend::SetMuted(bool muted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_muted = muted;
    ApplyGainLocked();
}

void AudioBackend::SetSilenced(bool silenced) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_silenced = silenced;
    ApplyGainLocked();
}

#if !defined(__SWITCH__)
// The PC's output: how often the sound card asked for more than was queued (each one is an audible gap), and how little was queued at the least.
static std::atomic<uint32_t> s_gaps{0}, s_asked{0};
static std::atomic<int> s_least{INT32_MAX};
static void SDLCALL CountGaps(void*, SDL_AudioStream* stream, int additional, int total) {
    (void)total;
    s_asked.fetch_add(1, std::memory_order_relaxed);
    if (additional > 0) s_gaps.fetch_add(1, std::memory_order_relaxed);
    const int queued = SDL_GetAudioStreamQueued(stream);
    if (queued < s_least.load(std::memory_order_relaxed)) s_least.store(queued, std::memory_order_relaxed);
}
static void ReportGaps(int bytes, int queued) {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last = Clock::now();
    static uint64_t made = 0;
    static uint32_t blocks = 0;
    made += static_cast<uint64_t>(bytes); ++blocks;
    const double t = std::chrono::duration<double>(Clock::now() - last).count();
    if (t < 5.0) return;
    std::printf("[sound] %.1f s: made %.1f samples/s in %u blocks of %d, %u gaps in %u requests, least queued %.1f ms, now %.1f ms\n", t, double(made) / 4 / t, blocks,
                bytes / 4, s_gaps.exchange(0), s_asked.exchange(0), s_least.exchange(INT32_MAX) / 128.0, queued / 128.0);
    std::fflush(stdout);
    last = Clock::now(); made = 0; blocks = 0;
}
#endif

bool AudioBackend::EnsureInitializedLocked(uint32_t sampleRate, uint32_t channels) {
    if (m_stream && m_initialized && m_sampleRate == sampleRate && m_channels == channels) {
        return true;
    }

    if (m_stream) {
        RECOMP_CLOSE_PLAYBACK(m_stream);
        m_stream = nullptr;
    }

    m_initialized = false;
    m_sampleRate = 0;
    m_channels = 0;
    m_spec = {};

    if (!m_audioSubsystemReady) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            RT_LOG(RT_TAG_AUDIO) << "SDL_InitSubSystem(SDL_INIT_AUDIO) failed: " << SDL_GetError() << std::endl;
            return false;
        }
        m_audioSubsystemReady = true;
    }

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16LE;
    spec.channels = static_cast<int>(channels);
    spec.freq = static_cast<int>(sampleRate);

    SDL_AudioStream* stream = RECOMP_OPEN_PLAYBACK(&spec, false);
    if (!stream) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_OpenAudioDeviceStream failed: " << SDL_GetError() << std::endl;
        return false;
    }

#if !defined(__SWITCH__)
    SDL_SetAudioStreamGetCallback(stream, CountGaps, nullptr);
#endif
    if (!RECOMP_RESUME_PLAYBACK(stream)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_ResumeAudioStreamDevice failed: " << SDL_GetError() << std::endl;
        RECOMP_CLOSE_PLAYBACK(stream);
        return false;
    }

    if (!SDL_SetAudioStreamGain(stream, EffectiveGainLocked())) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_SetAudioStreamGain failed: " << SDL_GetError() << std::endl;
        RECOMP_CLOSE_PLAYBACK(stream);
        return false;
    }

    m_stream = stream;
    m_spec = spec;
    m_sampleRate = sampleRate;
    m_channels = channels;
    m_initialized = true;
    return true;
}

bool AudioBackend::Init(uint32_t sampleRate, uint32_t channels) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return EnsureInitializedLocked(sampleRate, channels);
}

void AudioBackend::Shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_speakerStream) {
        RECOMP_CLOSE_PLAYBACK(m_speakerStream);
        m_speakerStream = nullptr;
        m_speakerRate = 0;
    }
    if (m_stream) {
        RECOMP_CLOSE_PLAYBACK(m_stream);
        m_stream = nullptr;
    }
#if defined(__SWITCH__)
    StopOutput();
#endif
    if (m_audioSubsystemReady) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        m_audioSubsystemReady = false;
    }
    m_initialized = false;
    m_sampleRate = 0;
    m_channels = 0;
    m_spec = {};
    m_reportedDroppedBlock = false;
    m_convertBuffer.clear();
}

uint32_t AudioBackend::QueueLimitBytesLocked() const {
#if defined(__SWITCH__)
    constexpr uint32_t queueMs = 250;  // the game thread can stall; dropping new blocks was audible
#else
    constexpr uint32_t queueMs = 120;
#endif

    const uint64_t bytesPerSecond = static_cast<uint64_t>(m_spec.freq) *
                                    static_cast<uint64_t>(m_spec.channels) *
                                    sizeof(int16_t);
    return static_cast<uint32_t>((bytesPerSecond * queueMs) / 1000u);
}

bool AudioBackend::QueueHasCapacityLocked(int incomingBytes) {
    if (!m_stream) {
        return false;
    }
    const int queued = SDL_GetAudioStreamQueued(m_stream);
    if (queued < 0) {
        return true;
    }
    const uint32_t maxQueued = QueueLimitBytesLocked();
    if (static_cast<uint64_t>(queued) + static_cast<uint64_t>(std::max(incomingBytes, 0)) > maxQueued) {
        // Match Dolphin's FIFO overflow behavior: preserve the continuous audio
        // already queued and discard the new block.  Clearing SDL's entire
        // stream creates an audible discontinuity (the severe crackle seen when
        // VI-batched DMA briefly outran playback).
        // A drop is audible; report the first one so it is not invisible.
        if (!m_reportedDroppedBlock) {
            m_reportedDroppedBlock = true;
            RT_LOG(RT_TAG_AUDIO) << "output queue full (" << queued << "/" << maxQueued
                      << " bytes); dropping blocks to preserve continuity" << std::endl;
        }
        return false;
    }
    return true;
}

bool AudioBackend::PushWiiAiSamplesBE16(const uint8_t* data, size_t bytes) {
    if (!data || bytes == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized || !m_stream) {
        return false;
    }

    const size_t sampleCount = bytes / sizeof(int16_t);
    if (sampleCount == 0) {
        return false;
    }

    if (m_convertBuffer.size() < sampleCount) {
        m_convertBuffer.resize(sampleCount);
    }

    const size_t frameCount = sampleCount / 2;
    for (size_t frame = 0; frame < frameCount; ++frame) {
        const size_t rightOffset = frame * 4;
        const size_t leftOffset = rightOffset + 2;
        const uint16_t right = static_cast<uint16_t>(data[rightOffset]) << 8 |
                               static_cast<uint16_t>(data[rightOffset + 1]);
        const uint16_t left = static_cast<uint16_t>(data[leftOffset]) << 8 |
                              static_cast<uint16_t>(data[leftOffset + 1]);
        m_convertBuffer[frame * 2] = static_cast<int16_t>(left);
        m_convertBuffer[frame * 2 + 1] = static_cast<int16_t>(right);
    }

    const int lenBytes = static_cast<int>(frameCount * 2 * sizeof(int16_t));
#if !defined(__SWITCH__)
    // Test aid: PRIME_SOUND_DUMP=file gets everything the game plays (raw 16-bit stereo, 32 kHz).
    static std::FILE* const dump = [] { const char* f = std::getenv("PRIME_SOUND_DUMP"); return f ? std::fopen(f, "wb") : nullptr; }();
    if (dump) {
        std::fwrite(m_convertBuffer.data(), 1, static_cast<size_t>(lenBytes), dump);
        std::fflush(dump);
    }
#endif
#if !defined(__SWITCH__)
    static const bool report = std::getenv("PRIME_SOUND_GAPS") != nullptr; // test aid: "[sound]" lines every 5 s
    if (report) ReportGaps(lenBytes, SDL_GetAudioStreamQueued(m_stream));
#endif
    if (!QueueHasCapacityLocked(lenBytes)) {
        return true;
    }
    if (!SDL_PutAudioStreamData(m_stream, m_convertBuffer.data(), lenBytes)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_PutAudioStreamData failed: " << SDL_GetError() << std::endl;
        return false;
    }

    return true;
}

bool AudioBackend::PushSamplesLE16(const int16_t* samples, size_t sampleCount) {
    if (!samples || sampleCount == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized || !m_stream) {
        return false;
    }

    const int lenBytes = static_cast<int>(sampleCount * sizeof(int16_t));
    if (!QueueHasCapacityLocked(lenBytes)) {
        return true;
    }
    if (!SDL_PutAudioStreamData(m_stream, samples, lenBytes)) {
        RT_LOG(RT_TAG_AUDIO) << "SDL_PutAudioStreamData failed: " << SDL_GetError() << std::endl;
        return false;
    }

    return true;
}
