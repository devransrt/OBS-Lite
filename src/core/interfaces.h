#pragma once

#include "core/types.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct ID3D11Texture2D;

namespace obslite {

struct CapturedFrame {
    ID3D11Texture2D* texture = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    int64_t qpcTimestamp = 0;
    bool timedOut = false;
    bool unchanged = false;
};

class ICaptureBackend {
public:
    virtual ~ICaptureBackend() = default;
    virtual bool Initialize(const AppConfig& cfg, std::string& outError) = 0;
    virtual void Shutdown() = 0;
    virtual bool AcquireNextFrame(uint32_t timeoutMs, CapturedFrame& outFrame) = 0;
    virtual void ReleaseFrame() = 0;
    virtual void SetCaptureCursor(bool enabled) = 0;
    virtual uint32_t GetWidth() const = 0;
    virtual uint32_t GetHeight() const = 0;
    virtual const char* GetName() const = 0;
};

class IVideoEncoder {
public:
    virtual ~IVideoEncoder() = default;
    virtual bool Start(const std::wstring& outputPath, const AppConfig& cfg, bool enableAudio, std::string& outError) = 0;
    virtual bool SubmitVideoFrame(ID3D11Texture2D* nv12Texture, int64_t timestamp100ns) = 0;
    virtual bool SubmitAudioPcm(const int16_t* interleavedStereo, uint32_t frameCount, int64_t timestamp100ns) = 0;
    virtual bool SubmitAudioMicPcm(const int16_t* interleavedStereo, uint32_t frameCount, int64_t timestamp100ns) {
        (void)interleavedStereo;
        (void)frameCount;
        (void)timestamp100ns;
        return true;
    }
    virtual void SetPaused(bool paused) = 0;
    virtual bool StopAndFinalize(std::string& outError) = 0;
    virtual std::string GetActiveEncoderName() const = 0;
};

class IAudioEngine {
public:
    using AudioDataCallback = std::function<void(const int16_t* mixedPcm, const int16_t* micPcm, uint32_t frameCount, int64_t qpcTimestamp)>;

    virtual ~IAudioEngine() = default;
    virtual std::vector<AudioDeviceInfo> EnumPlaybackDevices() = 0;
    virtual std::vector<AudioDeviceInfo> EnumCaptureDevices() = 0;
    virtual bool Start(const AppConfig& cfg, AudioDataCallback onPcmChunk, std::string& outError) = 0;
    virtual void Stop() = 0;
    virtual void UpdateLevels(float desktopVol, bool desktopMuted, float micVol, bool micMuted) = 0;
    virtual bool RestartDevices(const AppConfig& cfg, std::string& outError) = 0;
    virtual const AudioMeterState& GetDesktopMeter() const = 0;
    virtual const AudioMeterState& GetMicMeter() const = 0;
};

} // namespace obslite
