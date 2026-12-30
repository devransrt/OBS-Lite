#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "encoder/mf_encoder.h"
#include "capture/d3d11_context.h"
#include "capture/gpu_scaler.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <shlwapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <icodecapi.h>
#include <codecapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace obslite {

namespace {

using Microsoft::WRL::ComPtr;

constexpr int64_t kHundredsNsPerSec = 10000000LL;
constexpr uint32_t kAudioSampleRate = 48000;
constexpr uint32_t kAudioChannels = 2;
constexpr uint32_t kAudioBitsPerSample = 16;
constexpr uint32_t kAudioBlockAlign = kAudioChannels * (kAudioBitsPerSample / 8); // 4 bytes

std::string WideToUtf8(const std::wstring& wstr) {
    if (wstr.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string FormatHr(HRESULT hr) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned int>(hr));
    return std::string(buf);
}

bool ContainsAsciiInsensitive(const std::string& haystack, const char* needle) {
    if (!needle || !*needle) {
        return true;
    }
    const std::string target(needle);
    auto it = std::search(
        haystack.begin(), haystack.end(),
        target.begin(), target.end(),
        [](char a, char b) {
            auto toLower = [](unsigned char c) -> char {
                return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : static_cast<char>(c);
            };
            return toLower(static_cast<unsigned char>(a)) == toLower(static_cast<unsigned char>(b));
        });
    return it != haystack.end();
}

int64_t NowQpc100ns() {
    static const int64_t freq = []() -> int64_t {
        LARGE_INTEGER li{};
        QueryPerformanceFrequency(&li);
        return li.QuadPart > 0 ? li.QuadPart : 1;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const int64_t wholeSec = now.QuadPart / freq;
    const int64_t remTicks = now.QuadPart % freq;
    return wholeSec * kHundredsNsPerSec + (remTicks * kHundredsNsPerSec) / freq;
}

UINT32 MapAudioBitrateBytesPerSec(uint32_t audioBitrateKbps) {
    // Windows MF AAC Encoder only accepts 12000, 16000, 20000, or 24000 bytes/sec
    // for 48 kHz stereo (96, 128, 160, 192 kbps).
    if (audioBitrateKbps <= 96) {
        return 12000;
    }
    if (audioBitrateKbps <= 128) {
        return 16000;
    }
    if (audioBitrateKbps <= 160) {
        return 20000;
    }
    return 24000;
}

struct ScopedComInit {
    bool initialized = false;
    ScopedComInit() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == S_OK || hr == S_FALSE) {
            initialized = true;
        }
    }
    ~ScopedComInit() {
        if (initialized) {
            CoUninitialize();
        }
    }
    ScopedComInit(const ScopedComInit&) = delete;
    ScopedComInit& operator=(const ScopedComInit&) = delete;
};

struct ScopedMfInit {
    bool initialized = false;
    HRESULT startupHr = E_FAIL;
    ScopedMfInit() {
        startupHr = MFStartup(MF_VERSION);
        initialized = SUCCEEDED(startupHr);
    }
    ~ScopedMfInit() {
        if (initialized) {
            MFShutdown();
        }
    }
    ScopedMfInit(const ScopedMfInit&) = delete;
    ScopedMfInit& operator=(const ScopedMfInit&) = delete;
};

struct EncoderAttempt {
    bool useHevc = false;
    bool enableHwTransforms = true;
    bool useDxgiManager = true;
    const char* fallbackShortName = "Intel QSV H.264";
};

ComPtr<ICodecAPI> ConfigureVideoCodecApi(IMFSinkWriter* writer,
                                         DWORD videoStreamIndex,
                                         uint32_t fps,
                                         uint32_t keyframeIntervalSec,
                                         uint32_t avgBitrateBps,
                                         bool isHevc,
                                         bool isHardwareMft,
                                         bool isUhd) {
    if (!writer) {
        return nullptr;
    }
    ComPtr<ICodecAPI> codecApi;
    if (FAILED(writer->GetServiceForStream(videoStreamIndex, GUID_NULL, IID_PPV_ARGS(&codecApi))) ||
        !codecApi) {
        return nullptr;
    }

    // Enable low-latency 1-in-1-out mode so ForceKeyFrame lands on the exact cut boundary
    // and input NV12 surfaces retire promptly in strict FIFO order.
    (void)isHardwareMft;
    {
        VARIANT varBool{};
        varBool.vt = VT_BOOL;
        varBool.boolVal = VARIANT_TRUE;
        HRESULT hr = codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &varBool);
        if (FAILED(hr) && hr != E_NOTIMPL) {
            VARIANT varUi4{};
            varUi4.vt = VT_UI4;
            varUi4.ulVal = 1;
            (void)codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &varUi4);
        }
    }

    // Disable B-frames for responsive seeking and clean live keyframe splicing.
    VARIANT varBFrames{};
    varBFrames.vt = VT_UI4;
    varBFrames.ulVal = 0;
    (void)codecApi->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &varBFrames);

    // Keyframe interval (GOP size in frames).
    const uint32_t safeFps = (std::max)(1u, fps);
    const uint32_t safeKeySec = (std::max)(1u, keyframeIntervalSec);
    VARIANT varGop{};
    varGop.vt = VT_UI4;
    varGop.ulVal = safeFps * safeKeySec;
    (void)codecApi->SetValue(&CODECAPI_AVEncMPVGOPSize, &varGop);

    // Peak-constrained VBR with explicit Mean + 1.5x Peak bitrate and balanced QualityVsSpeed
    // (40 = fast/balanced TU4-5 on Intel QSV for smooth 60fps gameplay without saturating 3D EUs;
    // 55 for >1080p UHD detail).
    VARIANT varRc{};
    varRc.vt = VT_UI4;
    varRc.ulVal = eAVEncCommonRateControlMode_PeakConstrainedVBR;
    if (FAILED(codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &varRc))) {
        varRc.ulVal = eAVEncCommonRateControlMode_UnconstrainedVBR;
        (void)codecApi->SetValue(&CODECAPI_AVEncCommonRateControlMode, &varRc);
    }

    VARIANT varMeanBr{};
    varMeanBr.vt = VT_UI4;
    varMeanBr.ulVal = avgBitrateBps;
    (void)codecApi->SetValue(&CODECAPI_AVEncCommonMeanBitRate, &varMeanBr);

    VARIANT varMaxBr{};
    varMaxBr.vt = VT_UI4;
    const uint64_t maxBr64 = (static_cast<uint64_t>(avgBitrateBps) * 3ULL) / 2ULL;
    varMaxBr.ulVal = static_cast<UINT32>((std::min<uint64_t>)(240000000ULL, maxBr64));
    (void)codecApi->SetValue(&CODECAPI_AVEncCommonMaxBitRate, &varMaxBr);

    VARIANT varSpeed{};
    varSpeed.vt = VT_UI4;
    varSpeed.ulVal = isUhd ? 55u : 40u; // Balanced speed/quality (0=fastest, 100=best)
    (void)codecApi->SetValue(&CODECAPI_AVEncCommonQualityVsSpeed, &varSpeed);

    if (!isHevc) {
        VARIANT varCabac{};
        varCabac.vt = VT_BOOL;
        varCabac.boolVal = VARIANT_TRUE;
        (void)codecApi->SetValue(&CODECAPI_AVEncH264CABACEnable, &varCabac);
    }
    return codecApi;
}

std::string ClassifyHardwareMftName(const std::string& rawName, bool isHevc) {
    if (ContainsAsciiInsensitive(rawName, "NVIDIA") ||
        ContainsAsciiInsensitive(rawName, "NVENC")) {
        return isHevc ? "NVIDIA NVENC HEVC" : "NVIDIA NVENC H.264";
    }
    if (ContainsAsciiInsensitive(rawName, "AMD") ||
        ContainsAsciiInsensitive(rawName, "AMF") ||
        ContainsAsciiInsensitive(rawName, "Radeon") ||
        ContainsAsciiInsensitive(rawName, "VCE")) {
        return isHevc ? "AMD AMF HEVC" : "AMD AMF H.264";
    }
    if (ContainsAsciiInsensitive(rawName, "Intel") ||
        ContainsAsciiInsensitive(rawName, "Quick Sync") ||
        ContainsAsciiInsensitive(rawName, "QSV")) {
        return isHevc ? "Intel QSV HEVC" : "Intel QSV H.264";
    }
    return isHevc ? "GPU HW HEVC" : "GPU HW H.264";
}

