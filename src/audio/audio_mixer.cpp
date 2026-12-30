#include "audio/audio_mixer.h"
#include "audio/studio_dsp.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace obslite {

namespace {

constexpr float kMinMeterDb = -60.0f;
constexpr float kMaxMeterDb = 0.0f;
constexpr float kTickDurationSec = 0.010f; // 10 ms (480 frames @ 48 kHz)
constexpr uint32_t kPeakHoldTicks = 30;    // 30 * 10 ms = 300 ms OBS peak hold
constexpr float kPeakFalloffDbPerSec = 20.0f;
constexpr float kRmsAttackTauSec = 0.030f;
constexpr float kRmsReleaseTauSec = 0.160f;

constexpr size_t kMaxDriftBufferFrames = 4800;       // 100 ms @ 48 kHz
constexpr size_t kTargetKeepAfterSkipFrames = 960; // 20 ms headroom before reading 480 frames

constexpr float kGateAttackTauSec = 0.005f;        // ~15 ms settling (10 ms tick ramps ~86.5% up)
constexpr float kGateReleaseTauSec = 0.040f;       // ~120 ms smooth decay to 0.0f
constexpr uint32_t kGateHoldTicks = 18;            // 18 * 10 ms = 180 ms hold
constexpr float kGateHysteresisGapDb = 2.0f;

constexpr float kDuckAttackTauSec = 0.012f;        // ~35 ms fast sidechain ducking attack
constexpr float kDuckReleaseTauSec = 0.135f;       // ~400 ms smooth sidechain recovery
constexpr uint32_t kHotPlugRecoveryTicks = 150;    // 150 * 10 ms = 1.5 s recovery cadence

inline float SanitizeSample(float s) {
    return std::isfinite(s) ? s : 0.0f;
}

inline float ComputePerceptualGain(float volume, bool muted) {
    if (muted || !std::isfinite(volume) || volume <= 0.001f) {
        return 0.0f;
    }
    const float clamped = std::clamp(volume, 0.0f, 1.5f);
    return clamped * clamped * clamped; // Cubic OBS-like perceptual curve (1.0 -> 0 dB, 1.5 -> +10.5 dB)
}

inline float LinearToMeterDb(float linearVal) {
    const float safeVal = std::isfinite(linearVal) ? (std::max)(linearVal, 1e-3f) : 1e-3f;
    return std::clamp(20.0f * std::log10(safeVal), kMinMeterDb, kMaxMeterDb);
}

inline float ComputePerSampleAlpha(float tauSec) {
    if (tauSec <= 0.0f) {
        return 1.0f;
    }
    return 1.0f - std::exp(-1.0f / (tauSec * static_cast<float>(kAudioSampleRate)));
}

inline float ComputeBlockPeakDb(const float* interleavedStereo, size_t frameCount) {
    float maxPeak = 0.0f;
    const size_t totalSamples = frameCount * kAudioChannels;
    for (size_t i = 0; i < totalSamples; ++i) {
        const float absVal = std::fabs(SanitizeSample(interleavedStereo[i]));
        if (absVal > maxPeak) {
            maxPeak = absVal;
        }
    }
    return 20.0f * std::log10((std::max)(maxPeak, 1e-6f));
}

inline float TransparentSoftLimit(float sample) {
    const float finite = SanitizeSample(sample);
    constexpr float kLinearCeiling = 0.84f; // -1.5 dBFS: 100% transparent linear speech
    constexpr float kHeadroom = 0.145f;
    const float absVal = std::fabs(finite);
    if (absVal <= kLinearCeiling) {
        return finite;
    }
    const float sign = (finite >= 0.0f) ? 1.0f : -1.0f;
    return sign * (kLinearCeiling + kHeadroom * std::tanh((absVal - kLinearCeiling) / kHeadroom));
}

inline int16_t FloatToInt16SoftLimited(float sample) {
    const float limited = TransparentSoftLimit(sample);
    const float scaled = std::clamp(limited * 32767.0f, -32767.0f, 32767.0f);
    return static_cast<int16_t>(std::lround(scaled));
}

struct NoiseGateProcessor {
    float gateGain = 0.0f;
    uint32_t holdTicksRemaining = 0;
    bool gateOpen = false;

    void Reset(bool gateEnabled) {
        gateGain = gateEnabled ? 0.0f : 1.0f;
        holdTicksRemaining = 0;
        gateOpen = !gateEnabled;
    }

    float Process(
        float* interleavedStereo,
        size_t frameCount,
        bool gateEnabled,
        float gateOpenDb,
        float gateCloseDb,
        bool micMuted) {
        const float rawPeakDb = ComputeBlockPeakDb(interleavedStereo, frameCount);

        float targetGain = 1.0f;
        if (!gateEnabled) {
            gateOpen = !micMuted;
            holdTicksRemaining = 0;
            targetGain = 1.0f;
        } else {
            const float openDb = std::isfinite(gateOpenDb) ? gateOpenDb : -36.0f;
            const float requestedCloseDb = std::isfinite(gateCloseDb) ? gateCloseDb : -42.0f;
            const float closeDb = (std::min)(requestedCloseDb, openDb - kGateHysteresisGapDb);

            if (micMuted) {
                gateOpen = false;
                holdTicksRemaining = 0;
                targetGain = 0.0f;
            } else if (!gateOpen) {
                if (rawPeakDb >= openDb) {
                    gateOpen = true;
                    holdTicksRemaining = kGateHoldTicks;
                    targetGain = 1.0f;
                } else {
                    holdTicksRemaining = 0;
                    targetGain = 0.0f;
                }
            } else {
                if (rawPeakDb >= closeDb) {
                    holdTicksRemaining = kGateHoldTicks;
                    targetGain = 1.0f;
                } else if (holdTicksRemaining > 0) {
                    --holdTicksRemaining;
                    targetGain = 1.0f;
                } else {
                    gateOpen = false;
                    targetGain = 0.0f;
                }
            }
        }

        static const float kAttackAlpha = ComputePerSampleAlpha(kGateAttackTauSec);
        static const float kReleaseAlpha = ComputePerSampleAlpha(kGateReleaseTauSec);
        const float alpha = (targetGain >= gateGain) ? kAttackAlpha : kReleaseAlpha;

        for (size_t i = 0; i < frameCount; ++i) {
            gateGain += alpha * (targetGain - gateGain);
            if (targetGain == 0.0f && gateGain < 1e-6f) {
                gateGain = 0.0f;
            } else if (targetGain == 1.0f && gateGain > 0.99999f) {
                gateGain = 1.0f;
            }
            interleavedStereo[i * 2 + 0] *= gateGain;
            interleavedStereo[i * 2 + 1] *= gateGain;
        }

        return rawPeakDb;
    }
};

struct SidechainDuckProcessor {
    float duckGain = 1.0f;

    void Reset() {
        duckGain = 1.0f;
    }

    float Process(
        float* interleavedStereo,
        size_t frameCount,
        bool shouldDuck,
        float duckAmountDb) {
        float targetGain = 1.0f;
        if (shouldDuck) {
            const float safeDb = std::isfinite(duckAmountDb)
                ? std::clamp(duckAmountDb, -24.0f, -2.0f)
                : -8.0f;
            targetGain = std::pow(10.0f, safeDb / 20.0f);
        }

        static const float kAttackAlpha = ComputePerSampleAlpha(kDuckAttackTauSec);
        static const float kReleaseAlpha = ComputePerSampleAlpha(kDuckReleaseTauSec);
        const float alpha = (targetGain < duckGain) ? kAttackAlpha : kReleaseAlpha;

        for (size_t i = 0; i < frameCount; ++i) {
            duckGain += alpha * (targetGain - duckGain);
            if (targetGain == 1.0f && duckGain > 0.9995f) {
                duckGain = 1.0f;
            }
            interleavedStereo[i * 2 + 0] *= duckGain;
            interleavedStereo[i * 2 + 1] *= duckGain;
        }

        if (duckGain >= 0.9995f) {
            return 0.0f;
        }
        return 20.0f * std::log10((std::max)(duckGain, 1e-4f));
    }
};

struct StereoBiquadNotch {
    float b0 = 1.0f, b1 = 0.0f, b2 = 1.0f;
    float a1 = 0.0f, a2 = 0.0f;
    float z1L = 0.0f, z2L = 0.0f;
    float z1R = 0.0f, z2R = 0.0f;

