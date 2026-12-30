#include "audio/studio_dsp.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <vector>

namespace obslite {

namespace {

constexpr float kSampleRate = 48000.0f;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

struct ComplexF {
    float re = 0.0f;
    float im = 0.0f;
};

void TransformRadix2(
    std::array<ComplexF, StudioVoiceProcessor::kFftSize>& data,
    const std::array<uint16_t, StudioVoiceProcessor::kFftSize>& bitRev,
    const std::array<float, StudioVoiceProcessor::kFftSize / 2>& cosTab,
    const std::array<float, StudioVoiceProcessor::kFftSize / 2>& sinTab,
    bool inverse) {
    constexpr size_t N = StudioVoiceProcessor::kFftSize;

    for (size_t i = 0; i < N; ++i) {
        const size_t j = bitRev[i];
        if (i < j) {
            std::swap(data[i], data[j]);
        }
    }

    const float sinSign = inverse ? 1.0f : -1.0f;
    for (size_t size = 2; size <= N; size <<= 1) {
        const size_t half = size >> 1;
        const size_t step = N / size;
        for (size_t i = 0; i < N; i += size) {
            for (size_t j = 0; j < half; ++j) {
                const size_t twIdx = j * step;
                const float wr = cosTab[twIdx];
                const float wi = sinSign * sinTab[twIdx];

                const ComplexF& a = data[i + j];
                const ComplexF& b = data[i + j + half];
                const float tr = b.re * wr - b.im * wi;
                const float ti = b.re * wi + b.im * wr;

                data[i + j + half] = { a.re - tr, a.im - ti };
                data[i + j] = { a.re + tr, a.im + ti };
            }
        }
    }

    if (inverse) {
        constexpr float kInvN = 1.0f / static_cast<float>(N);
        for (size_t i = 0; i < N; ++i) {
            data[i].re *= kInvN;
            data[i].im *= kInvN;
        }
    }
}

float ComputeRmsDb(const float* interleavedStereo, size_t frameCount) {
    if (frameCount == 0) {
        return -120.0f;
    }
    double sumSq = 0.0;
    const size_t total = frameCount * 2;
    for (size_t i = 0; i < total; ++i) {
        const double s = interleavedStereo[i];
        sumSq += s * s;
    }
    const double rms = std::sqrt(sumSq / static_cast<double>(total));
    return static_cast<float>(20.0 * std::log10((std::max)(rms, 1e-6)));
}

} // namespace

void StudioVoiceProcessor::StereoBiquad::ConfigureHighPass(float sampleRate, float cutoffHz, float q) {
    const float w0 = kTwoPi * cutoffHz / sampleRate;
    const float cosw = std::cos(w0);
    const float sinw = std::sin(w0);
    const float alpha = sinw / (2.0f * q);
    const float a0 = 1.0f + alpha;
    const float invA0 = 1.0f / a0;

    b0 = ((1.0f + cosw) * 0.5f) * invA0;
    b1 = (-(1.0f + cosw)) * invA0;
    b2 = ((1.0f + cosw) * 0.5f) * invA0;
    a1 = (-2.0f * cosw) * invA0;
    a2 = (1.0f - alpha) * invA0;
    ResetState();
}

void StudioVoiceProcessor::StereoBiquad::ConfigurePeakingEq(float sampleRate, float freqHz, float gainDb, float q) {
    const float a = std::pow(10.0f, gainDb / 40.0f);
    const float w0 = kTwoPi * freqHz / sampleRate;
    const float cosw = std::cos(w0);
    const float sinw = std::sin(w0);
    const float alpha = sinw / (2.0f * q);
    const float a0 = 1.0f + alpha / a;
    const float invA0 = 1.0f / a0;

    b0 = (1.0f + alpha * a) * invA0;
    b1 = (-2.0f * cosw) * invA0;
    b2 = (1.0f - alpha * a) * invA0;
    a1 = (-2.0f * cosw) * invA0;
    a2 = (1.0f - alpha / a) * invA0;
    ResetState();
}

void StudioVoiceProcessor::StereoBiquad::ProcessBlock(float* interleavedStereo, size_t frameCount) {
    for (size_t i = 0; i < frameCount; ++i) {
        const float xl = interleavedStereo[i * 2 + 0];
        const float yl = b0 * xl + zl1;
        zl1 = b1 * xl - a1 * yl + zl2;
        zl2 = b2 * xl - a2 * yl;
        interleavedStereo[i * 2 + 0] = yl;

        const float xr = interleavedStereo[i * 2 + 1];
        const float yr = b0 * xr + zr1;
        zr1 = b1 * xr - a1 * yr + zr2;
        zr2 = b2 * xr - a2 * yr;
        interleavedStereo[i * 2 + 1] = yr;
    }
}

StudioVoiceProcessor::StudioVoiceProcessor() {
    InitFftTables();
    m_hpf80.ConfigureHighPass(kSampleRate, 90.0f, 0.70710678f);
    m_eqBands[0].ConfigurePeakingEq(kSampleRate, 155.0f, +1.5f, 0.85f);  // Clean vocal warmth without 130 Hz boominess
    m_eqBands[1].ConfigurePeakingEq(kSampleRate, 320.0f, -3.5f, 1.15f);  // Remove laptop/room boxiness & mud
    m_eqBands[2].ConfigurePeakingEq(kSampleRate, 3200.0f, +2.5f, 1.00f); // Clear, natural vocal presence
    m_eqBands[3].ConfigurePeakingEq(kSampleRate, 6800.0f, -2.5f, 1.80f); // Smooth de-esser
    Reset();
}

void StudioVoiceProcessor::InitFftTables() {
    constexpr size_t N = kFftSize;
    for (size_t i = 0; i < N; ++i) {
        const float hann = 0.5f * (1.0f - std::cos(kTwoPi * static_cast<float>(i) / static_cast<float>(N)));
        m_sqrtHann[i] = std::sqrt((std::max)(0.0f, hann));

        uint16_t rev = 0;
        for (size_t b = 0; b < 9; ++b) {
            if ((i & (size_t{1} << b)) != 0) {
                rev |= static_cast<uint16_t>(1u << (8u - b));
            }
        }
        m_bitRev[i] = rev;
    }

    for (size_t i = 0; i < N / 2; ++i) {
        const float angle = kTwoPi * static_cast<float>(i) / static_cast<float>(N);
        m_cosTable[i] = std::cos(angle);
        m_sinTable[i] = std::sin(angle);
    }
}

void StudioVoiceProcessor::ResetDenoiser() {
    m_inBufL.fill(0.0f);
    m_inBufR.fill(0.0f);
    m_inWritePos = kHopSize;
    m_outAccumL.fill(0.0f);
    m_outAccumR.fill(0.0f);

    m_outFifoL.fill(0.0f);
    m_outFifoR.fill(0.0f);
    // Pre-prime FIFO with 1 hop of zeros so invariant (fifoCount + (inWritePos - 256) == 256 + total)
    // guarantees fifoCount >= frameCount on every block of any length.
    m_fifoHead = 0;
    m_fifoTail = kHopSize;
    m_fifoCount = kHopSize;

    m_noisePsd.fill(1e-8f);
    m_prevGain.fill(1.0f);
    m_prevGamma.fill(1.0f);
    m_hopCounter = 0;
    m_lastDenoiseReductionDb = 0.0f;
}

void StudioVoiceProcessor::Reset() {
    m_hpf80.ResetState();
    for (auto& band : m_eqBands) {
        band.ResetState();
    }
    ResetDenoiser();
    m_compEnvSq = 0.0f;
    m_compGain = 1.0f;
    m_wasDenoiseActive = false;
    m_wasEnabled = false;
}

void StudioVoiceProcessor::ProcessHop(float strength) {
    std::array<ComplexF, kFftSize> spec{};
    for (size_t n = 0; n < kFftSize; ++n) {
        const float w = m_sqrtHann[n];
        spec[n] = { m_inBufL[n] * w, m_inBufR[n] * w };
    }

    TransformRadix2(spec, m_bitRev, m_cosTable, m_sinTable, false);

    // Normalized power spectrum (stereo-linked) using Hermitian decomposition identity:
    // 0.5 * (|XL[k]|^2 + |XR[k]|^2) = 0.25 * (|Z[k]|^2 + |Z[N-k]|^2)
    constexpr float kPowerNorm = 1.0f / static_cast<float>(kFftSize * kFftSize);
    std::array<float, kNumBins> rawGain{};
    ++m_hopCounter;

    for (size_t k = 0; k < kNumBins; ++k) {
        const size_t sym = (k == 0 || k == kFftSize / 2) ? k : (kFftSize - k);
        const float mag2A = spec[k].re * spec[k].re + spec[k].im * spec[k].im;
        const float mag2B = spec[sym].re * spec[sym].re + spec[sym].im * spec[sym].im;
        const float psd = (0.25f * (mag2A + mag2B)) * kPowerNorm;

        float& nPsd = m_noisePsd[k];
        if (m_hopCounter <= 10) {
            // Cap initial calibration seed so talking right as recording starts never poisons the noise profile
            const float initPsd = (std::clamp)(psd, 1e-12f, 2.0e-4f);
            if (m_hopCounter == 1) {
                nPsd = initPsd;
            } else {
                nPsd = 0.72f * nPsd + 0.28f * initPsd;
            }
        } else {
            // Voice-protected stationary noise tracker: balanced adaptation inside [0, 2.2x] noise
            // envelope prevents exponential bin-power bias from underestimating steady fan/room noise,
            // while freezing above 2.2x so speech formants and quiet syllables stay untouched.
            if (psd < nPsd) {
                nPsd = 0.985f * nPsd + 0.015f * psd;
            } else if (psd < nPsd * 2.20f) {
                nPsd = 0.988f * nPsd + 0.012f * psd;
            }
        }

        const float safeNoise = (std::max)(nPsd, 1e-12f);
        const float gamma = std::clamp(psd / safeNoise, 0.0f, 1000.0f);
        const float priorTerm = m_prevGain[k] * m_prevGain[k] * m_prevGamma[k];
        const float xi = 0.86f * priorTerm + 0.14f * (std::max)(gamma - 1.0f, 0.0f);

        const float oversub = 0.72f + 1.25f * strength;
        float g = xi / (xi + oversub + 1e-9f);
        const float gFloor = 0.22f * (1.0f - strength) + 0.05f * strength;
        g = std::clamp(g, gFloor, 1.0f);

        m_prevGamma[k] = gamma;
        m_prevGain[k] = g;
        rawGain[k] = g;
    }

    // 5-tap frequency-bin smoothing (3-tap on edges) to eliminate musical noise sparkles
    std::array<float, kNumBins> smoothGain = rawGain;
    double vocalLogSum = 0.0;
    int vocalCount = 0;
    if (kNumBins >= 5) {
        smoothGain[1] = 0.20f * rawGain[0] + 0.60f * rawGain[1] + 0.20f * rawGain[2];
        for (size_t k = 2; k < kNumBins - 2; ++k) {
            smoothGain[k] = 0.10f * rawGain[k - 2] + 0.20f * rawGain[k - 1] +
                            0.40f * rawGain[k] +
                            0.20f * rawGain[k + 1] + 0.10f * rawGain[k + 2];
        }
        smoothGain[kNumBins - 2] =
            0.20f * rawGain[kNumBins - 3] + 0.60f * rawGain[kNumBins - 2] + 0.20f * rawGain[kNumBins - 1];
    }

    for (size_t k = 0; k < kNumBins; ++k) {
        const float finalG = std::clamp((1.0f - strength) + strength * smoothGain[k], 0.03f, 1.0f);
        if (k >= 3 && k <= 100) {
            vocalLogSum += 20.0 * std::log10(static_cast<double>(finalG));
            ++vocalCount;
        }
        spec[k].re *= finalG;
        spec[k].im *= finalG;
        if (k > 0 && k < kFftSize / 2) {
            spec[kFftSize - k].re *= finalG;
            spec[kFftSize - k].im *= finalG;
        }
    }

    if (vocalCount > 0) {
        m_lastDenoiseReductionDb = static_cast<float>(std::clamp(vocalLogSum / vocalCount, -24.0, 0.0));
    }

    TransformRadix2(spec, m_bitRev, m_cosTable, m_sinTable, true);

    for (size_t n = 0; n < kFftSize; ++n) {
        const float w = m_sqrtHann[n];
        m_outAccumL[n] += spec[n].re * w;
        m_outAccumR[n] += spec[n].im * w;
    }

    for (size_t n = 0; n < kHopSize; ++n) {
        if (m_fifoCount < kFifoCap) {
            m_outFifoL[m_fifoTail] = m_outAccumL[n];
            m_outFifoR[m_fifoTail] = m_outAccumR[n];
            m_fifoTail = (m_fifoTail + 1) % kFifoCap;
            ++m_fifoCount;
        }
        m_outAccumL[n] = m_outAccumL[n + kHopSize];
        m_outAccumR[n] = m_outAccumR[n + kHopSize];
        m_outAccumL[n + kHopSize] = 0.0f;
        m_outAccumR[n + kHopSize] = 0.0f;
    }

    for (size_t n = 0; n < kHopSize; ++n) {
        m_inBufL[n] = m_inBufL[n + kHopSize];
        m_inBufR[n] = m_inBufR[n + kHopSize];
    }
    m_inWritePos = kHopSize;
}

void StudioVoiceProcessor::ProcessSpectralDenoise(float* interleavedStereo, size_t frameCount, float strength) {
    const float clampedStrength = std::clamp(strength, 0.0f, 1.0f);

    for (size_t i = 0; i < frameCount; ++i) {
        m_inBufL[m_inWritePos] = interleavedStereo[i * 2 + 0];
        m_inBufR[m_inWritePos] = interleavedStereo[i * 2 + 1];
        ++m_inWritePos;

        if (m_inWritePos >= kFftSize) {
            ProcessHop(clampedStrength);
        }
    }

    for (size_t i = 0; i < frameCount; ++i) {
        if (m_fifoCount > 0) {
            interleavedStereo[i * 2 + 0] = m_outFifoL[m_fifoHead];
            interleavedStereo[i * 2 + 1] = m_outFifoR[m_fifoHead];
            m_fifoHead = (m_fifoHead + 1) % kFifoCap;
            --m_fifoCount;
        } else {
            interleavedStereo[i * 2 + 0] = 0.0f;
            interleavedStereo[i * 2 + 1] = 0.0f;
        }
    }
}

void StudioVoiceProcessor::Process(float* interleavedStereo, size_t frameCount, const StudioVoiceConfig& cfg) {
    if (!interleavedStereo || frameCount == 0) {
        return;
    }

    if (!cfg.enabled) {
        if (m_wasEnabled) {
            Reset();
        }
        m_lastDenoiseReductionDb = 0.0f;
        return;
    }

    if (!m_wasEnabled) {
        Reset();
        m_wasEnabled = true;
    }

    // 1. 80 Hz 2nd-order Butterworth High-Pass Filter
    if (cfg.highPass80Hz) {
        m_hpf80.ProcessBlock(interleavedStereo, frameCount);
    }

    // 2. Adaptive STFT Spectral Noise Suppressor
    if (cfg.spectralDenoise) {
        if (!m_wasDenoiseActive) {
            ResetDenoiser();
            m_wasDenoiseActive = true;
        }
        ProcessSpectralDenoise(interleavedStereo, frameCount, cfg.denoiseStrength);
    } else {
        if (m_wasDenoiseActive) {
            ResetDenoiser();
            m_wasDenoiseActive = false;
        }
        m_lastDenoiseReductionDb = 0.0f;
    }

    // 3. Broadcast Studio Voice EQ
    if (cfg.studioEq) {
        for (auto& band : m_eqBands) {
            band.ProcessBlock(interleavedStereo, frameCount);
        }
    }

    // 4. Broadcast Vocal Compressor + +6.2 dB Makeup + -1 dBFS Soft Safety Limit
    if (cfg.compressor) {
        static const float kEnvAlpha = 1.0f - std::exp(-1.0f / (0.008f * kSampleRate));
        static const float kAttackAlpha = 1.0f - std::exp(-1.0f / (0.008f * kSampleRate));
        static const float kReleaseAlpha = 1.0f - std::exp(-1.0f / (0.140f * kSampleRate));
        constexpr float kThresholdDb = -22.0f;
        constexpr float kRatio = 2.6f;
        constexpr float kKneeDb = 8.0f;
        constexpr float kInvRatioSlope = 1.0f - (1.0f / kRatio);
        static const float kMakeupGain = std::pow(10.0f, 6.2f / 20.0f);
        constexpr float kLimitCeiling = 0.89125f; // -1.0 dBFS

        for (size_t i = 0; i < frameCount; ++i) {
            const float l = interleavedStereo[i * 2 + 0];
            const float r = interleavedStereo[i * 2 + 1];
            const float sq = 0.5f * (l * l + r * r);
            m_compEnvSq += kEnvAlpha * (sq - m_compEnvSq);

            const float rms = std::sqrt((std::max)(m_compEnvSq, 1e-12f));
            const float envDb = 20.0f * std::log10(rms);

            float gainReductionDb = 0.0f;
            const float overDb = envDb - kThresholdDb;
            if (overDb > -(kKneeDb * 0.5f)) {
                if (overDb >= (kKneeDb * 0.5f)) {
                    gainReductionDb = overDb * kInvRatioSlope;
                } else {
                    const float x = overDb + kKneeDb * 0.5f;
                    gainReductionDb = kInvRatioSlope * (x * x) / (2.0f * kKneeDb);
                }
            }

            const float targetGain = std::pow(10.0f, -gainReductionDb / 20.0f);
            const float alpha = (targetGain < m_compGain) ? kAttackAlpha : kReleaseAlpha;
            m_compGain += alpha * (targetGain - m_compGain);

            const float totalGain = m_compGain * kMakeupGain;
            auto softLimit = [kLimitCeiling](float s) -> float {
                if (std::fabs(s) <= kLimitCeiling) {
                    return s;
                }
                const float sign = (s >= 0.0f) ? 1.0f : -1.0f;
                const float excess = std::fabs(s) - kLimitCeiling;
                return sign * (kLimitCeiling + 0.08f * std::tanh(excess / 0.08f));
            };

            interleavedStereo[i * 2 + 0] = softLimit(l * totalGain);
            interleavedStereo[i * 2 + 1] = softLimit(r * totalGain);
        }
    }
}

bool StudioVoiceProcessor::RunSelfTest(std::string& outDetails) {
    constexpr size_t kChunk = 480; // 10 ms @ 48 kHz
    std::vector<float> buf(kChunk * 2, 0.0f);

    // Test 1: 80 Hz High-Pass Filter attenuates 40 Hz sub-rumble >= 10 dB
    StudioVoiceProcessor hpfProc;
    StudioVoiceConfig hpfCfg;
    hpfCfg.enabled = true;
    hpfCfg.highPass80Hz = true;
    hpfCfg.spectralDenoise = false;
    hpfCfg.studioEq = false;
    hpfCfg.compressor = false;

    double phase40 = 0.0;
    const double dPhase40 = kTwoPi * 40.0 / kSampleRate;
    float inRmsDb = -60.0f;
    float outRmsDb = -60.0f;
    for (int t = 0; t < 20; ++t) {
        for (size_t i = 0; i < kChunk; ++i) {
            const float s = 0.25f * static_cast<float>(std::sin(phase40));
            buf[i * 2 + 0] = s;
            buf[i * 2 + 1] = s;
            phase40 += dPhase40;
        }
        if (t == 19) {
            inRmsDb = ComputeRmsDb(buf.data(), kChunk);
        }
        hpfProc.Process(buf.data(), kChunk, hpfCfg);
        if (t == 19) {
            outRmsDb = ComputeRmsDb(buf.data(), kChunk);
        }
    }
    const float hpfAttenDb = inRmsDb - outRmsDb;
    const bool hpfOk = (hpfAttenDb >= 10.0f);

    // Test 2: Spectral Denoiser adapts to stationary noise (>= 10 dB reduction) and preserves vocal signal
    StudioVoiceProcessor denProc;
    StudioVoiceConfig denCfg;
    denCfg.enabled = true;
    denCfg.highPass80Hz = false;
    denCfg.spectralDenoise = true;
    denCfg.denoiseStrength = 0.85f;
    denCfg.studioEq = false;
    denCfg.compressor = false;

    uint32_t rng = 0x12345678u;
    auto nextWhite = [&rng]() -> float {
        rng = rng * 1664525u + 1013904223u;
        const float u = static_cast<float>((rng >> 8) & 0xFFFFu) / 32768.0f - 1.0f;
        return u * 0.07f; // ~ -27 dBFS stationary broadband noise
    };

    float noiseInDb = -60.0f;
    float noiseOutDb = -60.0f;
    for (int t = 0; t < 45; ++t) {
        for (size_t i = 0; i < kChunk; ++i) {
            const float s = nextWhite();
            buf[i * 2 + 0] = s;
            buf[i * 2 + 1] = s;
        }
        if (t == 44) {
            noiseInDb = ComputeRmsDb(buf.data(), kChunk);
        }
        denProc.Process(buf.data(), kChunk, denCfg);
        if (t == 44) {
            noiseOutDb = ComputeRmsDb(buf.data(), kChunk);
        }
    }
    const float noiseAttenDb = noiseInDb - noiseOutDb;

    // Inject speech-like harmonics (440 Hz + 1320 Hz @ ~-12 dBFS) on top of the noise floor
    double p440 = 0.0, p1320 = 0.0;
    const double dp440 = kTwoPi * 440.0 / kSampleRate;
    const double dp1320 = kTwoPi * 1320.0 / kSampleRate;
    float speechOutDb = -60.0f;
    for (int t = 0; t < 10; ++t) {
        for (size_t i = 0; i < kChunk; ++i) {
            const float speech = 0.22f * static_cast<float>(std::sin(p440)) +
                                 0.10f * static_cast<float>(std::sin(p1320));
            const float s = speech + nextWhite();
            buf[i * 2 + 0] = s;
            buf[i * 2 + 1] = s;
            p440 += dp440;
            p1320 += dp1320;
        }
        denProc.Process(buf.data(), kChunk, denCfg);
        if (t == 9) {
            speechOutDb = ComputeRmsDb(buf.data(), kChunk);
        }
    }
    const float snrGainDb = speechOutDb - noiseOutDb;
    const bool denoiseOk = (noiseAttenDb >= 10.0f) && (snrGainDb >= 10.0f);

    // Test 3: Full Broadcast Chain (HPF + Denoise + EQ + Compressor) produces finite compressed output
    StudioVoiceProcessor fullProc;
    StudioVoiceConfig fullCfg;
    fullCfg.enabled = true;
    fullCfg.highPass80Hz = true;
    fullCfg.spectralDenoise = true;
    fullCfg.denoiseStrength = 0.75f;
    fullCfg.studioEq = true;
    fullCfg.compressor = true;

    bool allFinite = true;
    float maxOutSample = 0.0f;
    for (int t = 0; t < 15; ++t) {
        for (size_t i = 0; i < kChunk; ++i) {
            const float s = 0.85f * static_cast<float>(std::sin(p440)) + nextWhite() * 0.2f;
            buf[i * 2 + 0] = s;
            buf[i * 2 + 1] = s;
            p440 += dp440;
        }
        fullProc.Process(buf.data(), kChunk, fullCfg);
        for (float v : buf) {
            if (!std::isfinite(v)) {
                allFinite = false;
            } else {
                maxOutSample = (std::max)(maxOutSample, std::fabs(v));
            }
        }
    }
    const bool compOk = allFinite && (maxOutSample <= 1.0f) && (maxOutSample > 0.2f);

    // Test 4: Quiet Speech Preservation (-40 dBFS vocal sine over -62 dBFS room noise)
    // Verifies that quiet voices are boosted rather than suppressed as noise.
    StudioVoiceProcessor quietProc;
    StudioVoiceConfig quietCfg;
    quietCfg.enabled = true;
    quietCfg.highPass80Hz = true;
    quietCfg.spectralDenoise = true;
    quietCfg.denoiseStrength = 0.75f;
    quietCfg.studioEq = true;
    quietCfg.compressor = true;

    for (int t = 0; t < 40; ++t) {
        for (size_t i = 0; i < kChunk; ++i) {
            const float n = nextWhite() * 0.02f; // ~ -61 dBFS room floor
            buf[i * 2 + 0] = n;
            buf[i * 2 + 1] = n;
        }
        quietProc.Process(buf.data(), kChunk, quietCfg);
    }

    float quietOutDb = -120.0f;
    for (int t = 0; t < 15; ++t) {
        for (size_t i = 0; i < kChunk; ++i) {
            const float quietSpeech = 0.01414f * static_cast<float>(std::sin(p440)); // -40 dBFS RMS
            const float n = nextWhite() * 0.02f;
            buf[i * 2 + 0] = quietSpeech + n;
            buf[i * 2 + 1] = quietSpeech + n;
            p440 += dp440;
        }
        quietProc.Process(buf.data(), kChunk, quietCfg);
        if (t == 14) {
            quietOutDb = ComputeRmsDb(buf.data(), kChunk);
        }
    }
    const bool quietVoiceOk = (quietOutDb >= -36.0f);
    const bool pass = hpfOk && denoiseOk && compOk && quietVoiceOk;

    std::ostringstream oss;
    oss << (pass ? "PASS" : "FAIL")
        << " (hpf40HzAttenDb=" << hpfAttenDb
        << ", noiseAttenDb=" << noiseAttenDb
        << ", speechOutDb=" << speechOutDb
        << ", snrDeltaDb=" << snrGainDb
        << ", quietVoiceOutDb=" << quietOutDb
        << ", compPeak=" << maxOutSample << ")";
    outDetails = oss.str();
    return pass;
}

} // namespace obslite