void DetectActiveEncoder(IMFSinkWriter* writer,
                         DWORD videoStreamIndex,
                         const GUID& videoSubtype,
                         bool hwTransformsEnabled,
                         const char* defaultShortName,
                         std::string& outShortName,
                         std::string& outRawMftName) {
    outShortName = defaultShortName ? defaultShortName : "H.264 Fallback";
    outRawMftName.clear();

    if (!writer) {
        return;
    }

    CLSID activeClsid{};
    bool hasClsid = false;
    UINT32 d3d11Aware = 0;

    ComPtr<IMFTransform> transform;
    if (SUCCEEDED(writer->GetServiceForStream(videoStreamIndex, GUID_NULL, IID_PPV_ARGS(&transform))) &&
        transform) {
        ComPtr<IMFAttributes> mftAttrs;
        if (SUCCEEDED(transform->GetAttributes(&mftAttrs)) && mftAttrs) {
            WCHAR friendly[256]{};
            UINT32 len = 0;
            if (SUCCEEDED(mftAttrs->GetString(MFT_FRIENDLY_NAME_Attribute, friendly, 256, &len))) {
                outRawMftName = WideToUtf8(friendly);
            }
            if (SUCCEEDED(mftAttrs->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &activeClsid))) {
                hasClsid = true;
            }
            (void)mftAttrs->GetUINT32(MF_SA_D3D11_AWARE, &d3d11Aware);
        }
    }

    bool isHardwareMft = (d3d11Aware != 0);
    MFT_REGISTER_TYPE_INFO outInfo{ MFMediaType_Video, videoSubtype };
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    const UINT32 enumFlags =
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;

    if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, enumFlags, nullptr, &outInfo, &activates, &count)) &&
        activates) {
        for (UINT32 i = 0; i < count; ++i) {
            if (!activates[i]) {
                continue;
            }
            CLSID clsid{};
            WCHAR friendly[256]{};
            UINT32 len = 0;
            UINT32 mftFlags = 0;

            const bool gotClsid = SUCCEEDED(activates[i]->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &clsid));
            const bool gotName = SUCCEEDED(activates[i]->GetString(MFT_FRIENDLY_NAME_Attribute, friendly, 256, &len));
            (void)activates[i]->GetUINT32(MF_TRANSFORM_FLAGS_Attribute, &mftFlags);

            if (hasClsid && gotClsid && clsid == activeClsid) {
                if (gotName) {
                    outRawMftName = WideToUtf8(friendly);
                }
                if ((mftFlags & MFT_ENUM_FLAG_HARDWARE) != 0) {
                    isHardwareMft = true;
                }
            } else if (!hasClsid && !hwTransformsEnabled && (mftFlags & MFT_ENUM_FLAG_HARDWARE) == 0 &&
                       outRawMftName.empty() && gotName) {
                outRawMftName = WideToUtf8(friendly);
            }

            activates[i]->Release();
        }
        CoTaskMemFree(activates);
    }

    const bool isHevc = (videoSubtype == MFVideoFormat_HEVC);
    if (!outRawMftName.empty() &&
        (ContainsAsciiInsensitive(outRawMftName, "NVIDIA") ||
         ContainsAsciiInsensitive(outRawMftName, "NVENC") ||
         ContainsAsciiInsensitive(outRawMftName, "AMD") ||
         ContainsAsciiInsensitive(outRawMftName, "AMF") ||
         ContainsAsciiInsensitive(outRawMftName, "Radeon") ||
         ContainsAsciiInsensitive(outRawMftName, "VCE") ||
         ContainsAsciiInsensitive(outRawMftName, "Intel") ||
         ContainsAsciiInsensitive(outRawMftName, "Quick Sync") ||
         ContainsAsciiInsensitive(outRawMftName, "QSV"))) {
        outShortName = ClassifyHardwareMftName(outRawMftName, isHevc);
        return;
    }

    if (hwTransformsEnabled && isHardwareMft) {
        outShortName = !outRawMftName.empty()
            ? ClassifyHardwareMftName(outRawMftName, isHevc)
            : (isHevc ? "GPU HW HEVC" : "GPU HW H.264");
        return;
    }

    // If hardware was requested but no hardware MFT was actually picked, report fallback truthfully.
    outShortName = isHevc ? "HEVC Fallback" : "H.264 Fallback";
}

bool AddAacAudioStream(IMFSinkWriter* writer,
                       uint32_t audioBitrateKbps,
                       DWORD& outStreamIndex,
                       std::string& outError) {
    ComPtr<IMFMediaType> outType;
    HRESULT hr = MFCreateMediaType(&outType);
    if (FAILED(hr)) {
        outError = "MFCreateMediaType(audio out) failed: " + FormatHr(hr);
        return false;
    }

    const UINT32 avgBytesPerSec = MapAudioBitrateBytesPerSec(audioBitrateKbps);
    hr = outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = outType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    if (SUCCEEDED(hr)) hr = outType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, kAudioBitsPerSample);
    if (SUCCEEDED(hr)) hr = outType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioSampleRate);
    if (SUCCEEDED(hr)) hr = outType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kAudioChannels);
    if (SUCCEEDED(hr)) hr = outType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, avgBytesPerSec);
    if (SUCCEEDED(hr)) hr = outType->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
    if (FAILED(hr)) {
        outError = "Configuring AAC output media type failed: " + FormatHr(hr);
        return false;
    }

    hr = writer->AddStream(outType.Get(), &outStreamIndex);
    if (FAILED(hr)) {
        outError = "AddStream(AAC) failed: " + FormatHr(hr);
        return false;
    }

    ComPtr<IMFMediaType> inType;
    hr = MFCreateMediaType(&inType);
    if (FAILED(hr)) {
        outError = "MFCreateMediaType(audio in) failed: " + FormatHr(hr);
        return false;
    }

    hr = inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = inType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    if (SUCCEEDED(hr)) hr = inType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, kAudioBitsPerSample);
    if (SUCCEEDED(hr)) hr = inType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kAudioSampleRate);
    if (SUCCEEDED(hr)) hr = inType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kAudioChannels);
    if (SUCCEEDED(hr)) hr = inType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, kAudioBlockAlign);
    if (SUCCEEDED(hr)) hr = inType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kAudioSampleRate * kAudioBlockAlign);
    if (SUCCEEDED(hr)) hr = inType->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    if (FAILED(hr)) {
        outError = "Configuring PCM input media type failed: " + FormatHr(hr);
        return false;
    }

    hr = writer->SetInputMediaType(outStreamIndex, inType.Get(), nullptr);
    if (FAILED(hr)) {
        outError = "SetInputMediaType(PCM) failed: " + FormatHr(hr);
        return false;
    }

    return true;
}

} // namespace

struct MFEncoder::Impl {
    mutable std::mutex mutex;

    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID3D11DeviceContext> d3dCtx;
    ComPtr<IMFDXGIDeviceManager> dxgiManager;

    ComPtr<IMFSinkWriter> sinkWriter;
    ComPtr<IMFByteStream> byteStream;

    ComPtr<ID3D11Device> stagingDevice;
    ComPtr<ID3D11DeviceContext> stagingCtx;
    ComPtr<ID3D11Texture2D> stagingTex;
    uint32_t stagingWidth = 0;
    uint32_t stagingHeight = 0;

    bool mfStarted = false;
    bool recording = false;
    bool enableAudio = false;
    bool multiTrackAudio = false;
    bool dxgiBufferMode = false;

    uint32_t outputWidth = 1280;
    uint32_t outputHeight = 720;
    uint32_t fps = 60;
    int64_t frameDuration100ns = kHundredsNsPerSec / 60;

    DWORD videoStreamIndex = 0;
    DWORD audioStreamIndex = 0;
    DWORD micStreamIndex = 0;
    bool hasAudioStream = false;
    bool hasMicStream = false;

    bool hasStartedClock = false;
    int64_t startQpc100ns = 0;
    bool paused = false;
    int64_t pauseStartQpc100ns = 0;
    int64_t pausedDuration100ns = 0;

    bool hasLastVideoTs = false;
    int64_t lastVideoTs100ns = 0;
    bool hasLastAudioTs = false;
    int64_t lastAudioTs100ns = 0;
    bool hasLastMicTs = false;
    int64_t lastMicTs100ns = 0;

    uint64_t videoSamplesWritten = 0;
    uint64_t audioSamplesWritten = 0;
    uint64_t micSamplesWritten = 0;
    uint64_t cfrVideoFrameIndex = 0;

    std::string activeEncoderName = "Intel QSV H.264";
    std::string activeRawMftName;
    ComPtr<ICodecAPI> videoCodecApi;
    bool forceKeyFramePending = false;

    bool EnsureMfStarted(std::string& outError) {
        if (mfStarted) {
            return true;
        }
        const HRESULT hr = MFStartup(MF_VERSION);
        if (FAILED(hr)) {
            outError = "MFStartup(MF_VERSION) failed: " + FormatHr(hr);
            return false;
        }
        mfStarted = true;
        return true;
    }

    void ShutdownMfIfStarted() {
        if (mfStarted) {
            MFShutdown();
            mfStarted = false;
        }
    }

    void ResetWriterResourcesLocked() {
        videoCodecApi.Reset();
        forceKeyFramePending = false;
        sinkWriter.Reset();
        byteStream.Reset();
        stagingTex.Reset();
        stagingCtx.Reset();
        stagingDevice.Reset();
        stagingWidth = 0;
        stagingHeight = 0;
        hasAudioStream = false;
        hasMicStream = false;
        cfrVideoFrameIndex = 0;
        recording = false;
    }

    int64_t ComputeMonotonicPtsLocked(int64_t rawTimestamp100ns,
                                      bool& hasLastStreamTs,
                                      int64_t& lastStreamTs) {
        if (!hasStartedClock) {
            hasStartedClock = true;
            startQpc100ns = rawTimestamp100ns;
        }
        int64_t pts = rawTimestamp100ns - startQpc100ns;
        if (pts < 0) {
            pts = 0;
        }
        if (hasLastStreamTs && pts <= lastStreamTs) {
            pts = lastStreamTs + 1;
        }
        hasLastStreamTs = true;
        lastStreamTs = pts;
        return pts;
    }

