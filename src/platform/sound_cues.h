#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace obslite {

/// Synthesizes crisp Hann-windowed chime cues and plays them asynchronously via dedicated
/// WASAPI Render stream (independent of muted Windows System Sounds), while synchronously notifying
/// AudioEngine so loopback suppression keeps recorded MP4s free of cue bleed.
class SoundCues {
public:
    using CueNotifyFn = std::function<void(float f1Hz, float f2Hz, uint32_t durationMs)>;

    SoundCues() = default;
    ~SoundCues();

    SoundCues(const SoundCues&) = delete;
    SoundCues& operator=(const SoundCues&) = delete;

    void SetCueNotifyCallback(CueNotifyFn cb);
    void Shutdown();

    void PlayStart();
    void PlayStop();
    void PlayPause();
    void PlayMicMute(bool muted);
    void PlayMacroOn();
    void PlayMacroOff();
    void PlaySpeedOn(int speed);
    void PlayTrim();
    void PlayShutter();
    void PlayNotRecording();

    /// Builds a mono 44.1 kHz 16-bit PCM RIFF/WAVE tone buffer for chimes or automated testing.
    static std::vector<uint8_t> BuildToneWav(float freq1Hz, float freq2Hz, uint32_t durationMs, float amplitude = 0.18f);

private:
    struct PendingCue {
        float freq1Hz = 660.0f;
        float freq2Hz = 880.0f;
        uint32_t durationMs = 80;
        float amplitude = 0.38f;
        uint64_t seq = 0;
    };

    void EnqueueCue(float freq1Hz, float freq2Hz, uint32_t durationMs, float amplitude);
    void WorkerLoop();

    std::mutex m_cbMutex;
    CueNotifyFn m_cueNotify;

    std::mutex m_queueMutex;
    std::condition_variable m_queueCv;
    std::thread m_worker;
    bool m_workerRunning = false;
    bool m_stopRequested = false;
    bool m_hasPending = false;
    PendingCue m_pending{};
    uint64_t m_cueSeq = 0;
};

} // namespace obslite
