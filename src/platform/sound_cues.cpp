#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmsystem.h>
#include <wrl/client.h>

#include "platform/sound_cues.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "ole32.lib")

namespace obslite {

namespace {

using Microsoft::WRL::ComPtr;

constexpr double kTwoPi = 6.28318530717958647692;

void WriteLe16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void WriteLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void FillCanonicalRenderFormat(WAVEFORMATEXTENSIBLE& wfex) {
    std::memset(&wfex, 0, sizeof(wfex));
    wfex.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wfex.Format.nChannels = 2;
    wfex.Format.nSamplesPerSec = 48000;
    wfex.Format.wBitsPerSample = 32;
    wfex.Format.nBlockAlign = 8;
    wfex.Format.nAvgBytesPerSec = 48000u * 8u;
    wfex.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wfex.Samples.wValidBitsPerSample = 32;
    wfex.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wfex.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
}

std::vector<float> SynthesizeStereoFloatCue(float freq1Hz, float freq2Hz, uint32_t durationMs, float amplitude) {
    constexpr uint32_t kRate = 48000;
    const uint32_t safeMs = std::clamp(durationMs, 25u, 400u);
    const uint32_t totalFrames = (kRate * safeMs) / 1000u;
    const uint32_t halfFrames = totalFrames / 2u;
    const float safeAmp = std::clamp(amplitude, 0.02f, 0.70f);

    std::vector<float> stereo(static_cast<size_t>(totalFrames) * 2u, 0.0f);
    double phase = 0.0;
    for (uint32_t i = 0; i < totalFrames; ++i) {
        const double prog = static_cast<double>(i) / static_cast<double>((std::max)(1u, totalFrames - 1u));
        const double env = 0.5 * (1.0 - std::cos(kTwoPi * prog));
        const float freq = (i < halfFrames) ? freq1Hz : freq2Hz;
        phase += (kTwoPi * static_cast<double>(freq)) / static_cast<double>(kRate);
        const float sample = static_cast<float>(std::sin(phase) * env * static_cast<double>(safeAmp));
        stereo[i * 2 + 0] = sample;
        stereo[i * 2 + 1] = sample;
    }
    return stereo;
}

class WasapiCuePlayer {
public:
    ~WasapiCuePlayer() { Release(); }

    void Release() {
        if (m_started && m_audioClient) {
            m_audioClient->Stop();
            m_started = false;
        }
        m_renderClient.Reset();
        m_audioClient.Reset();
        m_bufferFrames = 0;
    }

    bool EnsureReady() {
        if (m_audioClient && m_renderClient && m_bufferFrames > 0) {
            return true;
        }
        Release();

        ComPtr<IMMDeviceEnumerator> enumerator;
        if (FAILED(::CoCreateInstance(
                __uuidof(MMDeviceEnumerator),
                nullptr,
                CLSCTX_ALL,
                __uuidof(IMMDeviceEnumerator),
                reinterpret_cast<void**>(enumerator.GetAddressOf()))) ||
            !enumerator) {
            return false;
        }

        ComPtr<IMMDevice> device;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || !device) {
            return false;
        }

        if (FAILED(device->Activate(
                __uuidof(IAudioClient),
                CLSCTX_ALL,
                nullptr,
                reinterpret_cast<void**>(m_audioClient.GetAddressOf()))) ||
            !m_audioClient) {
            return false;
        }

        WAVEFORMATEXTENSIBLE wfex{};
        FillCanonicalRenderFormat(wfex);
        const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        constexpr REFERENCE_TIME kBufDur100Ns = 500LL * 10000LL; // 500 ms holds any cue in 1 write