    void Configure(float freqHz, float q = 3.5f) {
        const float safeFreq = std::clamp(freqHz, 80.0f, 20000.0f);
        const float safeQ = (std::max)(0.5f, q);
        const double w0 = 2.0 * 3.14159265358979323846 * static_cast<double>(safeFreq) / static_cast<double>(kAudioSampleRate);
        const double cosW0 = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * static_cast<double>(safeQ));
        const double invA0 = 1.0 / (1.0 + alpha);

        b0 = static_cast<float>(1.0 * invA0);
        b1 = static_cast<float>((-2.0 * cosW0) * invA0);
        b2 = static_cast<float>(1.0 * invA0);
        a1 = static_cast<float>((-2.0 * cosW0) * invA0);
        a2 = static_cast<float>((1.0 - alpha) * invA0);
    }

    void ResetState() {
        z1L = z2L = 0.0f;
        z1R = z2R = 0.0f;
    }

    void ProcessSample(float inL, float inR, float& outL, float& outR) {
        const float yL = b0 * inL + z1L;
        z1L = b1 * inL - a1 * yL + z2L;
        z2L = b2 * inL - a2 * yL;
        outL = yL;

        const float yR = b0 * inR + z1R;
        z1R = b1 * inR - a1 * yR + z2R;
        z2R = b2 * inR - a2 * yR;
        outR = yR;
    }
};

struct PrivateCueSuppressor {
    StereoBiquadNotch n1a, n1b, n2a, n2b;
    uint32_t lastSeq = 0;
    uint32_t totalTicks = 0;
    uint32_t ticksRemaining = 0;

    void Reset() {
        n1a.ResetState();
        n1b.ResetState();
        n2a.ResetState();
        n2b.ResetState();
        totalTicks = 0;
        ticksRemaining = 0;
    }

    void Arm(float f1Hz, float f2Hz, uint32_t durationMs) {
        n1a.Configure(f1Hz, 3.5f);
        n1b.Configure(f1Hz, 3.5f);
        n2a.Configure(f2Hz, 3.5f);
        n2b.Configure(f2Hz, 3.5f);
        Reset();
        const uint32_t windowTicks = std::clamp((durationMs + 260u) / 10u, 20u, 60u);
        totalTicks = windowTicks;
        ticksRemaining = windowTicks;
    }

    void Process(
        float* interleavedStereo,
        size_t frameCount,
        uint32_t cueSeq,
        float f1Hz,
        float f2Hz,
        uint32_t durationMs,
        bool selfExcluded) {
        if (selfExcluded) {
            lastSeq = cueSeq;
            ticksRemaining = 0;
            return;
        }
        if (cueSeq != lastSeq && cueSeq != 0) {
            lastSeq = cueSeq;
            Arm(f1Hz, f2Hz, durationMs);
        }
        if (ticksRemaining == 0 || frameCount == 0) {
            return;
        }

        std::array<float, kAudioFramesPer10Ms * kAudioChannels> notched{};
        double rawEnergy = 0.0;
        double notchedEnergy = 0.0;

        for (size_t i = 0; i < frameCount; ++i) {
            const float inL = SanitizeSample(interleavedStereo[i * 2 + 0]);
            const float inR = SanitizeSample(interleavedStereo[i * 2 + 1]);
            rawEnergy += static_cast<double>(inL) * inL + static_cast<double>(inR) * inR;

            float xL = inL, xR = inR;
            n1a.ProcessSample(xL, xR, xL, xR);
            n1b.ProcessSample(xL, xR, xL, xR);
            n2a.ProcessSample(xL, xR, xL, xR);
            n2b.ProcessSample(xL, xR, xL, xR);

            notched[i * 2 + 0] = xL;
            notched[i * 2 + 1] = xR;
            notchedEnergy += static_cast<double>(xL) * xL + static_cast<double>(xR) * xR;
        }

        float extraScale = 1.0f;
        if (rawEnergy > 1e-9 && notchedEnergy < rawEnergy * 0.12) {
            // Narrowband private cue dominated a quiet desktop: squash residual completely.
            extraScale = 0.002f;
        }

        const bool isTail = (ticksRemaining == 1);
        const size_t releaseFade = (std::min<size_t>)(frameCount, 64);

        for (size_t i = 0; i < frameCount; ++i) {
            float wet = 1.0f;
            if (isTail && i >= frameCount - releaseFade) {
                const size_t rem = frameCount - i;
                wet = static_cast<float>(rem) / static_cast<float>(releaseFade);
            }
            const float targetL = notched[i * 2 + 0] * extraScale;
            const float targetR = notched[i * 2 + 1] * extraScale;
            interleavedStereo[i * 2 + 0] = interleavedStereo[i * 2 + 0] * (1.0f - wet) + targetL * wet;
            interleavedStereo[i * 2 + 1] = interleavedStereo[i * 2 + 1] * (1.0f - wet) + targetR * wet;
        }

        --ticksRemaining;
    }
};

double ComputeGoertzelPowerDb(const std::vector<float>& monoSamples, double targetFreqHz) {
    if (monoSamples.empty()) {
        return -120.0;
    }
    const double omega = 2.0 * 3.14159265358979323846 * targetFreqHz / static_cast<double>(kAudioSampleRate);
    const double coeff = 2.0 * std::cos(omega);
    double sPrev = 0.0;
    double sPrev2 = 0.0;
    for (float x : monoSamples) {
        const double s = static_cast<double>(x) + coeff * sPrev - sPrev2;
        sPrev2 = sPrev;
        sPrev = s;
    }
    const double power = sPrev2 * sPrev2 + sPrev * sPrev - coeff * sPrev * sPrev2;
    const double normMag = std::sqrt((std::max)(0.0, power)) / (static_cast<double>(monoSamples.size()) * 0.5);
    return 20.0 * std::log10((std::max)(normMag, 1e-6));
}