    bool StartWithModeLocked(const EncoderAttempt& attempt,
                             const std::wstring& outputPath,
                             const AppConfig& cfg,
                             bool useAudio,
                             bool applyExplicitLevel,
                             std::string& outAttemptError) {
        ResetWriterResourcesLocked();

        ComPtr<IMFAttributes> attrs;
        HRESULT hr = MFCreateAttributes(&attrs, 6);
        if (FAILED(hr)) {
            outAttemptError = "MFCreateAttributes failed: " + FormatHr(hr);
            return false;
        }

        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, attempt.enableHwTransforms ? TRUE : FALSE);
        attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
        attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
        if (attempt.useDxgiManager && dxgiManager) {
            attrs->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, dxgiManager.Get());
        }

        // Use standard URL sink writer directly; Windows 10 MF_MPEG4SINK_MOOV_BEFORE_MDAT
        // with MFCreateFile corrupts H.264 AVCC NAL offsets on Intel QSV hardware streams.
        ComPtr<IMFSinkWriter> writer;
        ComPtr<IMFByteStream> localByteStream;
        hr = MFCreateSinkWriterFromURL(outputPath.c_str(), nullptr, attrs.Get(), &writer);
        if (FAILED(hr) || !writer) {
            // Fallback: bypass URL parsing issues (#, %, ?) via a Win32 IStream/IMFByteStream
            // while still letting IMFSinkWriter create the MP4 sink normally (no MOOV_BEFORE_MDAT).
            ComPtr<IStream> winStream;
            HRESULT hrStream = ::SHCreateStreamOnFileEx(
                outputPath.c_str(),
                STGM_CREATE | STGM_READWRITE | STGM_SHARE_DENY_WRITE,
                FILE_ATTRIBUTE_NORMAL,
                TRUE,
                nullptr,
                &winStream);
            if (SUCCEEDED(hrStream) && winStream) {
                hrStream = ::MFCreateMFByteStreamOnStream(winStream.Get(), &localByteStream);
            }
            if (SUCCEEDED(hrStream) && localByteStream) {
                HRESULT hrFallback = ::MFCreateSinkWriterFromURL(
                    L"recording.mp4",
                    localByteStream.Get(),
                    attrs.Get(),
                    &writer);
                if (FAILED(hrFallback) || !writer) {
                    outAttemptError = "MFCreateSinkWriterFromURL failed: " + FormatHr(hr) +
                                      " (ByteStream fallback: " + FormatHr(hrFallback) + ")";
                    return false;
                }
            } else {
                outAttemptError = "MFCreateSinkWriterFromURL failed: " + FormatHr(hr) +
                                  " (FileStream: " + FormatHr(hrStream) + ")";
                return false;
            }
        }

        const GUID videoSubtype = attempt.useHevc ? MFVideoFormat_HEVC : MFVideoFormat_H264;
        const UINT32 videoProfile = attempt.useHevc
                                        ? static_cast<UINT32>(eAVEncH265VProfile_Main_420_8)
                                        : static_cast<UINT32>(eAVEncH264VProfile_High);
        const UINT32 avgBitrateBps = (std::max)(100u, cfg.videoBitrateKbps) * 1000u;

        ComPtr<IMFMediaType> videoOutType;
        hr = MFCreateMediaType(&videoOutType);
        if (SUCCEEDED(hr)) hr = videoOutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (SUCCEEDED(hr)) hr = videoOutType->SetGUID(MF_MT_SUBTYPE, videoSubtype);
        if (SUCCEEDED(hr)) hr = videoOutType->SetUINT32(MF_MT_AVG_BITRATE, avgBitrateBps);
        if (SUCCEEDED(hr)) hr = videoOutType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (SUCCEEDED(hr)) hr = MFSetAttributeSize(videoOutType.Get(), MF_MT_FRAME_SIZE, cfg.outputWidth, cfg.outputHeight);
        if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(videoOutType.Get(), MF_MT_FRAME_RATE, cfg.fps, 1);
        if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(videoOutType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (SUCCEEDED(hr)) hr = videoOutType->SetUINT32(MF_MT_MPEG2_PROFILE, videoProfile);
        if (SUCCEEDED(hr) && applyExplicitLevel && (cfg.outputWidth > 1920 || cfg.outputHeight > 1080)) {
            const UINT32 levelVal = attempt.useHevc
                ? static_cast<UINT32>(eAVEncH265VLevel5_1)
                : static_cast<UINT32>(cfg.fps > 30 ? eAVEncH264VLevel5_2 : eAVEncH264VLevel5_1);
            hr = videoOutType->SetUINT32(MF_MT_MPEG2_LEVEL, levelVal);
        }
        if (SUCCEEDED(hr)) hr = videoOutType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        if (SUCCEEDED(hr)) hr = videoOutType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        if (SUCCEEDED(hr)) hr = videoOutType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
        if (SUCCEEDED(hr)) hr = videoOutType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        if (FAILED(hr)) {
            outAttemptError = "Configuring video output media type failed: " + FormatHr(hr);
            return false;
        }

        DWORD vidIdx = 0;
        hr = writer->AddStream(videoOutType.Get(), &vidIdx);
        if (FAILED(hr)) {
            outAttemptError = "AddStream(video) failed: " + FormatHr(hr);
            return false;
        }

        ComPtr<IMFMediaType> videoInType;
        hr = MFCreateMediaType(&videoInType);
        if (SUCCEEDED(hr)) hr = videoInType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (SUCCEEDED(hr)) hr = videoInType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        if (SUCCEEDED(hr)) hr = videoInType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (SUCCEEDED(hr)) hr = MFSetAttributeSize(videoInType.Get(), MF_MT_FRAME_SIZE, cfg.outputWidth, cfg.outputHeight);
        if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(videoInType.Get(), MF_MT_FRAME_RATE, cfg.fps, 1);
        if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(videoInType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (SUCCEEDED(hr)) hr = videoInType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        if (SUCCEEDED(hr)) hr = videoInType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
        if (SUCCEEDED(hr)) hr = videoInType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
        if (SUCCEEDED(hr)) hr = videoInType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        if (FAILED(hr)) {
            outAttemptError = "Configuring NV12 input media type failed: " + FormatHr(hr);
            return false;
        }

        hr = writer->SetInputMediaType(vidIdx, videoInType.Get(), nullptr);
        if (FAILED(hr)) {
            outAttemptError = "SetInputMediaType(NV12) failed: " + FormatHr(hr);
            return false;
        }

        const uint32_t effKeyInt = cfg.liveMacrosEnabled
            ? (std::min)(cfg.keyframeIntervalSec, 1u)
            : cfg.keyframeIntervalSec;
        const bool isUhdRes = (cfg.outputWidth > 1920u || cfg.outputHeight > 1080u);
        ComPtr<ICodecAPI> activeCodecApi = ConfigureVideoCodecApi(
            writer.Get(), vidIdx, cfg.fps, effKeyInt, avgBitrateBps, attempt.useHevc, attempt.enableHwTransforms, isUhdRes);

        std::string detectedShort;
        std::string detectedRaw;
        DetectActiveEncoder(writer.Get(),
                            vidIdx,
                            videoSubtype,
                            attempt.enableHwTransforms,
                            attempt.fallbackShortName,
                            detectedShort,
                            detectedRaw);

        DWORD audIdx = 0;
        bool addedAudio = false;
        DWORD micIdx = 0;
        bool addedMic = false;
        if (useAudio) {
            std::string audioErr;
            if (!AddAacAudioStream(writer.Get(), cfg.audioBitrateKbps, audIdx, audioErr)) {
                outAttemptError = "Primary audio stream setup failed: " + audioErr;
                return false;
            }
            addedAudio = true;

            if (cfg.multiTrackAudio) {
                if (!AddAacAudioStream(writer.Get(), cfg.audioBitrateKbps, micIdx, audioErr)) {
                    outAttemptError = "Mic audio track setup failed: " + audioErr;
                    return false;
                }
                addedMic = true;
            }
        }

        hr = writer->BeginWriting();
        if (FAILED(hr)) {
            outAttemptError = "BeginWriting failed: " + FormatHr(hr);
            return false;
        }

        sinkWriter = std::move(writer);
        byteStream = std::move(localByteStream);
        videoStreamIndex = vidIdx;
        audioStreamIndex = audIdx;
        micStreamIndex = micIdx;
        hasAudioStream = addedAudio;
        hasMicStream = addedMic;

        enableAudio = useAudio;
        multiTrackAudio = cfg.multiTrackAudio;
        dxgiBufferMode = attempt.useDxgiManager && (dxgiManager != nullptr);

        outputWidth = cfg.outputWidth;
        outputHeight = cfg.outputHeight;
        fps = cfg.fps;
        frameDuration100ns = kHundredsNsPerSec / static_cast<int64_t>(cfg.fps);

        hasStartedClock = false;
        startQpc100ns = 0;
        paused = false;
        pauseStartQpc100ns = 0;
        pausedDuration100ns = 0;

        hasLastVideoTs = false;
        lastVideoTs100ns = 0;
        hasLastAudioTs = false;
        lastAudioTs100ns = 0;
        hasLastMicTs = false;
        lastMicTs100ns = 0;

        videoSamplesWritten = 0;
        audioSamplesWritten = 0;
        micSamplesWritten = 0;
        cfrVideoFrameIndex = 0;

        activeEncoderName = std::move(detectedShort);
        activeRawMftName = std::move(detectedRaw);
        videoCodecApi = std::move(activeCodecApi);
        forceKeyFramePending = false;
        recording = true;
        return true;
    }

    void ResolveDeviceFromDxgiManagerLocked() {
        if (d3dDevice || !dxgiManager) {
            return;
        }
        HANDLE devHandle = nullptr;
        if (SUCCEEDED(dxgiManager->OpenDeviceHandle(&devHandle)) && devHandle) {
            ComPtr<ID3D11Device> dev;
            if (SUCCEEDED(dxgiManager->LockDevice(devHandle, IID_PPV_ARGS(&dev), FALSE)) && dev) {
                d3dDevice = dev;
                if (!d3dCtx) {
                    d3dDevice->GetImmediateContext(&d3dCtx);
                }
                (void)dxgiManager->UnlockDevice(devHandle, FALSE);
            }
            (void)dxgiManager->CloseDeviceHandle(devHandle);
        }
    }

    bool CanSubmitAsDxgiSurfaceLocked(ID3D11Texture2D* nv12Texture) const {
        if (!dxgiBufferMode || !nv12Texture) {
            return false;
        }
        D3D11_TEXTURE2D_DESC desc{};
        nv12Texture->GetDesc(&desc);
        if (desc.Usage != D3D11_USAGE_DEFAULT) {
            return false;
        }
        if (d3dDevice) {
            ComPtr<ID3D11Device> texDev;
            nv12Texture->GetDevice(&texDev);
            if (!texDev || texDev.Get() != d3dDevice.Get()) {
                return false;
            }
        }
        return true;
    }

    bool CreateCpuNv12BufferFromTextureLocked(ID3D11Texture2D* nv12Texture,
                                              ComPtr<IMFMediaBuffer>& outBuffer) {
        if (!nv12Texture) {
            return false;
        }

        D3D11_TEXTURE2D_DESC srcDesc{};
        nv12Texture->GetDesc(&srcDesc);
        if (srcDesc.Format != DXGI_FORMAT_NV12 || srcDesc.Width == 0 || srcDesc.Height == 0) {
            return false;
        }

        ComPtr<ID3D11Device> texDev;
        nv12Texture->GetDevice(&texDev);
        if (!texDev) {
            texDev = d3dDevice;
        }
        if (!texDev) {
            return false;
        }

        ComPtr<ID3D11DeviceContext> texCtx;
        if (d3dDevice && texDev.Get() == d3dDevice.Get() && d3dCtx) {
            texCtx = d3dCtx;
        } else {
            texDev->GetImmediateContext(&texCtx);
        }
        if (!texCtx) {
            return false;
        }

        ID3D11Texture2D* mapTarget = nv12Texture;
        const bool alreadyCpuReadable =
            (srcDesc.Usage == D3D11_USAGE_STAGING) &&
            ((srcDesc.CPUAccessFlags & D3D11_CPU_ACCESS_READ) != 0);

        if (!alreadyCpuReadable) {
            if (!stagingTex ||
                stagingDevice.Get() != texDev.Get() ||
                stagingWidth != srcDesc.Width ||
                stagingHeight != srcDesc.Height) {
                stagingTex.Reset();
                D3D11_TEXTURE2D_DESC stDesc{};
                stDesc.Width = srcDesc.Width;
                stDesc.Height = srcDesc.Height;
                stDesc.MipLevels = 1;
                stDesc.ArraySize = 1;
                stDesc.Format = DXGI_FORMAT_NV12;
                stDesc.SampleDesc.Count = 1;
                stDesc.Usage = D3D11_USAGE_STAGING;
                stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(texDev->CreateTexture2D(&stDesc, nullptr, &stagingTex)) || !stagingTex) {
                    return false;
                }
                stagingDevice = texDev;
                stagingCtx = texCtx;
                stagingWidth = srcDesc.Width;
                stagingHeight = srcDesc.Height;
            }
            texCtx->CopyResource(stagingTex.Get(), nv12Texture);
            mapTarget = stagingTex.Get();
        }

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(texCtx->Map(mapTarget, 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) {
            return false;
        }

        const uint32_t copyW = (std::min)(srcDesc.Width, outputWidth);
        const uint32_t copyH = (std::min)(srcDesc.Height, outputHeight);
        const DWORD packedSize = outputWidth * outputHeight * 3 / 2;

        ComPtr<IMFMediaBuffer> cpuBuf;
        HRESULT hr = MFCreateMemoryBuffer(packedSize, &cpuBuf);
        if (SUCCEEDED(hr) && cpuBuf) {
            BYTE* dst = nullptr;
            if (SUCCEEDED(cpuBuf->Lock(&dst, nullptr, nullptr)) && dst) {
                // Initialize neutral black NV12 if source texture is smaller than configured output.
                if (copyW < outputWidth || copyH < outputHeight) {
                    std::memset(dst, 16, outputWidth * outputHeight);
                    std::memset(dst + outputWidth * outputHeight, 128, (outputWidth * outputHeight) / 2);
                }

                const BYTE* srcY = static_cast<const BYTE*>(mapped.pData);
                BYTE* dstY = dst;
                for (uint32_t row = 0; row < copyH; ++row) {
                    std::memcpy(dstY + static_cast<size_t>(row) * outputWidth,
                                srcY + static_cast<size_t>(row) * mapped.RowPitch,
                                copyW);
                }

                const BYTE* srcUV = srcY + static_cast<size_t>(srcDesc.Height) * mapped.RowPitch;
                BYTE* dstUV = dst + static_cast<size_t>(outputWidth) * outputHeight;
                const uint32_t uvRows = copyH / 2;
                for (uint32_t row = 0; row < uvRows; ++row) {
                    std::memcpy(dstUV + static_cast<size_t>(row) * outputWidth,
                                srcUV + static_cast<size_t>(row) * mapped.RowPitch,
                                copyW);
                }

                cpuBuf->Unlock();
                hr = cpuBuf->SetCurrentLength(packedSize);
            } else {
                hr = E_FAIL;
            }
        }

        texCtx->Unmap(mapTarget, 0);

        if (FAILED(hr)) {
            return false;
        }
        outBuffer = std::move(cpuBuf);
        return true;
    }

    bool SubmitAudioStreamLocked(DWORD streamIndex,
                                 bool& hasLastStreamTs,
                                 int64_t& lastStreamTs,
                                 uint64_t& counter,
                                 const int16_t* interleavedStereo,
                                 uint32_t frameCount,
                                 int64_t timestamp100ns) {
        if (!recording || !sinkWriter) {
            return false;
        }
        if (paused) {
            return true;
        }

        const int64_t pts = ComputeMonotonicPtsLocked(timestamp100ns, hasLastStreamTs, lastStreamTs);
        const int64_t duration100ns =
            (static_cast<int64_t>(frameCount) * kHundredsNsPerSec) / static_cast<int64_t>(kAudioSampleRate);
        const DWORD byteCount = frameCount * kAudioBlockAlign;

        ComPtr<IMFMediaBuffer> buf;
        HRESULT hr = MFCreateMemoryBuffer(byteCount, &buf);
        if (FAILED(hr) || !buf) {
            return false;
        }

        BYTE* dst = nullptr;
        hr = buf->Lock(&dst, nullptr, nullptr);
        if (FAILED(hr) || !dst) {
            return false;
        }
        std::memcpy(dst, interleavedStereo, byteCount);
        buf->Unlock();

        hr = buf->SetCurrentLength(byteCount);
        if (FAILED(hr)) {
            return false;
        }

        ComPtr<IMFSample> sample;
        hr = MFCreateSample(&sample);
        if (FAILED(hr) || !sample) {
            return false;
        }

        if (FAILED(sample->AddBuffer(buf.Get())) ||
            FAILED(sample->SetSampleTime(pts)) ||
            FAILED(sample->SetSampleDuration(duration100ns))) {
            return false;
        }

        hr = sinkWriter->WriteSample(streamIndex, sample.Get());
        if (FAILED(hr)) {
            return false;
        }

        ++counter;
        return true;
    }
};