        HRESULT hr = m_audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED, flags, kBufDur100Ns, 0, &wfex.Format, nullptr);
        if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT || hr == E_INVALIDARG) {
            WAVEFORMATEX wfx{};
            wfx.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
            wfx.nChannels = 2;
            wfx.nSamplesPerSec = 48000;
            wfx.wBitsPerSample = 32;
            wfx.nBlockAlign = 8;
            wfx.nAvgBytesPerSec = 48000u * 8u;
            hr = m_audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kBufDur100Ns, 0, &wfx, nullptr);
        }
        if (FAILED(hr)) {
            Release();
            return false;
        }

        if (FAILED(m_audioClient->GetBufferSize(&m_bufferFrames)) || m_bufferFrames == 0) {
            Release();
            return false;
        }
        if (FAILED(m_audioClient->GetService(
                __uuidof(IAudioRenderClient),
                reinterpret_cast<void**>(m_renderClient.GetAddressOf()))) ||
            !m_renderClient) {
            Release();
            return false;
        }
        return true;
    }

    bool Play(
        float f1Hz,
        float f2Hz,
        uint32_t durationMs,
        float amplitude,
        const std::function<bool()>& shouldInterruptFn) {
        if (!EnsureReady()) {
            return false;
        }

        const std::vector<float> stereo = SynthesizeStereoFloatCue(f1Hz, f2Hz, durationMs, amplitude);
        const uint32_t totalFrames = static_cast<uint32_t>(stereo.size() / 2u);
        if (totalFrames == 0) {
            return true;
        }

        if (m_started) {
            m_audioClient->Stop();
            m_started = false;
        }
        (void)m_audioClient->Reset();

        // Pad 10 ms trailing silence so WASAPI endpoint drains cleanly without click
        constexpr uint32_t kTailFrames = 480;
        const uint32_t writeFrames = (std::min)(m_bufferFrames, totalFrames + kTailFrames);
        BYTE* dst = nullptr;
        HRESULT hr = m_renderClient->GetBuffer(writeFrames, &dst);
        if (FAILED(hr) || !dst) {
            Release();
            if (!EnsureReady()) return false;
            hr = m_renderClient->GetBuffer(writeFrames, &dst);
            if (FAILED(hr) || !dst) {
                Release();
                return false;
            }
        }

        const uint32_t copyFrames = (std::min)(writeFrames, totalFrames);
        std::memcpy(dst, stereo.data(), static_cast<size_t>(copyFrames) * 2u * sizeof(float));
        if (writeFrames > copyFrames) {
            std::memset(
                dst + static_cast<size_t>(copyFrames) * 2u * sizeof(float),
                0,
                static_cast<size_t>(writeFrames - copyFrames) * 2u * sizeof(float));
        }
        (void)m_renderClient->ReleaseBuffer(writeFrames, 0);

        hr = m_audioClient->Start();
        if (FAILED(hr)) {
            Release();
            return false;
        }
        m_started = true;

        const uint32_t waitMs = durationMs + 35u;
        const DWORD startMs = ::GetTickCount();
        while ((::GetTickCount() - startMs) < waitMs) {
            if (shouldInterruptFn && shouldInterruptFn()) {
                break;
            }
            UINT32 padding = 0;
            if (FAILED(m_audioClient->GetCurrentPadding(&padding))) {
                Release();
                return false;
            }
            if (padding == 0) {
                break;
            }
            ::Sleep(8);
        }

        if (m_audioClient && m_started) {
            (void)m_audioClient->Stop();
            m_started = false;
        }
        return true;
    }

private:
    ComPtr<IAudioClient> m_audioClient;
    ComPtr<IAudioRenderClient> m_renderClient;
    UINT32 m_bufferFrames = 0;
    bool m_started = false;
};

} // namespace

SoundCues::~SoundCues() {
    Shutdown();
}

void SoundCues::SetCueNotifyCallback(CueNotifyFn cb) {
    std::lock_guard<std::mutex> lock(m_cbMutex);
    m_cueNotify = std::move(cb);
}

void SoundCues::Shutdown() {
    std::thread workerToJoin;
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        if (!m_workerRunning) {
            return;
        }
        m_stopRequested = true;
        workerToJoin = std::move(m_worker);
        m_workerRunning = false;
    }
    m_queueCv.notify_all();
    if (workerToJoin.joinable()) {
        workerToJoin.join();
    }
}

std::vector<uint8_t> SoundCues::BuildToneWav(float freq1Hz, float freq2Hz, uint32_t durationMs, float amplitude) {
    constexpr uint32_t kSampleRate = 44100;
    const uint32_t safeMs = std::clamp(durationMs, 20u, 500u);
    const uint32_t totalSamples = (kSampleRate * safeMs) / 1000u;
    const uint32_t dataBytes = totalSamples * sizeof(int16_t);
    const uint32_t riffSize = 36u + dataBytes;

    std::vector<uint8_t> wav(44u + dataBytes, 0);
    std::memcpy(wav.data() + 0, "RIFF", 4);
    WriteLe32(wav.data() + 4, riffSize);
    std::memcpy(wav.data() + 8, "WAVE", 4);
    std::memcpy(wav.data() + 12, "fmt ", 4);
    WriteLe32(wav.data() + 16, 16u);
    WriteLe16(wav.data() + 20, 1u);
    WriteLe16(wav.data() + 22, 1u);
    WriteLe32(wav.data() + 24, kSampleRate);
    WriteLe32(wav.data() + 28, kSampleRate * 2u);
    WriteLe16(wav.data() + 32, 2u);
    WriteLe16(wav.data() + 34, 16u);
    std::memcpy(wav.data() + 36, "data", 4);
    WriteLe32(wav.data() + 40, dataBytes);

    const float safeAmp = std::clamp(amplitude, 0.01f, 0.8f);
    const uint32_t halfSamples = totalSamples / 2u;
    double phase = 0.0;

    for (uint32_t i = 0; i < totalSamples; ++i) {
        const double progress = static_cast<double>(i) / static_cast<double>((std::max)(1u, totalSamples - 1u));
        const double env = 0.5 * (1.0 - std::cos(kTwoPi * progress));
        const float freq = (i < halfSamples) ? freq1Hz : freq2Hz;
        phase += (kTwoPi * static_cast<double>(freq)) / static_cast<double>(kSampleRate);
        const double sampleVal = std::sin(phase) * env * static_cast<double>(safeAmp) * 32767.0;
        const int16_t s = static_cast<int16_t>(std::lround(std::clamp(sampleVal, -32767.0, 32767.0)));
        WriteLe16(wav.data() + 44u + i * 2u, static_cast<uint16_t>(s));
    }

    return wav;
}

