#pragma once

#include "audio/wasapi_device.h"
#include "core/interfaces.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace obslite {

/// Real-time 48 kHz stereo WASAPI audio mixer, DSP gain/gate/ducking/limiter, and OBS-style VU meter engine.
class AudioEngine : public IAudioEngine {
public:
    AudioEngine() = default;
    ~AudioEngine() override;

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    std::vector<AudioDeviceInfo> EnumPlaybackDevices() override;
    std::vector<AudioDeviceInfo> EnumCaptureDevices() override;

    bool Start(const AppConfig& cfg, AudioDataCallback onPcmChunk, std::string& outError) override;
    void Stop() override;

    void UpdateLevels(float desktopVol, bool desktopMuted, float micVol, bool micMuted) override;
    void UpdateMicBoost(float boostDb);
    void UpdateDspSettings(bool gateEnabled, float gateOpenDb, float gateCloseDb, bool duckEnabled, float duckAmountDb);
    void UpdateStudioVoiceSettings(bool enabled, bool spectralDenoise, float denoiseStrength, bool highPass80Hz, bool studioEq, bool compressor);
    void NotifyPrivateCuePlaying(float f1Hz, float f2Hz, uint32_t durationMs);
    bool RestartDevices(const AppConfig& cfg, std::string& outError) override;
    void SetStandby(bool standby);

    /// Enables or disables real-time post-DSP microphone self-monitoring on the playback device.
    /// Always defaults to false and is never persisted.
    bool SetMicMonitorEnabled(bool enabled, std::string* outError = nullptr);
    bool IsMicMonitorEnabled() const;

    /// Applies live audio levels, DSP/Studio Voice settings, and (if changed) device routing immediately.
    bool ApplyLiveAudioConfig(const AppConfig& cfg, std::string* outError = nullptr);

    const AudioMeterState& GetDesktopMeter() const override;
    const AudioMeterState& GetMicMeter() const override;
    bool IsMicGateOpen() const;
    bool IsMicStreamRunning() const;
    float GetActiveDuckDb() const;
    float GetStudioDenoiseReductionDb() const;

    /// Enumerates devices, runs deterministic DSP checks, starts AudioEngine for 300 ms, validates both streams, and writes a UTF-8 diagnostic report.
    static bool RunAudioSelfTest(std::string& outReport);

private:
    bool StartLocked(const AppConfig& cfg, AudioDataCallback onPcmChunk, std::string& outError);
    void StopLocked();
    bool SetMicMonitorEnabledLocked(bool enabled, std::string* outError);
    void StopMicMonitorLocked();
    void MixerThreadProc();

    std::mutex m_lifecycleMutex;

    WasapiCaptureStream m_desktopStream;
    WasapiCaptureStream m_micStream;
    WasapiRenderStream m_micMonitorStream;
    std::wstring m_savedDesktopId;
    std::wstring m_savedMicId;

    AudioDataCallback m_callback;
    std::thread m_mixerThread;
    void* m_stopEvent = nullptr; // Win32 HANDLE
    void* m_wakeEvent = nullptr; // Win32 auto-reset HANDLE for waking from standby

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_standby{false};
    std::atomic<bool> m_micMonitorActive{false};
    std::atomic<int> m_monitorPushInFlight{0};
    std::atomic<bool> m_captureDesktop{true};
    std::atomic<bool> m_captureMic{true};

    std::atomic<float> m_desktopVol{1.0f};
    std::atomic<float> m_micVol{1.0f};
    std::atomic<float> m_micGainBoostDb{6.0f};
    std::atomic<bool> m_desktopMuted{false};
    std::atomic<bool> m_micMuted{false};

    std::atomic<bool> m_micNoiseGateEnabled{false};
    std::atomic<float> m_micGateOpenDb{-48.0f};
    std::atomic<float> m_micGateCloseDb{-54.0f};
    std::atomic<bool> m_desktopDuckingEnabled{false};
    std::atomic<float> m_desktopDuckAmountDb{-8.0f};

    std::atomic<bool> m_micGateOpen{true};
    std::atomic<float> m_activeDuckDb{0.0f};

    std::atomic<bool> m_studioVoiceEnabled{false};
    std::atomic<bool> m_studioSpectralDenoise{true};
    std::atomic<float> m_studioDenoiseStrength{0.75f};
    std::atomic<bool> m_studioHighPass80Hz{true};
    std::atomic<bool> m_studioEq{true};
    std::atomic<bool> m_studioCompressor{true};
    std::atomic<float> m_studioDenoiseDb{0.0f};

    std::atomic<uint32_t> m_cueSeq{0};
    std::atomic<float> m_cueF1Hz{880.0f};
    std::atomic<float> m_cueF2Hz{1318.51f};
    std::atomic<uint32_t> m_cueDurMs{85};

    AudioMeterState m_desktopMeter;
    AudioMeterState m_micMeter;
};

} // namespace obslite