bool RunDspUnitCheck(std::ostringstream& oss) {
    constexpr size_t kSamples = kAudioFramesPer10Ms * kAudioChannels;
    std::array<float, kSamples> micBuf{};
    std::array<float, kSamples> deskBuf{};

    // 1) Noise Gate: pure silence stays gated (gateOpen == false, output == 0.0f).
    NoiseGateProcessor gate;
    gate.Reset(true);
    for (int t = 0; t < 5; ++t) {
        micBuf.fill(0.0f);
        gate.Process(micBuf.data(), kAudioFramesPer10Ms, true, -36.0f, -42.0f, false);
    }
    const bool silenceClosed = !gate.gateOpen && (gate.gateGain == 0.0f);

    // 2) Noise Gate: speech-level signal (-12 dB) opens gate smoothly.
    for (int t = 0; t < 3; ++t) {
        micBuf.fill(0.25f);
        gate.Process(micBuf.data(), kAudioFramesPer10Ms, true, -36.0f, -42.0f, false);
    }
    const bool speechOpened = gate.gateOpen && (gate.gateGain > 0.9f);

    // 3) Noise Gate: holds 180 ms (18 ticks), then closes and attenuates silence.
    for (int t = 0; t < 18; ++t) {
        micBuf.fill(0.0f);
        gate.Process(micBuf.data(), kAudioFramesPer10Ms, true, -36.0f, -42.0f, false);
    }
    const bool heldDuringHold = gate.gateOpen;
    for (int t = 0; t < 30; ++t) {
        micBuf.fill(0.001f); // -60 dB floor noise below closeDb (-42 dB)
        gate.Process(micBuf.data(), kAudioFramesPer10Ms, true, -36.0f, -42.0f, false);
    }
    float gatedNoiseMax = 0.0f;
    for (float s : micBuf) {
        gatedNoiseMax = (std::max)(gatedNoiseMax, std::fabs(s));
    }
    const bool releasedAfterHold = !gate.gateOpen && (gatedNoiseMax < 1e-5f);

    // 4) Sidechain Ducking: leaves desktop unattenuated when inactive, ducks when mic triggers, releases back.
    SidechainDuckProcessor duck;
    duck.Reset();
    deskBuf.fill(0.5f);
    const float idleDuckDb = duck.Process(deskBuf.data(), kAudioFramesPer10Ms, false, -12.0f);
    const bool idleOk = (idleDuckDb == 0.0f) && (std::fabs(deskBuf[0] - 0.5f) < 1e-5f);

    float duckedDb = 0.0f;
    for (int t = 0; t < 6; ++t) {
        deskBuf.fill(0.5f);
        duckedDb = duck.Process(deskBuf.data(), kAudioFramesPer10Ms, true, -12.0f);
    }
    const bool duckTriggered = (duckedDb < -9.0f) && (deskBuf[kSamples - 1] < 0.20f);

    float releasedDb = -12.0f;
    for (int t = 0; t < 80; ++t) {
        deskBuf.fill(0.5f);
        releasedDb = duck.Process(deskBuf.data(), kAudioFramesPer10Ms, false, -12.0f);
    }
    const bool duckReleased = (releasedDb > -0.2f) && (deskBuf[kSamples - 1] > 0.48f);

    const bool gateOk = silenceClosed && speechOpened && heldDuringHold && releasedAfterHold;
    const bool duckOk = idleOk && duckTriggered && duckReleased;

    std::string studioDetails;
    const bool studioOk = StudioVoiceProcessor::RunSelfTest(studioDetails);

    // 5) PrivateCueSuppressor Check A: silent desktop + two-tone Hann-windowed cue -> >= 45 dB suppression
    constexpr double kTwoPiD = 6.28318530717958647692;
    constexpr size_t kCueTicks = 10; // 100 ms
    constexpr size_t kTotalCueFrames = kCueTicks * kAudioFramesPer10Ms;
    PrivateCueSuppressor cueSupp;
    cueSupp.Reset();
    double cueRawEnergy = 0.0;
    double cueSuppressedEnergy = 0.0;
    double phase = 0.0;
    for (size_t t = 0; t < kCueTicks; ++t) {
        for (size_t i = 0; i < kAudioFramesPer10Ms; ++i) {
            const size_t gIdx = t * kAudioFramesPer10Ms + i;
            const double prog = static_cast<double>(gIdx) / static_cast<double>(kTotalCueFrames - 1);
            const double env = 0.5 * (1.0 - std::cos(kTwoPiD * prog));
            const float f = (gIdx < kTotalCueFrames / 2) ? 880.0f : 1318.51f;
            phase += kTwoPiD * static_cast<double>(f) / static_cast<double>(kAudioSampleRate);
            const float s = static_cast<float>(std::sin(phase) * env * 0.40);
            deskBuf[i * 2 + 0] = s;
            deskBuf[i * 2 + 1] = s;
            cueRawEnergy += static_cast<double>(s) * s;
        }
        cueSupp.Process(deskBuf.data(), kAudioFramesPer10Ms, 1u, 880.0f, 1318.51f, 100u, false);
        for (size_t i = 0; i < kAudioFramesPer10Ms; ++i) {
            const float o = deskBuf[i * 2 + 0];
            cueSuppressedEnergy += static_cast<double>(o) * o;
        }
    }
    const double silentCueAttenDb = 10.0 * std::log10((std::max)(cueRawEnergy, 1e-12) / (std::max)(cueSuppressedEnergy, 1e-12));

    // Check B: broadband music (220 + 510 + 2400 Hz) + cue -> >= 35 dB cue notch & >= 0.85x music RMS
    PrivateCueSuppressor cueMusicSupp;
    cueMusicSupp.Reset();
    std::vector<float> musicRawHalf1, musicOutHalf1, musicRawHalf2, musicOutHalf2;
    double musicOnlyEnergy = 0.0;
    double musicOutEnergy = 0.0;
    double musicPhase1 = 0.0, musicPhase2 = 0.0, musicPhase3 = 0.0, cuePhase = 0.0;
    for (size_t t = 0; t < kCueTicks; ++t) {
        for (size_t i = 0; i < kAudioFramesPer10Ms; ++i) {
            const size_t gIdx = t * kAudioFramesPer10Ms + i;
            musicPhase1 += kTwoPiD * 220.0 / static_cast<double>(kAudioSampleRate);
            musicPhase2 += kTwoPiD * 510.0 / static_cast<double>(kAudioSampleRate);
            musicPhase3 += kTwoPiD * 2400.0 / static_cast<double>(kAudioSampleRate);
            const float m = 0.14f * static_cast<float>(std::sin(musicPhase1) + std::sin(musicPhase2) + std::sin(musicPhase3));

            const double prog = static_cast<double>(gIdx) / static_cast<double>(kTotalCueFrames - 1);
            const double env = 0.5 * (1.0 - std::cos(kTwoPiD * prog));
            const float cf = (gIdx < kTotalCueFrames / 2) ? 880.0f : 1318.51f;
            cuePhase += kTwoPiD * static_cast<double>(cf) / static_cast<double>(kAudioSampleRate);
            const float c = static_cast<float>(std::sin(cuePhase) * env * 0.40);

            deskBuf[i * 2 + 0] = m + c;
            deskBuf[i * 2 + 1] = m + c;
            musicOnlyEnergy += static_cast<double>(m) * m;
            if (t < 5) {
                musicRawHalf1.push_back(m + c);
            } else {
                musicRawHalf2.push_back(m + c);
            }
        }
        cueMusicSupp.Process(deskBuf.data(), kAudioFramesPer10Ms, 2u, 880.0f, 1318.51f, 100u, false);
        for (size_t i = 0; i < kAudioFramesPer10Ms; ++i) {
            const float o = deskBuf[i * 2 + 0];
            musicOutEnergy += static_cast<double>(o) * o;
            if (t < 5) {
                musicOutHalf1.push_back(o);
            } else {
                musicOutHalf2.push_back(o);
            }
        }
    }
    const double notch880Db = ComputeGoertzelPowerDb(musicRawHalf1, 880.0) - ComputeGoertzelPowerDb(musicOutHalf1, 880.0);
    const double notch1318Db = ComputeGoertzelPowerDb(musicRawHalf2, 1318.51) - ComputeGoertzelPowerDb(musicOutHalf2, 1318.51);
    const double musicRmsRatio = std::sqrt((std::max)(musicOutEnergy, 1e-12) / (std::max)(musicOnlyEnergy, 1e-12));
    const bool cueSuppOk = (silentCueAttenDb >= 45.0) && (notch880Db >= 35.0) && (notch1318Db >= 35.0) && (musicRmsRatio >= 0.85);

    oss << "[AudioSelfTest] DSP Check - NoiseGate: "
        << (gateOk ? "PASS" : "FAIL")
        << " (silenceClosed=" << (silenceClosed ? "true" : "false")
        << ", speechOpened=" << (speechOpened ? "true" : "false")
        << ", held180ms=" << (heldDuringHold ? "true" : "false")
        << ", released=" << (releasedAfterHold ? "true" : "false") << ")\n";
    oss << "[AudioSelfTest] DSP Check - SidechainDuck: "
        << (duckOk ? "PASS" : "FAIL")
        << " (idleOk=" << (idleOk ? "true" : "false")
        << ", duckedDb=" << duckedDb
        << ", releasedDb=" << releasedDb << ")\n";
    oss << "[AudioSelfTest] DSP Check - StudioVoice (Broadcast): " << studioDetails << "\n";
    oss << "[AudioSelfTest] DSP Check - PrivateCueSuppressor: "
        << (cueSuppOk ? "PASS" : "FAIL")
        << " (silentCueAttenDb=" << silentCueAttenDb
        << ", notch880Db=" << notch880Db
        << ", notch1318Db=" << notch1318Db
        << ", musicRmsRatio=" << musicRmsRatio << ")\n";

    return gateOk && duckOk && studioOk && cueSuppOk;
}