void SoundCues::EnqueueCue(float freq1Hz, float freq2Hz, uint32_t durationMs, float amplitude) {
    CueNotifyFn cbCopy;
    {
        std::lock_guard<std::mutex> lock(m_cbMutex);
        cbCopy = m_cueNotify;
    }
    if (cbCopy) {
        cbCopy(freq1Hz, freq2Hz, durationMs);
    }

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        if (!m_workerRunning) {
            m_stopRequested = false;
            m_worker = std::thread(&SoundCues::WorkerLoop, this);
            m_workerRunning = true;
        }
        m_pending = PendingCue{ freq1Hz, freq2Hz, durationMs, amplitude, ++m_cueSeq };
        m_hasPending = true;
    }
    m_queueCv.notify_one();
}

void SoundCues::WorkerLoop() {
    const HRESULT hrCom = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didCom = (hrCom == S_OK || hrCom == S_FALSE);

    WasapiCuePlayer player;
    std::vector<uint8_t> fallbackWav;

    for (;;) {
        PendingCue cue{};
        {
            std::unique_lock<std::mutex> lock(m_queueMutex);
            m_queueCv.wait(lock, [this]() {
                return m_stopRequested || m_hasPending;
            });
            if (m_stopRequested) {
                break;
            }
            cue = m_pending;
            m_hasPending = false;
        }

        const uint64_t activeSeq = cue.seq;
        const bool wasapiOk = player.Play(
            cue.freq1Hz,
            cue.freq2Hz,
            cue.durationMs,
            cue.amplitude,
            [this, activeSeq]() {
                std::lock_guard<std::mutex> lock(m_queueMutex);
                return m_stopRequested || (m_hasPending && m_cueSeq != activeSeq);
            });

        if (!wasapiOk) {
            fallbackWav = BuildToneWav(cue.freq1Hz, cue.freq2Hz, cue.durationMs, cue.amplitude);
            if (fallbackWav.size() > 44) {
                ::PlaySoundW(
                    reinterpret_cast<LPCWSTR>(fallbackWav.data()),
                    nullptr,
                    SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
            }
        }
    }

    player.Release();
    if (didCom) {
        ::CoUninitialize();
    }
}

void SoundCues::PlayStart()        { EnqueueCue(587.33f,  880.00f, 105, 0.40f); }
void SoundCues::PlayStop()         { EnqueueCue(783.99f,  523.25f, 115, 0.40f); }
void SoundCues::PlayPause()        { EnqueueCue(659.25f,  659.25f,  75, 0.36f); }
void SoundCues::PlayMicMute(bool muted) {
    if (muted) {
        EnqueueCue(440.00f, 349.23f, 80, 0.38f);
    } else {
        EnqueueCue(523.25f, 698.46f, 80, 0.38f);
    }
}
void SoundCues::PlayMacroOn()      { EnqueueCue(659.25f,  987.77f,  80, 0.38f); }
void SoundCues::PlayMacroOff()     { EnqueueCue(880.00f,  587.33f,  80, 0.38f); }
void SoundCues::PlaySpeedOn(int speed) {
    if (speed == 4) {
        EnqueueCue(1046.50f, 1567.98f, 90, 0.40f);
    } else {
        EnqueueCue(880.00f, 1318.51f, 85, 0.40f);
    }
}
void SoundCues::PlayTrim()         { EnqueueCue(987.77f,  739.99f,  75, 0.40f); }
void SoundCues::PlayShutter()      { EnqueueCue(1318.51f, 1760.00f, 55, 0.36f); }
void SoundCues::PlayNotRecording() { EnqueueCue(392.00f,  329.63f,  85, 0.28f); }

} // namespace obslite