MFEncoder::MFEncoder(ID3D11Device* d3dDevice,
                     ID3D11DeviceContext* d3dCtx,
                     IMFDXGIDeviceManager* dxgiManager)
    : m_impl(std::make_unique<Impl>()) {
    m_impl->d3dDevice = d3dDevice;
    m_impl->d3dCtx = d3dCtx;
    m_impl->dxgiManager = dxgiManager;
}

MFEncoder::~MFEncoder() {
    std::string ignoredError;
    (void)StopAndFinalize(ignoredError);
}

void MFEncoder::SetD3DContext(ID3D11Device* d3dDevice,
                              ID3D11DeviceContext* d3dCtx,
                              IMFDXGIDeviceManager* dxgiManager) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->recording) {
        return;
    }
    m_impl->d3dDevice = d3dDevice;
    m_impl->d3dCtx = d3dCtx;
    m_impl->dxgiManager = dxgiManager;
    m_impl->stagingTex.Reset();
    m_impl->stagingCtx.Reset();
    m_impl->stagingDevice.Reset();
    m_impl->stagingWidth = 0;
    m_impl->stagingHeight = 0;
}

bool MFEncoder::Start(const std::wstring& outputPath,
                      const AppConfig& cfg,
                      bool enableAudio,
                      std::string& outError) {
    outError.clear();

    if (outputPath.empty()) {
        outError = "Output path is empty.";
        return false;
    }
    if (cfg.outputWidth == 0 || cfg.outputHeight == 0 ||
        (cfg.outputWidth % 2) != 0 || (cfg.outputHeight % 2) != 0) {
        outError = "Output resolution must be non-zero even dimensions for NV12.";
        return false;
    }
    if (cfg.fps == 0) {
        outError = "Output FPS must be greater than zero.";
        return false;
    }

    std::error_code fsErr;
    const std::filesystem::path outFsPath(outputPath);
    const std::filesystem::path parentDir = outFsPath.parent_path();
    if (!parentDir.empty()) {
        std::filesystem::create_directories(parentDir, fsErr);
        if (fsErr && !std::filesystem::exists(parentDir)) {
            outError = "Failed to create output directory: " + fsErr.message();
            return false;
        }
    }

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->recording) {
        outError = "Encoder is already recording.";
        return false;
    }

    if (!m_impl->EnsureMfStarted(outError)) {
        return false;
    }
    m_impl->ResolveDeviceFromDxgiManagerLocked();

    const bool hasDxgiMgr = (m_impl->dxgiManager != nullptr);
    std::vector<EncoderAttempt> attempts;

    switch (cfg.codec) {
        case VideoCodec::HEVC_QSV:
            if (hasDxgiMgr) {
                attempts.push_back({ true, true, true, "GPU HW HEVC" });
            }
            attempts.push_back({ true, true, false, "GPU HW HEVC" });
            if (hasDxgiMgr) {
                attempts.push_back({ false, true, true, "GPU HW H.264" });
            }
            attempts.push_back({ false, true, false, "GPU HW H.264" });
            attempts.push_back({ false, false, false, "H.264 Fallback" });
            break;

        case VideoCodec::H264_QSV:
            if (hasDxgiMgr) {
                attempts.push_back({ false, true, true, "GPU HW H.264" });
            }
            attempts.push_back({ false, true, false, "GPU HW H.264" });
            attempts.push_back({ false, false, false, "H.264 Fallback" });
            break;

        case VideoCodec::H264_SW_FALLBACK:
        default:
            attempts.push_back({ false, false, false, "H.264 Fallback" });
            break;
    }

    const bool isUhd = (cfg.outputWidth > 1920 || cfg.outputHeight > 1080);
    std::ostringstream failureLog;
    for (size_t i = 0; i < attempts.size(); ++i) {
        std::string attemptErr;
        if (m_impl->StartWithModeLocked(attempts[i], outputPath, cfg, enableAudio, isUhd, attemptErr)) {
            return true;
        }
        if (isUhd) {
            std::string autoLevelErr;
            if (m_impl->StartWithModeLocked(attempts[i], outputPath, cfg, enableAudio, false, autoLevelErr)) {
                return true;
            }
            attemptErr += " | autoLevel: " + autoLevelErr;
        }
        if (i > 0) {
            failureLog << " | ";
        }
        failureLog << attempts[i].fallbackShortName
                   << "(hw=" << (attempts[i].enableHwTransforms ? "1" : "0")
                   << ",dxgi=" << (attempts[i].useDxgiManager ? "1" : "0")
                   << "): " << attemptErr;
    }

    m_impl->ResetWriterResourcesLocked();
    m_impl->ShutdownMfIfStarted();
    const std::string logStr = failureLog.str();
    if (logStr.find("0x80070002") != std::string::npos ||
        logStr.find("0x80040154") != std::string::npos ||
        logStr.find("0x8007007E") != std::string::npos) {
        outError = "Kayıt dosyası başlatılamadı (Windows Media Feature Pack eksik olabilir veya Defender Denetimli Klasör Erişimi klasörü engelliyor): " + logStr;
    } else {
        outError = "All encoder initialization attempts failed: " + logStr;
    }
    return false;
}