struct MeterBallistics {
    float peakHoldDbL = kMinMeterDb;
    float peakHoldDbR = kMinMeterDb;
    uint32_t holdTicksL = 0;
    uint32_t holdTicksR = 0;
    float rmsDbL = kMinMeterDb;
    float rmsDbR = kMinMeterDb;

    void Reset() {
        peakHoldDbL = kMinMeterDb;
        peakHoldDbR = kMinMeterDb;
        holdTicksL = 0;
        holdTicksR = 0;
        rmsDbL = kMinMeterDb;
        rmsDbR = kMinMeterDb;
    }

    static void UpdateChannel(
        float rawPeakDb,
        float rawRmsDb,
        float& peakHoldDb,
        uint32_t& holdTicks,
        float& rmsDb) {
        if (rawPeakDb >= peakHoldDb) {
            peakHoldDb = rawPeakDb;
            holdTicks = (rawPeakDb > kMinMeterDb) ? kPeakHoldTicks : 0;
        } else if (holdTicks > 0) {
            --holdTicks;
        } else {
            const float decayed = peakHoldDb - (kPeakFalloffDbPerSec * kTickDurationSec);
            peakHoldDb = std::clamp((std::max)(rawPeakDb, decayed), kMinMeterDb, kMaxMeterDb);
        }

        const float tau = (rawRmsDb > rmsDb) ? kRmsAttackTauSec : kRmsReleaseTauSec;
        const float alpha = 1.0f - std::exp(-kTickDurationSec / tau);
        rmsDb = std::clamp(rmsDb + alpha * (rawRmsDb - rmsDb), kMinMeterDb, kMaxMeterDb);
    }

    void ProcessStereoBlock(const float* interleavedStereo, size_t frameCount, AudioMeterState& outState) {
        float maxL = 0.0f;
        float maxR = 0.0f;
        double sumSqL = 0.0;
        double sumSqR = 0.0;

        for (size_t i = 0; i < frameCount; ++i) {
            const float l = interleavedStereo[i * 2 + 0];
            const float r = interleavedStereo[i * 2 + 1];
            const float absL = std::fabs(l);
            const float absR = std::fabs(r);
            if (absL > maxL) maxL = absL;
            if (absR > maxR) maxR = absR;
            sumSqL += static_cast<double>(l) * static_cast<double>(l);
            sumSqR += static_cast<double>(r) * static_cast<double>(r);
        }

        const float invFrames = (frameCount > 0) ? (1.0f / static_cast<float>(frameCount)) : 0.0f;
        const float rawRmsL = std::sqrt(static_cast<float>(sumSqL) * invFrames);
        const float rawRmsR = std::sqrt(static_cast<float>(sumSqR) * invFrames);

        UpdateChannel(LinearToMeterDb(maxL), LinearToMeterDb(rawRmsL), peakHoldDbL, holdTicksL, rmsDbL);
        UpdateChannel(LinearToMeterDb(maxR), LinearToMeterDb(rawRmsR), peakHoldDbR, holdTicksR, rmsDbR);

        outState.peakL.store(peakHoldDbL, std::memory_order_relaxed);
        outState.peakR.store(peakHoldDbR, std::memory_order_relaxed);
        outState.rmsL.store(rmsDbL, std::memory_order_relaxed);
        outState.rmsR.store(rmsDbR, std::memory_order_relaxed);
    }
};

void DrainStreamWithDriftControlAndGain(
    WasapiCaptureStream& stream,
    bool enabled,
    float gain,
    float* outStereo,
    size_t frameCount) {
    const size_t totalSamples = frameCount * kAudioChannels;
    if (!enabled || !stream.IsRunning()) {
        std::memset(outStereo, 0, totalSamples * sizeof(float));
        return;
    }

    const size_t avail = stream.AvailableFrames();
    if (avail > kMaxDriftBufferFrames) {
        stream.SkipFrames(avail - kTargetKeepAfterSkipFrames);
    }

    const size_t read = stream.ReadFrames(outStereo, frameCount);
    if (read < frameCount) {
        std::memset(
            outStereo + read * kAudioChannels,
            0,
            (frameCount - read) * kAudioChannels * sizeof(float));
    }

    if (gain == 0.0f) {
        std::memset(outStereo, 0, totalSamples * sizeof(float));
    } else if (gain != 1.0f) {
        for (size_t i = 0; i < totalSamples; ++i) {
            outStereo[i] = SanitizeSample(outStereo[i]) * gain;
        }
    } else {
        for (size_t i = 0; i < totalSamples; ++i) {
            outStereo[i] = SanitizeSample(outStereo[i]);
        }
    }
}

} // namespace

AudioEngine::~AudioEngine() {
    Stop();
}

std::vector<AudioDeviceInfo> AudioEngine::EnumPlaybackDevices() {
    return EnumerateAudioDevices(false);
}

std::vector<AudioDeviceInfo> AudioEngine::EnumCaptureDevices() {
    return EnumerateAudioDevices(true);
}

bool AudioEngine::Start(const AppConfig& cfg, AudioDataCallback onPcmChunk, std::string& outError) {
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    return StartLocked(cfg, std::move(onPcmChunk), outError);
}

void AudioEngine::Stop() {
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    StopLocked();
    m_callback = nullptr;
}

void AudioEngine::UpdateLevels(float desktopVol, bool desktopMuted, float micVol, bool micMuted) {
    m_desktopVol.store(std::clamp(desktopVol, 0.0f, 1.5f), std::memory_order_relaxed);
    m_desktopMuted.store(desktopMuted, std::memory_order_relaxed);
    m_micVol.store(std::clamp(micVol, 0.0f, 1.5f), std::memory_order_relaxed);
    m_micMuted.store(micMuted, std::memory_order_relaxed);
}

void AudioEngine::UpdateMicBoost(float boostDb) {
    const float safeDb = std::isfinite(boostDb) ? std::clamp(boostDb, 0.0f, 24.0f) : 6.0f;
    m_micGainBoostDb.store(safeDb, std::memory_order_relaxed);
}

void AudioEngine::UpdateDspSettings(
    bool gateEnabled,
    float gateOpenDb,
    float gateCloseDb,
    bool duckEnabled,
    float duckAmountDb) {
    const float safeOpenDb = std::isfinite(gateOpenDb) ? std::clamp(gateOpenDb, -64.0f, 0.0f) : -48.0f;
    const float safeCloseDb = std::isfinite(gateCloseDb)
        ? std::clamp(gateCloseDb, -66.0f, 0.0f)
        : -54.0f;
    const float safeDuckDb = std::isfinite(duckAmountDb)
        ? std::clamp(duckAmountDb, -24.0f, -2.0f)
        : -8.0f;

    m_micNoiseGateEnabled.store(gateEnabled, std::memory_order_relaxed);
    m_micGateOpenDb.store(safeOpenDb, std::memory_order_relaxed);
    m_micGateCloseDb.store((std::min)(safeCloseDb, safeOpenDb - kGateHysteresisGapDb), std::memory_order_relaxed);
    m_desktopDuckingEnabled.store(duckEnabled, std::memory_order_relaxed);
    m_desktopDuckAmountDb.store(safeDuckDb, std::memory_order_relaxed);
}

