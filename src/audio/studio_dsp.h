#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace obslite {

struct StudioVoiceConfig {
    bool enabled = false;
    bool spectralDenoise = true;
    float denoiseStrength = 0.75f; // 0.0 .. 1.0
    bool highPass80Hz = true;
    bool studioEq = true;
    bool compressor = true;
};

/// Real-time 48 kHz stereo Broadcast Voice DSP chain ("Mini NVIDIA Broadcast"):
/// 1) 80 Hz 2nd-order Butterworth High-Pass
/// 2) 512-pt sqrt-Hann STFT Adaptive Minimum-Statistics + Decision-Directed Wiener Denoiser
/// 3) 4-band Broadcast Voice EQ (130 Hz warmth, 340 Hz mud cut, 3.8 kHz presence, 7.2 kHz de-ess)
/// 4) Smooth Soft-Knee Broadcast Vocal Compressor + +4.5 dB makeup + safety limiter
class StudioVoiceProcessor {
public:
    static constexpr size_t kFftSize = 512;
    static constexpr size_t kHopSize = 256;
    static constexpr size_t kNumBins = kFftSize / 2 + 1;

    StudioVoiceProcessor();

    void Reset();
    void Process(float* interleavedStereo, size_t frameCount, const StudioVoiceConfig& cfg);
    float GetLastDenoiseReductionDb() const { return m_lastDenoiseReductionDb; }

    /// Runs deterministic verification across HPF, spectral noise attenuation + speech preservation, and EQ/compressor.
    static bool RunSelfTest(std::string& outDetails);

private:
    struct StereoBiquad {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;
        float zl1 = 0.0f, zl2 = 0.0f;
        float zr1 = 0.0f, zr2 = 0.0f;

        void ResetState() {
            zl1 = zl2 = zr1 = zr2 = 0.0f;
        }
        void ConfigureHighPass(float sampleRate, float cutoffHz, float q);
        void ConfigurePeakingEq(float sampleRate, float freqHz, float gainDb, float q);
        void ProcessBlock(float* interleavedStereo, size_t frameCount);
    };

    void InitFftTables();
    void ResetDenoiser();
    void ProcessSpectralDenoise(float* interleavedStereo, size_t frameCount, float strength);
    void ProcessHop(float strength);

    StereoBiquad m_hpf80;
    std::array<StereoBiquad, 4> m_eqBands;

    // STFT state (1x 512-pt complex FFT handles L+R simultaneously)
    std::array<float, kFftSize> m_sqrtHann{};
    std::array<float, kFftSize / 2> m_cosTable{};
    std::array<float, kFftSize / 2> m_sinTable{};
    std::array<uint16_t, kFftSize> m_bitRev{};

    std::array<float, kFftSize> m_inBufL{};
    std::array<float, kFftSize> m_inBufR{};
    size_t m_inWritePos = kHopSize;

    std::array<float, kFftSize> m_outAccumL{};
    std::array<float, kFftSize> m_outAccumR{};

    static constexpr size_t kFifoCap = 4096;
    std::array<float, kFifoCap> m_outFifoL{};
    std::array<float, kFifoCap> m_outFifoR{};
    size_t m_fifoHead = 0;
    size_t m_fifoTail = 0;
    size_t m_fifoCount = 0;

    std::array<float, kNumBins> m_noisePsd{};
    std::array<float, kNumBins> m_prevGain{};
    std::array<float, kNumBins> m_prevGamma{};
    uint32_t m_hopCounter = 0;
    bool m_wasDenoiseActive = false;

    // Broadcast Compressor state
    float m_compEnvSq = 0.0f;
    float m_compGain = 1.0f;

    float m_lastDenoiseReductionDb = 0.0f;
    bool m_wasEnabled = false;
};

} // namespace obslite