bool MFEncoder::SubmitVideoFrame(ID3D11Texture2D* nv12Texture, int64_t timestamp100ns) {
    if (!nv12Texture) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->recording || !m_impl->sinkWriter) {
        return false;
    }
    if (m_impl->paused) {
        return true;
    }

    if (!m_impl->hasStartedClock) {
        m_impl->hasStartedClock = true;
        m_impl->startQpc100ns = timestamp100ns;
    }

    const int64_t rel100ns = (std::max<int64_t>)(0, timestamp100ns - m_impl->startQpc100ns);
    const int64_t fps64 = static_cast<int64_t>((std::max)(1u, m_impl->fps));
    const uint64_t targetIdx =
        static_cast<uint64_t>((rel100ns * fps64 + (kHundredsNsPerSec / 2)) / kHundredsNsPerSec);

    // If a duplicate/jitter frame lands inside an already-populated CFR slot, drop cleanly
    // instead of packing extra frames ahead of time (which would speed up playback).
    if (m_impl->cfrVideoFrameIndex > 0 && targetIdx < m_impl->cfrVideoFrameIndex) {
        return true;
    }

    uint64_t slotsToEmit = targetIdx - m_impl->cfrVideoFrameIndex + 1ULL;
    const uint64_t maxBurstSlots = static_cast<uint64_t>(fps64) * 3ULL;
    if (slotsToEmit > maxBurstSlots) {
        m_impl->cfrVideoFrameIndex += (slotsToEmit - maxBurstSlots);
        slotsToEmit = maxBurstSlots;
    }

    ComPtr<IMFMediaBuffer> sharedBuf;
    if (m_impl->CanSubmitAsDxgiSurfaceLocked(nv12Texture)) {
        ComPtr<IMFMediaBuffer> dxgiBuf;
        HRESULT hr = MFCreateDXGISurfaceBuffer(
            __uuidof(ID3D11Texture2D), nv12Texture, 0, FALSE, &dxgiBuf);
        if (SUCCEEDED(hr) && dxgiBuf) {
            ComPtr<IMF2DBuffer> buf2d;
            DWORD contiguousLen = 0;
            if (SUCCEEDED(dxgiBuf.As(&buf2d)) &&
                SUCCEEDED(buf2d->GetContiguousLength(&contiguousLen)) &&
                SUCCEEDED(dxgiBuf->SetCurrentLength(contiguousLen))) {
                sharedBuf = std::move(dxgiBuf);
            }
        }
    }

    auto emitSlotsWithBuffer = [&](IMFMediaBuffer* buf, bool allowRetryFallback) -> bool {
        if (!buf) return false;
        for (uint64_t s = 0; s < slotsToEmit; ++s) {
            if (s == 0 && m_impl->forceKeyFramePending) {
                m_impl->forceKeyFramePending = false;
                if (m_impl->videoCodecApi) {
                    VARIANT vForce{};
                    vForce.vt = VT_UI4;
                    vForce.ulVal = 1;
                    (void)m_impl->videoCodecApi->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &vForce);
                }
            }

            const int64_t pts =
                (static_cast<int64_t>(m_impl->cfrVideoFrameIndex) * kHundredsNsPerSec) / fps64;
            const int64_t nextPts =
                (static_cast<int64_t>(m_impl->cfrVideoFrameIndex + 1ULL) * kHundredsNsPerSec) / fps64;
            const int64_t dur = (std::max<int64_t>)(1, nextPts - pts);

            ComPtr<IMFSample> sample;
            HRESULT hr = MFCreateSample(&sample);
            if (SUCCEEDED(hr) && sample) {
                hr = sample->AddBuffer(buf);
                if (SUCCEEDED(hr)) hr = sample->SetSampleTime(pts);
                if (SUCCEEDED(hr)) hr = sample->SetSampleDuration(dur);
                if (SUCCEEDED(hr)) hr = m_impl->sinkWriter->WriteSample(m_impl->videoStreamIndex, sample.Get());
            }
            if (FAILED(hr)) {
                if (allowRetryFallback && s == 0) {
                    m_impl->dxgiBufferMode = false;
                }
                return false;
            }

            m_impl->lastVideoTs100ns = pts;
            m_impl->hasLastVideoTs = true;
            ++m_impl->cfrVideoFrameIndex;
            ++m_impl->videoSamplesWritten;
        }
        return true;
    };

    if (sharedBuf) {
        if (emitSlotsWithBuffer(sharedBuf.Get(), true)) {
            return true;
        }
        if (m_impl->dxgiBufferMode) {
            return false;
        }
    }

    ComPtr<IMFMediaBuffer> cpuBuf;
    if (!m_impl->CreateCpuNv12BufferFromTextureLocked(nv12Texture, cpuBuf)) {
        return false;
    }
    return emitSlotsWithBuffer(cpuBuf.Get(), false);
}

bool MFEncoder::SubmitAudioPcm(const int16_t* interleavedStereo,
                               uint32_t frameCount,
                               int64_t timestamp100ns) {
    if (frameCount == 0) {
        return true;
    }
    if (!interleavedStereo) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->recording || !m_impl->sinkWriter) {
        return false;
    }
    if (!m_impl->enableAudio || !m_impl->hasAudioStream) {
        return true;
    }

    return m_impl->SubmitAudioStreamLocked(m_impl->audioStreamIndex,
                                           m_impl->hasLastAudioTs,
                                           m_impl->lastAudioTs100ns,
                                           m_impl->audioSamplesWritten,
                                           interleavedStereo,
                                           frameCount,
                                           timestamp100ns);
}