void AudioEngine::UpdateStudioVoiceSettings(
    bool enabled,
    bool spectralDenoise,
    float denoiseStrength,
    bool highPass80Hz,
    bool studioEq,
    bool compressor) {
    const float safeStrength = std::isfinite(denoiseStrength) ? std::clamp(denoiseStrength, 0.0f, 1.0f) : 0.75f;
    m_studioVoiceEnabled.store(enabled, std::memory_order_relaxed);
    m_studioSpectralDenoise.store(spectralDenoise, std::memory_order_relaxed);
    m_studioDenoiseStrength.store(safeStrength, std::memory_order_relaxed);
    m_studioHighPass80Hz.store(highPass80Hz, std::memory_order_relaxed);
    m_studioEq.store(studioEq, std::memory_order_relaxed);
    m_studioCompressor.store(compressor, std::memory_order_relaxed);
}

void AudioEngine::NotifyPrivateCuePlaying(float f1Hz, float f2Hz, uint32_t durationMs) {
    m_cueF1Hz.store(f1Hz, std::memory_order_relaxed);
    m_cueF2Hz.store(f2Hz, std::memory_order_relaxed);
    m_cueDurMs.store(durationMs, std::memory_order_relaxed);
    m_cueSeq.fetch_add(1u, std::memory_order_release);
}

bool AudioEngine::RestartDevices(const AppConfig& cfg, std::string& outError) {
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    const bool wasMonitorOn = m_micMonitorActive.load(std::memory_order_acquire);
    AudioDataCallback savedCallback = m_callback;
    StopLocked();
    const bool ok = StartLocked(cfg, std::move(savedCallback), outError);
    if (ok && wasMonitorOn) {
        std::string monErr;
        (void)SetMicMonitorEnabledLocked(true, &monErr);
    }
    return ok;
}

void AudioEngine::SetStandby(bool standby) {
    if (standby && m_micMonitorActive.load(std::memory_order_acquire)) {
        (void)SetMicMonitorEnabled(false, nullptr);
    }
    const bool prev = m_standby.exchange(standby, std::memory_order_acq_rel);
    if (!standby && prev && m_wakeEvent != nullptr) {
        ::SetEvent(static_cast<HANDLE>(m_wakeEvent));
    }
}

bool AudioEngine::SetMicMonitorEnabled(bool enabled, std::string* outError) {
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    return SetMicMonitorEnabledLocked(enabled, outError);
}

bool AudioEngine::SetMicMonitorEnabledLocked(bool enabled, std::string* outError) {
    if (outError) {
        outError->clear();
    }
    if (!enabled) {
        StopMicMonitorLocked();
        return true;
    }

    if (!m_running.load(std::memory_order_acquire)) {
        if (outError) {
            *outError = "Ses motoru aktif degil.";
        }
        return false;
    }

    if (m_micMonitorActive.load(std::memory_order_acquire) &&
        m_micMonitorStream.IsRunning() &&
        !m_micMonitorStream.IsDisconnected()) {
        return true;
    }

    StopMicMonitorLocked();

    // Ensure mixer thread is awake when starting mic monitoring.
    if (m_standby.exchange(false, std::memory_order_acq_rel) && m_wakeEvent != nullptr) {
        ::SetEvent(static_cast<HANDLE>(m_wakeEvent));
    }

    std::string renderErr;
    if (!m_micMonitorStream.Start(m_savedDesktopId, renderErr)) {
        if (outError) {
            *outError = renderErr;
        }
        return false;
    }

    m_micMonitorActive.store(true, std::memory_order_release);
    return true;
}

void AudioEngine::StopMicMonitorLocked() {
    m_micMonitorActive.store(false, std::memory_order_release);
    while (m_monitorPushInFlight.load(std::memory_order_acquire) > 0) {
        std::this_thread::yield();
    }
    m_micMonitorStream.Stop();
}

bool AudioEngine::IsMicMonitorEnabled() const {
    return m_micMonitorActive.load(std::memory_order_acquire) &&
           m_micMonitorStream.IsRunning() &&
           !m_micMonitorStream.IsDisconnected();
}

bool AudioEngine::ApplyLiveAudioConfig(const AppConfig& cfg, std::string* outError) {
    if (outError) {
        outError->clear();
    }

    UpdateLevels(cfg.desktopVolume, cfg.desktopMuted, cfg.micVolume, cfg.micMuted);
    UpdateMicBoost(cfg.micGainBoostDb);
    UpdateDspSettings(
        cfg.micNoiseGateEnabled,
        cfg.micGateOpenDb,
        cfg.micGateCloseDb,
        cfg.desktopDuckingEnabled,
        cfg.desktopDuckAmountDb);
    UpdateStudioVoiceSettings(
        cfg.studioVoiceEnabled,
        cfg.micSpectralDenoise,
        cfg.micDenoiseStrength,
        cfg.micHighPass80Hz,
        cfg.micStudioEq,
        cfg.micCompressor);

    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    if (!m_running.load(std::memory_order_acquire)) {
        return true;
    }

    const bool topologyChanged =
        (cfg.desktopDeviceId != m_savedDesktopId ||
         cfg.micDeviceId != m_savedMicId ||
         cfg.captureDesktopAudio != m_captureDesktop.load(std::memory_order_relaxed) ||
         cfg.captureMicAudio != m_captureMic.load(std::memory_order_relaxed));

    if (!topologyChanged) {
        return true;
    }

    const bool wasMonitorOn = m_micMonitorActive.load(std::memory_order_acquire);
    AudioDataCallback savedCallback = m_callback;
    StopLocked();

    std::string restartErr;
    const bool ok = StartLocked(cfg, std::move(savedCallback), restartErr);
    if (!ok && outError) {
        *outError = restartErr;
    }
    if (ok && wasMonitorOn) {
        std::string monErr;
        if (!SetMicMonitorEnabledLocked(true, &monErr) && outError && outError->empty()) {
            *outError = monErr;
        }
    }
    return ok;
}

const AudioMeterState& AudioEngine::GetDesktopMeter() const {
    return m_desktopMeter;
}

const AudioMeterState& AudioEngine::GetMicMeter() const {
    return m_micMeter;
}

bool AudioEngine::IsMicGateOpen() const {
    return m_micGateOpen.load(std::memory_order_relaxed);
}

bool AudioEngine::IsMicStreamRunning() const {
    return m_micStream.IsRunning() && !m_micStream.IsDisconnected();
}

float AudioEngine::GetActiveDuckDb() const {
    return m_activeDuckDb.load(std::memory_order_relaxed);
}

float AudioEngine::GetStudioDenoiseReductionDb() const {
    return m_studioDenoiseDb.load(std::memory_order_relaxed);
}

