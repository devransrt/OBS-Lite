#pragma once

#include "core/types.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace obslite {

/// Canonical audio pipeline constants (48 kHz, 2ch Stereo, Float32).
inline constexpr uint32_t kAudioSampleRate = 48000;
inline constexpr uint32_t kAudioChannels = 2;
inline constexpr size_t kAudioFramesPer10Ms = 480;

/// Converts UTF-16 wide string to UTF-8.
std::string WideToUtf8(const std::wstring& wide);

/// RAII COM apartment guard (handles RPC_E_CHANGED_MODE safely).
class ScopedComApartment {
public:
    explicit ScopedComApartment(bool multithreaded = true);
    ~ScopedComApartment();

    ScopedComApartment(const ScopedComApartment&) = delete;
    ScopedComApartment& operator=(const ScopedComApartment&) = delete;

    bool IsUsable() const;
    long GetHResult() const { return m_hr; }

private:
    long m_hr = 0;
};

/// RAII MMCSS thread characteristic guard (e.g. L"Pro Audio").
class ScopedMmcssThread {
public:
    explicit ScopedMmcssThread(const wchar_t* taskName = L"Pro Audio");
    ~ScopedMmcssThread();

    ScopedMmcssThread(const ScopedMmcssThread&) = delete;
    ScopedMmcssThread& operator=(const ScopedMmcssThread&) = delete;

    bool IsActive() const { return m_handle != nullptr; }

private:
    void* m_handle = nullptr;
};

/// Enumerates active WASAPI endpoints (render when captureDevices=false, capture when true).
std::vector<AudioDeviceInfo> EnumerateAudioDevices(bool captureDevices);

/// Lock-free Single-Producer Single-Consumer (SPSC) stereo float32 ring buffer.
class SpscRingBuffer {
public:
    static constexpr size_t kCapacityFrames = 65536; // ~1.365 s at 48 kHz (power of 2)
    static constexpr size_t kMask = kCapacityFrames - 1;

    SpscRingBuffer();

    /// Resets read/write cursors. Must only be called when producer & consumer are stopped.
    void Clear();

    /// Producer-only: writes up to `frameCount` interleaved stereo float frames without blocking.
    /// Drops excess frames if buffer is full. Returns frames actually written.
    size_t PushFrames(const float* interleavedStereo, size_t frameCount);

    /// Producer-only: writes up to `frameCount` zeroed stereo frames without blocking.
    size_t PushSilence(size_t frameCount);

    /// Consumer-only: reads up to `maxFrames` interleaved stereo float frames.
    size_t ReadFrames(float* outInterleavedStereo, size_t maxFrames);

    /// Consumer-only: discards up to `maxFrames` buffered frames without copying.
    size_t SkipFrames(size_t maxFrames);

    /// Thread-safe count of frames currently available for reading.
    size_t AvailableFrames() const;

private:
    std::vector<float> m_buffer;
#pragma warning(suppress: 4324)
    alignas(64) std::atomic<uint64_t> m_writeFrame{0};
#pragma warning(suppress: 4324)
    alignas(64) std::atomic<uint64_t> m_readFrame{0};
};

/// Captures a single WASAPI endpoint (render loopback or capture mic) at canonical 48 kHz stereo float32.
class WasapiCaptureStream {
public:
    WasapiCaptureStream() = default;
    ~WasapiCaptureStream();

    WasapiCaptureStream(const WasapiCaptureStream&) = delete;
    WasapiCaptureStream& operator=(const WasapiCaptureStream&) = delete;
    WasapiCaptureStream(WasapiCaptureStream&&) = delete;
    WasapiCaptureStream& operator=(WasapiCaptureStream&&) = delete;

    /// Opens the WASAPI device on an MTA "Pro Audio" capture thread and starts filling the ring buffer.
    /// Empty `deviceId` selects the Windows default endpoint (eRender/eConsole for loopback, eCapture/eConsole or eCommunications for mic).
    bool Start(const std::wstring& deviceId, bool loopback, std::string& outError);

    /// Stops capture thread and releases all WASAPI/COM resources.
    void Stop();

    /// Consumer API: reads up to `maxFrames` interleaved stereo float frames.
    size_t ReadFrames(float* outInterleavedStereo, size_t maxFrames);

    /// Consumer API: discards up to `maxFrames` buffered frames (used for drift clamping).
    size_t SkipFrames(size_t maxFrames);

    /// Returns number of buffered stereo frames ready to read.
    size_t AvailableFrames() const;

    bool IsRunning() const;
    bool IsDisconnected() const;
    bool IsSelfExcluded() const;
    uint64_t GetCapturedFrames() const;
    std::wstring GetActiveDeviceId() const;
    std::wstring GetActiveDeviceName() const;

private:
    struct StartupSync;
    void CaptureThreadProc(const std::wstring& deviceId, bool loopback, StartupSync* sync);

    SpscRingBuffer m_ringBuffer;
    std::thread m_thread;
    void* m_stopEvent = nullptr; // Win32 HANDLE (avoid polluting header with <windows.h>)

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_disconnected{false};
    std::atomic<bool> m_selfExcluded{false};
    std::atomic<uint64_t> m_capturedFrames{0};

    std::wstring m_activeDeviceId;
    std::wstring m_activeDeviceName;
};

/// Low-latency WASAPI shared-mode render stream (48 kHz stereo float32) for real-time mic self-monitoring.
class WasapiRenderStream {
public:
    WasapiRenderStream() = default;
    ~WasapiRenderStream();

    WasapiRenderStream(const WasapiRenderStream&) = delete;
    WasapiRenderStream& operator=(const WasapiRenderStream&) = delete;
    WasapiRenderStream(WasapiRenderStream&&) = delete;
    WasapiRenderStream& operator=(WasapiRenderStream&&) = delete;

    /// Opens the selected playback device (or default render endpoint if empty/unavailable) on a "Pro Audio" thread.
    bool Start(const std::wstring& deviceId, std::string& outError);

    /// Stops render thread and releases all WASAPI/COM resources.
    void Stop();

    /// Producer API (lock-free, never blocks): pushes interleaved 48 kHz stereo float32 frames.
    size_t PushFrames(const float* interleavedStereo, size_t frameCount);

    /// Returns number of buffered stereo frames waiting to be rendered.
    size_t AvailableFrames() const;

    bool IsRunning() const;
    bool IsDisconnected() const;
    uint64_t GetRenderedFrames() const;
    std::wstring GetActiveDeviceId() const;
    std::wstring GetActiveDeviceName() const;

private:
    struct StartupSync;
    void RenderThreadProc(const std::wstring& deviceId, StartupSync* sync);

    SpscRingBuffer m_ringBuffer;
    std::thread m_thread;
    void* m_stopEvent = nullptr; // Win32 HANDLE

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_disconnected{false};
    std::atomic<uint64_t> m_renderedFrames{0};

    std::wstring m_activeDeviceId;
    std::wstring m_activeDeviceName;
};

} // namespace obslite