bool MFEncoder::SubmitAudioMicPcm(const int16_t* interleavedStereo,
                                  uint32_t frameCount,
                                  int64_t timestamp100ns) {
    if (frameCount == 0) {
        return true;
    }
    if (!interleavedStereo) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->recording || !m_impl->sinkWriter) {
        return false;
    }
    if (!m_impl->enableAudio || !m_impl->hasMicStream) {
        return true;
    }

    return m_impl->SubmitAudioStreamLocked(m_impl->micStreamIndex,
                                           m_impl->hasLastMicTs,
                                           m_impl->lastMicTs100ns,
                                           m_impl->micSamplesWritten,
                                           interleavedStereo,
                                           frameCount,
                                           timestamp100ns);
}

void MFEncoder::SetPaused(bool paused) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->recording || m_impl->paused == paused) {
        return;
    }

    if (paused) {
        m_impl->paused = true;
        if (m_impl->hasStartedClock) {
            m_impl->pauseStartQpc100ns = NowQpc100ns();
        }
    } else {
        if (m_impl->hasStartedClock && m_impl->pauseStartQpc100ns > 0) {
            const int64_t delta = NowQpc100ns() - m_impl->pauseStartQpc100ns;
            if (delta > 0) {
                m_impl->pausedDuration100ns += delta;
            }
        }
        m_impl->pauseStartQpc100ns = 0;
        m_impl->paused = false;
    }
}

void MFEncoder::RequestKeyFrame() {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->recording) {
        m_impl->forceKeyFramePending = true;
    }
}

bool MFEncoder::StopAndFinalize(std::string& outError) {
    outError.clear();

    ComPtr<IMFSinkWriter> writerToFinalize;
    ComPtr<IMFByteStream> streamToRelease;
    uint64_t totalSamples = 0;
    bool wasRecording = false;

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        wasRecording = m_impl->recording;
        m_impl->recording = false;
        m_impl->paused = false;
        writerToFinalize = std::move(m_impl->sinkWriter);
        streamToRelease = std::move(m_impl->byteStream);
        totalSamples = m_impl->videoSamplesWritten +
                       m_impl->audioSamplesWritten +
                       m_impl->micSamplesWritten;
        m_impl->ResetWriterResourcesLocked();
    }

    HRESULT finalizeHr = S_OK;
    if (writerToFinalize) {
        finalizeHr = writerToFinalize->Finalize();
        writerToFinalize.Reset();
    }
    streamToRelease.Reset();

    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->ShutdownMfIfStarted();
    }

    if (wasRecording && FAILED(finalizeHr)) {
        if (finalizeHr == MF_E_SINK_NO_SAMPLES_PROCESSED && totalSamples == 0) {
            outError = "IMFSinkWriter::Finalize failed: no A/V samples were processed (" +
                       FormatHr(finalizeHr) + ").";
        } else {
            outError = "IMFSinkWriter::Finalize failed: " + FormatHr(finalizeHr);
        }
        return false;
    }

    return true;
}

std::string MFEncoder::GetActiveEncoderName() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->activeEncoderName;
}

bool MFEncoder::IsDxgiBufferMode() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->dxgiBufferMode;
}

std::string MFEncoder::ProbeHardwareEncoderName(VideoCodec codec) {
    if (codec == VideoCodec::H264_SW_FALLBACK) {
        return "H.264 Yazılım (CPU)";
    }

    ScopedComInit comGuard;
    ScopedMfInit mfGuard;
    const bool isHevc = (codec == VideoCodec::HEVC_QSV);
    const GUID videoSubtype = isHevc ? MFVideoFormat_HEVC : MFVideoFormat_H264;
    if (!mfGuard.initialized) {
        return isHevc ? "GPU Donanım HEVC" : "GPU Donanım H.264";
    }

    MFT_REGISTER_TYPE_INFO outInfo{ MFMediaType_Video, videoSubtype };
    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    const UINT32 enumFlags =
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;

    std::string chosenRawName;
    if (SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, enumFlags, nullptr, &outInfo, &activates, &count)) &&
        activates) {
        for (UINT32 i = 0; i < count; ++i) {
            if (!activates[i]) {
                continue;
            }
            if (chosenRawName.empty()) {
                WCHAR friendly[256]{};
                UINT32 len = 0;
                if (SUCCEEDED(activates[i]->GetString(MFT_FRIENDLY_NAME_Attribute, friendly, 256, &len))) {
                    chosenRawName = WideToUtf8(friendly);
                }
            }
            activates[i]->Release();
        }
        CoTaskMemFree(activates);
    }

    if (!chosenRawName.empty()) {
        return ClassifyHardwareMftName(chosenRawName, isHevc);
    }
    return isHevc ? "GPU Donanım HEVC" : "GPU Donanım H.264";
}

namespace {

bool RunSyntheticEncoderSelfTest(
    const std::wstring& outMp4Path,
    uint32_t width,
    uint32_t height,
    uint32_t fps,
    uint32_t videoFrames,
    uint32_t audioChunks,
    uint32_t bitrateKbps,
    VideoCodec codec,
    std::string& outLog) {
    std::ostringstream log;
    outLog.clear();

    if (outMp4Path.empty()) {
        outLog = "SelfTest FAILED: output path is empty.";
        return false;
    }

    ScopedComInit comGuard;
    ScopedMfInit mfGuard;
    if (!mfGuard.initialized) {
        outLog = "SelfTest FAILED: MFStartup failed: " + FormatHr(mfGuard.startupHr);
        return false;
    }

    constexpr uint32_t kAudioFramesPerChunk = 960; // 20 ms @ 48 kHz

    const UINT createFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID3D11DeviceContext> d3dCtx;
    D3D_FEATURE_LEVEL featureLevel{};

    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        createFlags,
        nullptr,
        0,
        D3D11_SDK_VERSION,
        &d3dDevice,
        &featureLevel,
        &d3dCtx);