bool AudioEngine::StartLocked(const AppConfig& cfg, AudioDataCallback onPcmChunk, std::string& outError) {
    StopLocked();

    outError.clear();
    m_callback = std::move(onPcmChunk);

    m_savedDesktopId = cfg.desktopDeviceId;
    m_savedMicId = cfg.micDeviceId;

    UpdateLevels(cfg.desktopVolume, cfg.desktopMuted, cfg.micVolume, cfg.micMuted);
    UpdateMicBoost(cfg.micGainBoostDb);
    UpdateDspSettings(
        cfg.micNoiseGateEnabled,
        cfg.micGateOpenDb,
        cfg.micGateCloseDb,
        cfg.desktopDuckingEnabled,
        cfg.desktopDuckAmountDb);
    UpdateStudioVoiceSettings(
        cfg.studioVoiceEnabled,
        cfg.micSpectralDenoise,
        cfg.micDenoiseStrength,
        cfg.micHighPass80Hz,
        cfg.micStudioEq,
        cfg.micCompressor);
    m_captureDesktop.store(cfg.captureDesktopAudio, std::memory_order_relaxed);
    m_captureMic.store(cfg.captureMicAudio, std::memory_order_relaxed);

    m_micGateOpen.store(!cfg.micNoiseGateEnabled && !cfg.micMuted, std::memory_order_relaxed);
    m_activeDuckDb.store(0.0f, std::memory_order_relaxed);
    m_studioDenoiseDb.store(0.0f, std::memory_order_relaxed);
    m_desktopMeter.Reset();
    m_micMeter.Reset();

    std::string desktopErr;
    bool desktopStarted = true;
    if (cfg.captureDesktopAudio) {
        desktopStarted = m_desktopStream.Start(m_savedDesktopId, true, desktopErr);
    }

    std::string micErr;
    bool micStarted = true;
    if (cfg.captureMicAudio) {
        micStarted = m_micStream.Start(m_savedMicId, false, micErr);
    }

    // Allow mixer thread to start even if one or both audio endpoints are currently unavailable
    // (e.g., PC without a microphone or unplugged headset). Hot-plug recovery polls every 1.5 s.
    if (cfg.captureDesktopAudio && cfg.captureMicAudio && !desktopStarted && !micStarted) {
        outError = "Ses aygiti bulunamadi (" + desktopErr + "; " + micErr + ")";
    } else if (cfg.captureDesktopAudio && !desktopStarted && !cfg.captureMicAudio) {
        outError = "Masaustu ses hatasi: " + desktopErr;
    } else if (cfg.captureMicAudio && !micStarted && !cfg.captureDesktopAudio) {
        outError = "Mikrofon hatasi: " + micErr;
    }

    HANDLE stopEv = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE wakeEv = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (stopEv == nullptr || wakeEv == nullptr) {
        if (stopEv != nullptr) ::CloseHandle(stopEv);
        if (wakeEv != nullptr) ::CloseHandle(wakeEv);
        m_desktopStream.Stop();
        m_micStream.Stop();
        outError = "Failed to create audio mixer control events.";
        return false;
    }
    m_stopEvent = stopEv;
    m_wakeEvent = wakeEv;

    m_standby.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_mixerThread = std::thread(&AudioEngine::MixerThreadProc, this);
    return true;
}

void AudioEngine::StopLocked() {
    StopMicMonitorLocked();
    m_standby.store(false, std::memory_order_release);
    if (m_stopEvent != nullptr) {
        ::SetEvent(static_cast<HANDLE>(m_stopEvent));
    }
    if (m_mixerThread.joinable()) {
        m_mixerThread.join();
    }
    if (m_stopEvent != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_stopEvent));
        m_stopEvent = nullptr;
    }
    if (m_wakeEvent != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_wakeEvent));
        m_wakeEvent = nullptr;
    }

    m_desktopStream.Stop();
    m_micStream.Stop();

    m_running.store(false, std::memory_order_release);
    m_micGateOpen.store(
        !m_micNoiseGateEnabled.load(std::memory_order_relaxed) &&
        !m_micMuted.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    m_activeDuckDb.store(0.0f, std::memory_order_relaxed);
    m_studioDenoiseDb.store(0.0f, std::memory_order_relaxed);
    m_desktopMeter.Reset();
    m_micMeter.Reset();
}

void AudioEngine::MixerThreadProc() {
    ScopedComApartment comGuard(true);
    ScopedMmcssThread mmcssGuard(L"Pro Audio");

    HANDLE hTimer = ::CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    struct TimerGuard {
        HANDLE timer = nullptr;
        ~TimerGuard() {
            if (timer != nullptr) {
                ::CloseHandle(timer);
            }
        }
    } timerGuard{hTimer};

    LARGE_INTEGER qpcFreqLi{};
    ::QueryPerformanceFrequency(&qpcFreqLi);
    const int64_t qpcFreq = (std::max<int64_t>)(1, qpcFreqLi.QuadPart);

    LARGE_INTEGER startQpcLi{};
    ::QueryPerformanceCounter(&startQpcLi);
    int64_t anchorQpc = startQpcLi.QuadPart;
    uint64_t tickIndex = 0;
    uint32_t recoveryTickCounter = 0;

    std::array<float, kAudioFramesPer10Ms * kAudioChannels> desktopFloat{};
    std::array<float, kAudioFramesPer10Ms * kAudioChannels> micFloat{};
    std::array<float, kAudioFramesPer10Ms * kAudioChannels> monitorFloat{};
    std::array<int16_t, kAudioFramesPer10Ms * kAudioChannels> mixedPcm{};
    std::array<int16_t, kAudioFramesPer10Ms * kAudioChannels> micPcm{};

    MeterBallistics desktopBallistics;
    MeterBallistics micBallistics;
    StudioVoiceProcessor studioVoice;
    NoiseGateProcessor noiseGate;
    SidechainDuckProcessor sidechainDuck;
    PrivateCueSuppressor privateCueSuppressor;
    studioVoice.Reset();
    noiseGate.Reset(m_micNoiseGateEnabled.load(std::memory_order_relaxed));
    sidechainDuck.Reset();
    privateCueSuppressor.Reset();

    const HANDLE stopEvent = static_cast<HANDLE>(m_stopEvent);
    const HANDLE wakeEvent = static_cast<HANDLE>(m_wakeEvent);

    for (;;) {
        if (m_standby.load(std::memory_order_acquire)) {
            const bool gateEnOnSleep = m_micNoiseGateEnabled.load(std::memory_order_relaxed);
            m_desktopMeter.Reset();
            m_micMeter.Reset();
            desktopBallistics.Reset();
            micBallistics.Reset();
            studioVoice.Reset();
            noiseGate.Reset(gateEnOnSleep);
            sidechainDuck.Reset();
            m_micGateOpen.store(
                !gateEnOnSleep && !m_micMuted.load(std::memory_order_relaxed),
                std::memory_order_relaxed);
            m_activeDuckDb.store(0.0f, std::memory_order_relaxed);
            m_studioDenoiseDb.store(0.0f, std::memory_order_relaxed);
            recoveryTickCounter = 0;

            HANDLE standbyHandles[2] = { stopEvent, wakeEvent };
            const DWORD waitRes = ::WaitForMultipleObjects(2, standbyHandles, FALSE, INFINITE);
            if (waitRes == WAIT_OBJECT_0) {
                break;
            }

            const size_t deskAvail = m_desktopStream.AvailableFrames();
            if (deskAvail > 0) {
                m_desktopStream.SkipFrames(deskAvail);
            }
            const size_t micAvail = m_micStream.AvailableFrames();
            if (micAvail > 0) {
                m_micStream.SkipFrames(micAvail);
            }

            const bool gateEnOnWake = m_micNoiseGateEnabled.load(std::memory_order_relaxed);
            desktopBallistics.Reset();
            micBallistics.Reset();
            studioVoice.Reset();
            noiseGate.Reset(gateEnOnWake);
            sidechainDuck.Reset();
            m_micGateOpen.store(
                !gateEnOnWake && !m_micMuted.load(std::memory_order_relaxed),
                std::memory_order_relaxed);
            m_activeDuckDb.store(0.0f, std::memory_order_relaxed);
            m_studioDenoiseDb.store(0.0f, std::memory_order_relaxed);
            recoveryTickCounter = 0;

            LARGE_INTEGER wakeQpcLi{};
            ::QueryPerformanceCounter(&wakeQpcLi);
            anchorQpc = wakeQpcLi.QuadPart;
            tickIndex = 0;
            continue;
        }

        ++tickIndex;
        const int64_t secPart = static_cast<int64_t>(tickIndex / 100) * qpcFreq;
        const int64_t remPart = (static_cast<int64_t>(tickIndex % 100) * qpcFreq) / 100;
        const int64_t targetQpc = anchorQpc + secPart + remPart;

        LARGE_INTEGER nowQpcLi{};
        ::QueryPerformanceCounter(&nowQpcLi);
        const int64_t nowQpc = nowQpcLi.QuadPart;

        if (nowQpc < targetQpc) {
            const int64_t deltaQpc = targetQpc - nowQpc;
            const int64_t wait100ns = (std::max<int64_t>)(1, (deltaQpc * 10000000LL) / qpcFreq);

            if (hTimer != nullptr) {
                LARGE_INTEGER dueTime{};
                dueTime.QuadPart = -wait100ns;
                ::SetWaitableTimer(hTimer, &dueTime, 0, nullptr, nullptr, FALSE);
                HANDLE handles[2] = { stopEvent, hTimer };
                if (::WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0) {
                    break;
                }
            } else {
                const DWORD waitMs = static_cast<DWORD>((std::max<int64_t>)(1, wait100ns / 10000));
                if (::WaitForSingleObject(stopEvent, waitMs) == WAIT_OBJECT_0) {
                    break;
                }
            }
        } else {
            if (::WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
                break;
            }
            // If stalled > 50 ms (e.g., sleep/debugger pause), re-anchor so we don't burst-fire callbacks.
            const int64_t late100ns = ((nowQpc - targetQpc) * 10000000LL) / qpcFreq;
            if (late100ns > 500000LL) {
                anchorQpc = nowQpc;
                tickIndex = 0;
            }
        }

        LARGE_INTEGER tickQpcLi{};
        ::QueryPerformanceCounter(&tickQpcLi);
        const int64_t qpcNow = tickQpcLi.QuadPart;

        const bool captureDesktop = m_captureDesktop.load(std::memory_order_relaxed);
        const bool captureMic = m_captureMic.load(std::memory_order_relaxed);
        const bool desktopMuted = m_desktopMuted.load(std::memory_order_relaxed);
        const bool micMuted = m_micMuted.load(std::memory_order_relaxed);
        const bool monitorActive = m_micMonitorActive.load(std::memory_order_acquire);

        // Suppress desktop loopback while live mic self-monitoring is active to prevent
        // loopback self-capture contamination on Windows 10 and echo confusion.
        const float desktopGain = monitorActive
            ? 0.0f
            : ComputePerceptualGain(
                m_desktopVol.load(std::memory_order_relaxed),
                desktopMuted);
        const float micGain = ComputePerceptualGain(
            m_micVol.load(std::memory_order_relaxed),
            micMuted);

        DrainStreamWithDriftControlAndGain(
            m_desktopStream,
            captureDesktop,
            desktopGain,
            desktopFloat.data(),
            kAudioFramesPer10Ms);

        privateCueSuppressor.Process(
            desktopFloat.data(),
            kAudioFramesPer10Ms,
            m_cueSeq.load(std::memory_order_acquire),
            m_cueF1Hz.load(std::memory_order_relaxed),
            m_cueF2Hz.load(std::memory_order_relaxed),
            m_cueDurMs.load(std::memory_order_relaxed),
            m_desktopStream.IsSelfExcluded());

        DrainStreamWithDriftControlAndGain(
            m_micStream,
            captureMic,
            micGain,
            micFloat.data(),
            kAudioFramesPer10Ms);

        const float boostDb = m_micGainBoostDb.load(std::memory_order_relaxed);
        if (captureMic && !micMuted && boostDb > 0.05f) {
            const float boostMul = std::pow(10.0f, boostDb / 20.0f);
            for (float& s : micFloat) {
                s = std::clamp(s * boostMul, -4.0f, 4.0f);
            }
        }

        StudioVoiceConfig studioCfg{};
        studioCfg.enabled = m_studioVoiceEnabled.load(std::memory_order_relaxed) && captureMic && !micMuted;
        studioCfg.spectralDenoise = m_studioSpectralDenoise.load(std::memory_order_relaxed);
        studioCfg.denoiseStrength = m_studioDenoiseStrength.load(std::memory_order_relaxed);
        studioCfg.highPass80Hz = m_studioHighPass80Hz.load(std::memory_order_relaxed);
        studioCfg.studioEq = m_studioEq.load(std::memory_order_relaxed);
        studioCfg.compressor = m_studioCompressor.load(std::memory_order_relaxed);

        studioVoice.Process(micFloat.data(), kAudioFramesPer10Ms, studioCfg);
        m_studioDenoiseDb.store(
            studioCfg.enabled ? studioVoice.GetLastDenoiseReductionDb() : 0.0f,
            std::memory_order_relaxed);

        const bool gateEnabled = m_micNoiseGateEnabled.load(std::memory_order_relaxed);
        const float gateOpenDb = m_micGateOpenDb.load(std::memory_order_relaxed);
        const float gateCloseDb = m_micGateCloseDb.load(std::memory_order_relaxed);
        const bool duckEnabled = m_desktopDuckingEnabled.load(std::memory_order_relaxed);
        const float duckAmountDb = m_desktopDuckAmountDb.load(std::memory_order_relaxed);

        const float rawMicPeakDb = noiseGate.Process(
            micFloat.data(),
            kAudioFramesPer10Ms,
            gateEnabled,
            gateOpenDb,
            gateCloseDb,
            micMuted);
        m_micGateOpen.store(noiseGate.gateOpen, std::memory_order_relaxed);

        const bool micActive = captureMic && !micMuted && (
            (gateEnabled && noiseGate.gateOpen) ||
            (rawMicPeakDb > (gateOpenDb - kGateHysteresisGapDb)));

        const float activeDuckDb = sidechainDuck.Process(
            desktopFloat.data(),
            kAudioFramesPer10Ms,
            duckEnabled && micActive,
            duckAmountDb);
        m_activeDuckDb.store(activeDuckDb, std::memory_order_relaxed);

        desktopBallistics.ProcessStereoBlock(desktopFloat.data(), kAudioFramesPer10Ms, m_desktopMeter);
        micBallistics.ProcessStereoBlock(micFloat.data(), kAudioFramesPer10Ms, m_micMeter);

        constexpr size_t kTotalSamples = kAudioFramesPer10Ms * kAudioChannels;

        // Route exact post-DSP, post-soft-limiter microphone audio to the low-latency monitor render stream.
        if (m_micMonitorActive.load(std::memory_order_acquire)) {
            m_monitorPushInFlight.fetch_add(1, std::memory_order_acq_rel);
            if (m_micMonitorActive.load(std::memory_order_acquire)) {
                for (size_t i = 0; i < kTotalSamples; ++i) {
                    monitorFloat[i] = TransparentSoftLimit(micFloat[i]);
                }
                m_micMonitorStream.PushFrames(monitorFloat.data(), kAudioFramesPer10Ms);
            }
            m_monitorPushInFlight.fetch_sub(1, std::memory_order_release);
        }

        for (size_t i = 0; i < kTotalSamples; ++i) {
            mixedPcm[i] = FloatToInt16SoftLimited(desktopFloat[i] + micFloat[i]);
            micPcm[i] = FloatToInt16SoftLimited(micFloat[i]);
        }

        if (m_callback) {
            m_callback(
                mixedPcm.data(),
                micPcm.data(),
                static_cast<uint32_t>(kAudioFramesPer10Ms),
                qpcNow);
        }

        // Periodic hot-plug auto-recovery (~1.5 s cadence while active).
        ++recoveryTickCounter;
        if (recoveryTickCounter >= kHotPlugRecoveryTicks) {
            recoveryTickCounter = 0;
            if (captureDesktop && (!m_desktopStream.IsRunning() || m_desktopStream.IsDisconnected())) {
                m_desktopStream.Stop();
                std::string recoverErr;
                (void)m_desktopStream.Start(m_savedDesktopId, true, recoverErr);
            }
            if (captureMic && (!m_micStream.IsRunning() || m_micStream.IsDisconnected())) {
                m_micStream.Stop();
                std::string recoverErr;
                (void)m_micStream.Start(m_savedMicId, false, recoverErr);
            }
        }
    }
}