    bool usedWarp = false;
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            createFlags,
            nullptr,
            0,
            D3D11_SDK_VERSION,
            &d3dDevice,
            &featureLevel,
            &d3dCtx);
        usedWarp = SUCCEEDED(hr);
    }

    if (FAILED(hr) || !d3dDevice || !d3dCtx) {
        outLog = "SelfTest FAILED: D3D11CreateDevice failed: " + FormatHr(hr);
        return false;
    }

    ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(d3dDevice.As(&multithread)) && multithread) {
        multithread->SetMultithreadProtected(TRUE);
    }

    ComPtr<IMFDXGIDeviceManager> dxgiManager;
    UINT resetToken = 0;
    hr = MFCreateDXGIDeviceManager(&resetToken, &dxgiManager);
    if (FAILED(hr) || !dxgiManager) {
        outLog = "SelfTest FAILED: MFCreateDXGIDeviceManager failed: " + FormatHr(hr);
        return false;
    }

    hr = dxgiManager->ResetDevice(d3dDevice.Get(), resetToken);
    if (FAILED(hr)) {
        outLog = "SelfTest FAILED: IMFDXGIDeviceManager::ResetDevice failed: " + FormatHr(hr);
        return false;
    }

    D3D11_TEXTURE2D_DESC gpuDesc{};
    gpuDesc.Width = width;
    gpuDesc.Height = height;
    gpuDesc.MipLevels = 1;
    gpuDesc.ArraySize = 1;
    gpuDesc.Format = DXGI_FORMAT_NV12;
    gpuDesc.SampleDesc.Count = 1;
    gpuDesc.Usage = D3D11_USAGE_DEFAULT;
    gpuDesc.BindFlags = D3D11_BIND_RENDER_TARGET;

    ComPtr<ID3D11Texture2D> gpuNv12;
    hr = d3dDevice->CreateTexture2D(&gpuDesc, nullptr, &gpuNv12);
    if (FAILED(hr) || !gpuNv12) {
        outLog = "SelfTest FAILED: CreateTexture2D(NV12 GPU) failed: " + FormatHr(hr);
        return false;
    }

    D3D11_TEXTURE2D_DESC stageDesc{};
    stageDesc.Width = width;
    stageDesc.Height = height;
    stageDesc.MipLevels = 1;
    stageDesc.ArraySize = 1;
    stageDesc.Format = DXGI_FORMAT_NV12;
    stageDesc.SampleDesc.Count = 1;
    stageDesc.Usage = D3D11_USAGE_STAGING;
    stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    ComPtr<ID3D11Texture2D> stageNv12;
    hr = d3dDevice->CreateTexture2D(&stageDesc, nullptr, &stageNv12);
    if (FAILED(hr) || !stageNv12) {
        outLog = "SelfTest FAILED: CreateTexture2D(NV12 staging) failed: " + FormatHr(hr);
        return false;
    }

    AppConfig cfg;
    ApplyQualityPreset(cfg, QualityPreset::MinecraftPerformance);
    cfg.codec = codec;
    cfg.outputWidth = width;
    cfg.outputHeight = height;
    cfg.fps = fps;
    cfg.videoBitrateKbps = bitrateKbps;

    MFEncoder encoder(d3dDevice.Get(), d3dCtx.Get(), dxgiManager.Get());
    std::string err;
    if (!encoder.Start(outMp4Path, cfg, true, err)) {
        outLog = "SelfTest FAILED: MFEncoder::Start failed: " + err;
        return false;
    }

    log << "Resolution=" << width << "x" << height << "@" << fps
        << ", D3D11=" << (usedWarp ? "WARP" : "Hardware")
        << ", ActiveEncoder=" << encoder.GetActiveEncoderName()
        << ", DXGIBufferMode=" << (encoder.IsDxgiBufferMode() ? "true" : "false") << "\n";

    std::vector<uint8_t> uvRowBuf(width);
    for (uint32_t f = 0; f < videoFrames; ++f) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        hr = d3dCtx->Map(stageNv12.Get(), 0, D3D11_MAP_WRITE, 0, &mapped);
        if (FAILED(hr) || !mapped.pData) {
            std::string stopErr;
            (void)encoder.StopAndFinalize(stopErr);
            outLog = log.str() + "SelfTest FAILED: Staging Map failed at frame " + std::to_string(f);
            return false;
        }

        BYTE* base = static_cast<BYTE*>(mapped.pData);
        for (uint32_t y = 0; y < height; ++y) {
            BYTE* row = base + static_cast<size_t>(y) * mapped.RowPitch;
            const uint8_t luma = static_cast<uint8_t>(16 + ((y + f * 6) % 210));
            std::memset(row, luma, width);
        }
        BYTE* uvBase = base + static_cast<size_t>(height) * mapped.RowPitch;
        const uint8_t uVal = static_cast<uint8_t>(96 + (f % 64));
        const uint8_t vVal = static_cast<uint8_t>(160 - (f % 64));
        for (uint32_t x = 0; x < width; x += 2) {
            uvRowBuf[x] = uVal;
            uvRowBuf[x + 1] = vVal;
        }
        for (uint32_t y = 0; y < height / 2; ++y) {
            BYTE* uvRow = uvBase + static_cast<size_t>(y) * mapped.RowPitch;
            std::memcpy(uvRow, uvRowBuf.data(), width);
        }
        d3dCtx->Unmap(stageNv12.Get(), 0);
        d3dCtx->CopyResource(gpuNv12.Get(), stageNv12.Get());

        const int64_t ts = (static_cast<int64_t>(f) * kHundredsNsPerSec) / static_cast<int64_t>(fps);
        if (!encoder.SubmitVideoFrame(gpuNv12.Get(), ts)) {
            std::string stopErr;
            (void)encoder.StopAndFinalize(stopErr);
            outLog = log.str() + "SelfTest FAILED: SubmitVideoFrame failed at frame " + std::to_string(f);
            return false;
        }
    }

    std::vector<int16_t> pcm(kAudioFramesPerChunk * kAudioChannels, 0);
    constexpr double kTwoPi = 6.28318530717958647692;
    constexpr double kFreqHz = 440.0;
    constexpr double kAmplitude = 1800.0;

    for (uint32_t c = 0; c < audioChunks; ++c) {
        for (uint32_t i = 0; i < kAudioFramesPerChunk; ++i) {
            const uint64_t sampleIdx = static_cast<uint64_t>(c) * kAudioFramesPerChunk + i;
            const double tSec = static_cast<double>(sampleIdx) / static_cast<double>(kAudioSampleRate);
            const int16_t s = static_cast<int16_t>(std::sin(kTwoPi * kFreqHz * tSec) * kAmplitude);
            pcm[static_cast<size_t>(i) * 2] = s;
            pcm[static_cast<size_t>(i) * 2 + 1] = s;
        }
        const int64_t audioTs =
            (static_cast<int64_t>(c) * kAudioFramesPerChunk * kHundredsNsPerSec) /
            static_cast<int64_t>(kAudioSampleRate);
        if (!encoder.SubmitAudioPcm(pcm.data(), kAudioFramesPerChunk, audioTs)) {
            std::string stopErr;
            (void)encoder.StopAndFinalize(stopErr);
            outLog = log.str() + "SelfTest FAILED: SubmitAudioPcm failed at chunk " + std::to_string(c);
            return false;
        }
    }

    if (!encoder.StopAndFinalize(err)) {
        outLog = log.str() + "SelfTest FAILED: StopAndFinalize failed: " + err;
        return false;
    }

    std::error_code fsErr;
    const std::filesystem::path outFsPath(outMp4Path);
    if (!std::filesystem::exists(outFsPath, fsErr)) {
        outLog = log.str() + "SelfTest FAILED: Output file does not exist.";
        return false;
    }

    const uintmax_t fileSize = std::filesystem::file_size(outFsPath, fsErr);
    if (fsErr || fileSize <= 10240) {
        outLog = log.str() + "SelfTest FAILED: Output MP4 too small (" + std::to_string(fileSize) + " bytes).";
        return false;
    }

    log << "VideoFrames=" << videoFrames << ", AudioChunks=" << audioChunks
        << ", OutputBytes=" << fileSize << ", Status=PASS";
    outLog = log.str();
    return true;
}

bool VerifyCfrLagPacing(
    const std::wstring& refMp4Path,
    ID3D11Device* d3dDevice,
    ID3D11DeviceContext* d3dCtx,
    IMFDXGIDeviceManager* dxgiManager,
    ID3D11Texture2D* gpuNv12,
    std::string& outReport) {
    const std::wstring cfrPath = refMp4Path + L".cfr_lag_check.mp4";
    std::error_code ec;
    std::filesystem::remove(cfrPath, ec);

    AppConfig cfg;
    ApplyQualityPreset(cfg, QualityPreset::MinecraftPerformance);
    cfg.outputWidth = 1280;
    cfg.outputHeight = 720;
    cfg.fps = 60;
    cfg.codec = VideoCodec::H264_QSV;
    cfg.videoBitrateKbps = 8500;

    MFEncoder enc(d3dDevice, d3dCtx, dxgiManager);
    std::string err;
    if (!enc.Start(cfrPath, cfg, false, err)) {
        outReport = "CFR Start failed: " + err;
        return false;
    }

    // Feed 30 captured frames spaced 66.67 ms apart (15 FPS real capture over 2.0 s) into a 60 FPS encoder.
    for (uint32_t i = 0; i < 30; ++i) {
        const int64_t ts100ns = (static_cast<int64_t>(i) * kHundredsNsPerSec) / 15LL;
        if (!enc.SubmitVideoFrame(gpuNv12, ts100ns)) {
            std::string ignoreErr;
            (void)enc.StopAndFinalize(ignoreErr);
            std::filesystem::remove(cfrPath, ec);
            outReport = "CFR SubmitVideoFrame failed at " + std::to_string(i);
            return false;
        }
    }

    if (!enc.StopAndFinalize(err)) {
        std::filesystem::remove(cfrPath, ec);
        outReport = "CFR StopAndFinalize failed: " + err;
        return false;
    }

    uint64_t readFrames = 0;
    double durSec = 0.0;
    {
        ComPtr<IMFSourceReader> reader;
        ComPtr<IMFByteStream> bs;
        HRESULT hr = ::MFCreateSourceReaderFromURL(cfrPath.c_str(), nullptr, &reader);
        if (FAILED(hr) || !reader) {
            ComPtr<IStream> winSt;
            if (SUCCEEDED(::SHCreateStreamOnFileEx(
                    cfrPath.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &winSt)) &&
                winSt &&
                SUCCEEDED(::MFCreateMFByteStreamOnStream(winSt.Get(), &bs)) &&
                bs) {
                hr = ::MFCreateSourceReaderFromByteStream(bs.Get(), nullptr, &reader);
            }
        }
        if (SUCCEEDED(hr) && reader) {
            PROPVARIANT var{};
            ::PropVariantInit(&var);
            if (SUCCEEDED(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &var)) &&
                var.vt == VT_UI8) {
                durSec = static_cast<double>(var.uhVal.QuadPart) / static_cast<double>(kHundredsNsPerSec);
            }
            ::PropVariantClear(&var);
            for (;;) {
                DWORD idx = 0, flags = 0;
                LONGLONG ts = 0;
                ComPtr<IMFSample> smp;
                if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &flags, &ts, &smp))) break;
                if (smp) ++readFrames;
                if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) break;
            }
        }
    }
    std::filesystem::remove(cfrPath, ec);

    // Expect 29 intervals * 4 slots + 1 final = 117 frames over ~1.95 s (never ~0.50 s 2x/4x speed-up!)
    const bool ok = (readFrames >= 115 && readFrames <= 125 && durSec >= 1.90 && durSec <= 2.10);
    std::ostringstream oss;
    oss << "CfrLagTest(15fps_in_60fps)=" << (ok ? "PASS" : "FAIL")
        << "(frames=" << readFrames << ", durSec=" << durSec << ")";
    outReport = oss.str();
    return ok;
}

bool VerifyGpuScalerPoolOrder(
    const std::wstring& refMp4Path,
    D3D11Context& d3d,
    std::string& outReport) {
    const std::wstring poolPath = refMp4Path + L".pool_order_check.mp4";
    std::error_code ec;
    std::filesystem::remove(poolPath, ec);

    GpuScaler scaler;
    std::string err;
    if (!scaler.Initialize(&d3d, 1280, 720, 1280, 720, err)) {
        outReport = "GpuScalerPoolTest Initialize failed: " + err;
        return false;
    }

    D3D11_TEXTURE2D_DESC bgraDesc{};
    bgraDesc.Width = 1280;
    bgraDesc.Height = 720;
    bgraDesc.MipLevels = 1;
    bgraDesc.ArraySize = 1;
    bgraDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bgraDesc.SampleDesc = {1, 0};
    bgraDesc.Usage = D3D11_USAGE_DEFAULT;
    bgraDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

    D3D11_TEXTURE2D_DESC stageDesc = bgraDesc;
    stageDesc.Usage = D3D11_USAGE_STAGING;
    stageDesc.BindFlags = 0;
    stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    ComPtr<ID3D11Texture2D> gpuBgra;
    ComPtr<ID3D11Texture2D> stageBgra;
    if (FAILED(d3d.GetDevice()->CreateTexture2D(&bgraDesc, nullptr, &gpuBgra)) || !gpuBgra ||
        FAILED(d3d.GetDevice()->CreateTexture2D(&stageDesc, nullptr, &stageBgra)) || !stageBgra) {
        outReport = "GpuScalerPoolTest BGRA CreateTexture2D failed";
        return false;
    }

    AppConfig cfg;
    ApplyQualityPreset(cfg, QualityPreset::MinecraftPerformance);
    cfg.outputWidth = 1280;
    cfg.outputHeight = 720;
    cfg.fps = 60;
    cfg.codec = VideoCodec::H264_QSV;
    cfg.videoBitrateKbps = 8500;

    MFEncoder enc(d3d.GetDevice(), d3d.GetContext(), d3d.GetMFDeviceManager());
    if (!enc.Start(poolPath, cfg, false, err)) {
        outReport = "GpuScalerPoolTest MFEncoder::Start failed: " + err;
        return false;
    }

    constexpr uint32_t kTotalFrames = 120;
    const size_t initialPoolSize = scaler.GetPoolSize();
    double sumProcessMs = 0.0;
    double sumPost32Ms = 0.0;
    double maxPost32Ms = 0.0;
    uint32_t post32Count = 0;
    bool skipUnchangedOk = true;

    for (uint32_t f = 0; f < kTotalFrames; ++f) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(d3d.GetContext()->Map(stageBgra.Get(), 0, D3D11_MAP_WRITE, 0, &mapped)) || !mapped.pData) {
            std::string ignoreErr;
            (void)enc.StopAndFinalize(ignoreErr);
            std::filesystem::remove(poolPath, ec);
            outReport = "GpuScalerPoolTest Map failed at frame " + std::to_string(f);
            return false;
        }
        const uint32_t barX = (f * 10u) % (1280u - 64u);
        const uint8_t bgB = static_cast<uint8_t>((f * 5u) % 200u);
        for (uint32_t y = 0; y < 720; ++y) {
            uint8_t* row = static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch;
            for (uint32_t x = 0; x < 1280; ++x) {
                const bool inBar = (x >= barX && x < barX + 64u && y >= 280u && y < 440u);
                row[x * 4 + 0] = inBar ? 255 : bgB;
                row[x * 4 + 1] = inBar ? 255 : static_cast<uint8_t>((f * 3u) % 180u);
                row[x * 4 + 2] = inBar ? 255 : 40;
                row[x * 4 + 3] = 255;
            }
        }
        d3d.GetContext()->Unmap(stageBgra.Get(), 0);
        d3d.GetContext()->CopyResource(gpuBgra.Get(), stageBgra.Get());

        ID3D11Texture2D* nv12Out = nullptr;
        const int64_t t0 = NowQpc100ns();
        const bool procOk = scaler.ProcessFrame(gpuBgra.Get(), &nv12Out, false);
        const int64_t t1 = NowQpc100ns();
        if (!procOk || !nv12Out) {
            std::string ignoreErr;
            (void)enc.StopAndFinalize(ignoreErr);
            std::filesystem::remove(poolPath, ec);
            outReport = "GpuScalerPoolTest ProcessFrame failed at frame " + std::to_string(f);
            return false;
        }
        const double procMs = static_cast<double>((std::max<int64_t>)(0, t1 - t0)) / 10000.0;
        sumProcessMs += procMs;
        if (f >= 32) {
            sumPost32Ms += procMs;
            maxPost32Ms = (std::max)(maxPost32Ms, procMs);
            ++post32Count;
        }

        // Verify skipIfUnchanged always returns the exact last rendered NV12 texture (no stale-frame jump).
        if (f == 45 || f == 90) {
            ID3D11Texture2D* sameOut = nullptr;
            if (!scaler.ProcessFrame(gpuBgra.Get(), &sameOut, true) || sameOut != nv12Out) {
                skipUnchangedOk = false;
            }
        }

        scaler.AcquireSlotRef(nv12Out);
        const int64_t ts = (static_cast<int64_t>(f) * kHundredsNsPerSec) / 60LL;
        const bool subOk = enc.SubmitVideoFrame(nv12Out, ts);
        scaler.ReleaseSlotRef(nv12Out);
        if (!subOk) {
            std::string ignoreErr;
            (void)enc.StopAndFinalize(ignoreErr);
            std::filesystem::remove(poolPath, ec);
            outReport = "GpuScalerPoolTest SubmitVideoFrame failed at frame " + std::to_string(f);
            return false;
        }
    }

    if (!enc.StopAndFinalize(err)) {
        std::filesystem::remove(poolPath, ec);
        outReport = "GpuScalerPoolTest StopAndFinalize failed: " + err;
        return false;
    }

    const uintmax_t bytes = std::filesystem::exists(poolPath, ec) ? std::filesystem::file_size(poolPath, ec) : 0;
    std::filesystem::remove(poolPath, ec);
    const double avgMs = sumProcessMs / static_cast<double>(kTotalFrames);
    const double post32AvgMs = (post32Count > 0) ? (sumPost32Ms / static_cast<double>(post32Count)) : 0.0;
    const bool poolBounded = (scaler.GetPoolSize() == initialPoolSize);
    const bool throughputOk = (post32AvgMs < 10.0 && maxPost32Ms < 35.0);
    const bool ok = (bytes > 10240) && poolBounded && skipUnchangedOk && throughputOk;
    std::ostringstream oss;
    oss << "GpuScalerPoolTest(120frames)=" << (ok ? "PASS" : "FAIL")
        << "(bytes=" << bytes
        << ", pool=" << scaler.GetPoolSize()
        << ", avgMs=" << avgMs
        << ", post32AvgMs=" << post32AvgMs
        << ", post32MaxMs=" << maxPost32Ms
        << ", skipMatch=" << (skipUnchangedOk ? 1 : 0) << ")";
    outReport = oss.str();
    return ok;
}

} // namespace

bool MFEncoder::RunEncoderSelfTest(const std::wstring& outMp4Path, std::string& outLog) {
    if (!RunSyntheticEncoderSelfTest(
            outMp4Path, 1280, 720, 60, 60, 50, 8500, VideoCodec::H264_QSV, outLog)) {
        return false;
    }

    ScopedComInit comGuard;
    ScopedMfInit mfGuard;
    if (!mfGuard.initialized) {
        outLog += "\nCFR Check FAILED: MFStartup";
        return false;
    }
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    if (FAILED(::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)) || !dev) {
        (void)::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    }
    ComPtr<IMFDXGIDeviceManager> dxgiMgr;
    UINT token = 0;
    if (!dev || FAILED(::MFCreateDXGIDeviceManager(&token, &dxgiMgr)) || !dxgiMgr || FAILED(dxgiMgr->ResetDevice(dev.Get(), token))) {
        outLog += "\nCFR Check FAILED: D3D11/DXGI init";
        return false;
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = 1280;
    td.Height = 720;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc = { 1, 0 };
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    std::vector<uint8_t> initNv12(1280u * 720u * 3u / 2u, 128);
    D3D11_SUBRESOURCE_DATA srd{ initNv12.data(), 1280u, 0 };
    ComPtr<ID3D11Texture2D> gpuTex;
    if (FAILED(dev->CreateTexture2D(&td, &srd, &gpuTex)) || !gpuTex) {
        outLog += "\nCFR Check FAILED: CreateTexture2D";
        return false;
    }
    std::string cfrReport;
    const bool cfrOk = VerifyCfrLagPacing(outMp4Path, dev.Get(), ctx.Get(), dxgiMgr.Get(), gpuTex.Get(), cfrReport);
    outLog += "\n" + cfrReport;

    bool poolOk = false;
    D3D11Context d3dWrapper;
    std::string d3dErr;
    if (d3dWrapper.Initialize(d3dErr)) {
        std::string poolReport;
        poolOk = VerifyGpuScalerPoolOrder(outMp4Path, d3dWrapper, poolReport);
        outLog += "\n" + poolReport;
    } else {
        outLog += "\nGpuScalerPoolTest FAILED: D3D11Context::Initialize failed: " + d3dErr;
    }
    return cfrOk && poolOk;
}

bool MFEncoder::RunEncoder4kSelfTest(const std::wstring& outMp4Path, std::string& outLog) {
    return RunSyntheticEncoderSelfTest(
        outMp4Path, 3840, 2160, 30, 30, 50, 35000, VideoCodec::H264_QSV, outLog);
}

} // namespace obslite