bool AudioEngine::RunAudioSelfTest(std::string& outReport) {
    std::ostringstream oss;

    const bool dspOk = RunDspUnitCheck(oss);

    AudioEngine engine;

    const auto playbacks = engine.EnumPlaybackDevices();
    const auto captures = engine.EnumCaptureDevices();

    oss << "[AudioSelfTest] Playback endpoints (" << playbacks.size() << "):\n";
    for (size_t i = 0; i < playbacks.size(); ++i) {
        oss << "  [" << i << "] " << WideToUtf8(playbacks[i].name)
            << (playbacks[i].isDefault ? " [DEFAULT]" : "")
            << " (id=" << WideToUtf8(playbacks[i].id) << ")\n";
    }

    oss << "[AudioSelfTest] Capture endpoints (" << captures.size() << "):\n";
    for (size_t i = 0; i < captures.size(); ++i) {
        oss << "  [" << i << "] " << WideToUtf8(captures[i].name)
            << (captures[i].isDefault ? " [DEFAULT]" : "")
            << " (id=" << WideToUtf8(captures[i].id) << ")\n";
    }

    if (playbacks.empty() || captures.empty()) {
        oss << "[AudioSelfTest] FAIL: Missing active "
            << (playbacks.empty() ? "playback" : "capture") << " endpoint.\n";
        outReport = oss.str();
        return false;
    }

    AppConfig cfg;
    cfg.captureDesktopAudio = true;
    cfg.captureMicAudio = true;
    cfg.desktopDeviceId.clear();
    cfg.micDeviceId.clear();

    std::atomic<uint32_t> chunkCount{0};
    std::atomic<uint64_t> totalFrames{0};
    std::atomic<bool> badFrameCount{false};

    std::string startErr;
    const bool started = engine.Start(
        cfg,
        [&](const int16_t* mixedPcm, const int16_t* micPcm, uint32_t frameCount, int64_t qpcTimestamp) {
            (void)mixedPcm;
            (void)micPcm;
            (void)qpcTimestamp;
            if (frameCount != kAudioFramesPer10Ms) {
                badFrameCount.store(true, std::memory_order_relaxed);
            }
            chunkCount.fetch_add(1, std::memory_order_relaxed);
            totalFrames.fetch_add(frameCount, std::memory_order_relaxed);
        },
        startErr);

    if (!started) {
        oss << "[AudioSelfTest] FAIL: AudioEngine::Start failed: " << startErr << "\n";
        outReport = oss.str();
        return false;
    }

    const uint64_t desktopBefore = engine.m_desktopStream.GetCapturedFrames();
    const uint64_t micBefore = engine.m_micStream.GetCapturedFrames();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const bool desktopActive = engine.m_desktopStream.IsRunning() && !engine.m_desktopStream.IsDisconnected();
    const bool micActive = engine.m_micStream.IsRunning() && !engine.m_micStream.IsDisconnected();
    const uint64_t desktopCaptured = engine.m_desktopStream.GetCapturedFrames() - desktopBefore;
    const uint64_t micCaptured = engine.m_micStream.GetCapturedFrames() - micBefore;
    const uint32_t chunks = chunkCount.load(std::memory_order_relaxed);
    const uint64_t frames = totalFrames.load(std::memory_order_relaxed);
    const std::string activeDesktopName = WideToUtf8(engine.m_desktopStream.GetActiveDeviceName());
    const std::string activeMicName = WideToUtf8(engine.m_micStream.GetActiveDeviceName());
    const MeterSnapshot desktopMeter = engine.GetDesktopMeter().Load();
    const MeterSnapshot micMeter = engine.GetMicMeter().Load();
    const bool gateOpenState = engine.IsMicGateOpen();
    const float activeDuckDb = engine.GetActiveDuckDb();

    // Mic Monitor self-test:
    // 1) Deterministic SPSC ring buffer push / latency-clamp skip / read check.
    bool monRingOk = false;
    {
        SpscRingBuffer rb;
        std::vector<float> inA(960 * kAudioChannels);
        std::vector<float> inB(1440 * kAudioChannels);
        for (size_t i = 0; i < 960; ++i) {
            inA[i * 2 + 0] = static_cast<float>(i) * 1e-4f;
            inA[i * 2 + 1] = -static_cast<float>(i) * 1e-4f;
        }
        for (size_t i = 0; i < 1440; ++i) {
            inB[i * 2 + 0] = static_cast<float>(960 + i) * 1e-4f;
            inB[i * 2 + 1] = -static_cast<float>(960 + i) * 1e-4f;
        }
        const size_t wA = rb.PushFrames(inA.data(), 960);
        const size_t wB = rb.PushFrames(inB.data(), 1440);
        const size_t availBeforeSkip = rb.AvailableFrames();
        const size_t skipped = rb.SkipFrames(availBeforeSkip - 960);
        std::vector<float> out(960 * kAudioChannels, 0.0f);
        const size_t got = rb.ReadFrames(out.data(), 960);
        const bool valuesMatch = (got == 960) &&
            (std::fabs(out[0] - (1440.0f * 1e-4f)) < 1e-6f) &&
            (std::fabs(out[1] + (1440.0f * 1e-4f)) < 1e-6f) &&
            (std::fabs(out[(959) * 2 + 0] - (2399.0f * 1e-4f)) < 1e-6f);
        monRingOk = (wA == 960) && (wB == 1440) && (availBeforeSkip == 2400) &&
                    (skipped == 1440) && valuesMatch && (rb.AvailableFrames() == 0);
    }

    // 2) Live post-DSP mic monitor start -> push frames -> clean stop (silent volume so self-test makes no speaker feedback).
    engine.UpdateLevels(0.0f, true, 0.0f, false);
    engine.UpdateStudioVoiceSettings(true, true, 0.75f, true, true, true);
    std::string monStartErr;
    const bool monStarted = engine.SetMicMonitorEnabled(true, &monStartErr);
    const bool monReportedActive = engine.IsMicMonitorEnabled();
    if (monStarted) {
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
    }
    const uint64_t monRenderedFrames = engine.m_micMonitorStream.GetRenderedFrames();
    const std::string monDevName = WideToUtf8(engine.m_micMonitorStream.GetActiveDeviceName());
    std::string monStopErr;
    const bool monStopCallOk = engine.SetMicMonitorEnabled(false, &monStopErr);
    const bool monStoppedClean = monStopCallOk && !engine.IsMicMonitorEnabled() && !engine.m_micMonitorStream.IsRunning();
    const bool monStreamOk = !monStarted || (monReportedActive && monRenderedFrames > 0);
    const bool micMonitorOk = monRingOk && monStoppedClean && monStreamOk;

    engine.Stop();

    const bool desktopRateOk = (desktopCaptured <= 20000ULL);
    const bool ok = dspOk && micMonitorOk && desktopActive && micActive && desktopRateOk && !badFrameCount.load() && chunks > 0;

    oss << "[AudioSelfTest] Active Desktop: " << activeDesktopName
        << " | ok=" << (desktopActive ? "true" : "false")
        << " | capturedFrames=" << desktopCaptured
        << " | meter(peakL=" << desktopMeter.peakL << " dB, rmsL=" << desktopMeter.rmsL << " dB)"
        << " | activeDuckDb=" << activeDuckDb << "\n";
    oss << "[AudioSelfTest] Active Mic: " << activeMicName
        << " | ok=" << (micActive ? "true" : "false")
        << " | capturedFrames=" << micCaptured
        << " | meter(peakL=" << micMeter.peakL << " dB, rmsL=" << micMeter.rmsL << " dB)"
        << " | gateOpen=" << (gateOpenState ? "true" : "false") << "\n";
    oss << "[AudioSelfTest] MicMonitorTest: " << (micMonitorOk ? "PASS" : "FAIL")
        << " (ringOk=" << (monRingOk ? "true" : "false")
        << ", started=" << (monStarted ? "true" : "false")
        << ", renderedFrames=" << monRenderedFrames
        << ", stoppedClean=" << (monStoppedClean ? "true" : "false")
        << ", device=" << (monDevName.empty() ? (monStartErr.empty() ? "none" : monStartErr) : monDevName) << ")\n";
    oss << "[AudioSelfTest] 300ms mixer ticks=" << chunks << ", frames=" << frames
        << " => " << (ok ? "PASS" : "FAIL") << "\n";

    outReport = oss.str();
    return ok;
}

} // namespace obslite
