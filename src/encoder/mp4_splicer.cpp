#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "encoder/mp4_splicer.h"
#include "encoder/mf_encoder.h"

#include <windows.h>
#include <d3d11.h>
#include <shlwapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace obslite {

namespace {

using Microsoft::WRL::ComPtr;

constexpr int64_t kHundredsNsPerSec = 10000000LL;

std::string FormatHrHex(HRESULT hr) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned int>(hr));
    return std::string(buf);
}

struct SplicerComGuard {
    bool didInit = false;
    SplicerComGuard() {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        didInit = (hr == S_OK || hr == S_FALSE);
    }
    ~SplicerComGuard() {
        if (didInit) ::CoUninitialize();
    }
    SplicerComGuard(const SplicerComGuard&) = delete;
    SplicerComGuard& operator=(const SplicerComGuard&) = delete;
};

struct SplicerMfGuard {
    bool ok = false;
    SplicerMfGuard() {
        ok = SUCCEEDED(::MFStartup(MF_VERSION));
    }
    ~SplicerMfGuard() {
        if (ok) ::MFShutdown();
    }
    SplicerMfGuard(const SplicerMfGuard&) = delete;
    SplicerMfGuard& operator=(const SplicerMfGuard&) = delete;
};

std::vector<CutInterval100ns> MergeCutIntervals(std::vector<CutInterval100ns> raw) {
    std::vector<CutInterval100ns> valid;
    valid.reserve(raw.size());
    for (const auto& c : raw) {
        const int64_t s = (std::max)(0LL, c.start100ns);
        const int64_t e = c.end100ns;
        if (e > s) {
            valid.push_back(CutInterval100ns{ s, e });
        }
    }
    if (valid.empty()) {
        return valid;
    }

    std::sort(valid.begin(), valid.end(), [](const CutInterval100ns& a, const CutInterval100ns& b) {
        if (a.start100ns != b.start100ns) return a.start100ns < b.start100ns;
        return a.end100ns < b.end100ns;
    });

    std::vector<CutInterval100ns> merged;
    merged.push_back(valid.front());
    for (size_t i = 1; i < valid.size(); ++i) {
        auto& back = merged.back();
        if (valid[i].start100ns <= back.end100ns) {
            back.end100ns = (std::max)(back.end100ns, valid[i].end100ns);
        } else {
            merged.push_back(valid[i]);
        }
    }
    return merged;
}

bool OpenSourceReaderRobust(
    const std::wstring& inputPath,
    ComPtr<IMFSourceReader>& outReader,
    ComPtr<IMFByteStream>& outStream,
    std::string& outError) {
    ComPtr<IMFAttributes> attrs;
    HRESULT hr = ::MFCreateAttributes(&attrs, 2);
    if (FAILED(hr) || !attrs) {
        outError = "MFCreateAttributes(reader) failed: " + FormatHrHex(hr);
        return false;
    }
    attrs->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE);

    hr = ::MFCreateSourceReaderFromURL(inputPath.c_str(), attrs.Get(), &outReader);
    if (SUCCEEDED(hr) && outReader) {
        return true;
    }

    ComPtr<IStream> winStream;
    HRESULT hrSt = ::SHCreateStreamOnFileEx(
        inputPath.c_str(),
        STGM_READ | STGM_SHARE_DENY_NONE,
        FILE_ATTRIBUTE_NORMAL,
        FALSE,
        nullptr,
        &winStream);
    if (SUCCEEDED(hrSt) && winStream) {
        hrSt = ::MFCreateMFByteStreamOnStream(winStream.Get(), &outStream);
    }
    if (SUCCEEDED(hrSt) && outStream) {
        const HRESULT hrBs = ::MFCreateSourceReaderFromByteStream(outStream.Get(), attrs.Get(), &outReader);
        if (SUCCEEDED(hrBs) && outReader) {
            return true;
        }
        outError = "MFCreateSourceReader failed: " + FormatHrHex(hr) + " (ByteStream: " + FormatHrHex(hrBs) + ")";
        return false;
    }

    outError = "MFCreateSourceReaderFromURL failed: " + FormatHrHex(hr);
    return false;
}

bool OpenSinkWriterRobust(
    const std::wstring& outputPath,
    ComPtr<IMFSinkWriter>& outWriter,
    ComPtr<IMFByteStream>& outStream,
    std::string& outError) {
    ComPtr<IMFAttributes> attrs;
    HRESULT hr = ::MFCreateAttributes(&attrs, 3);
    if (FAILED(hr) || !attrs) {
        outError = "MFCreateAttributes(writer) failed: " + FormatHrHex(hr);
        return false;
    }
    attrs->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE);
    attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);

    hr = ::MFCreateSinkWriterFromURL(outputPath.c_str(), nullptr, attrs.Get(), &outWriter);
    if (SUCCEEDED(hr) && outWriter) {
        return true;
    }

    ComPtr<IStream> winStream;
    HRESULT hrSt = ::SHCreateStreamOnFileEx(
        outputPath.c_str(),
        STGM_CREATE | STGM_READWRITE | STGM_SHARE_DENY_WRITE,
        FILE_ATTRIBUTE_NORMAL,
        TRUE,
        nullptr,
        &winStream);
    if (SUCCEEDED(hrSt) && winStream) {
        hrSt = ::MFCreateMFByteStreamOnStream(winStream.Get(), &outStream);
    }
    if (SUCCEEDED(hrSt) && outStream) {
        const HRESULT hrBs = ::MFCreateSinkWriterFromURL(L"recording.mp4", outStream.Get(), attrs.Get(), &outWriter);
        if (SUCCEEDED(hrBs) && outWriter) {
            return true;
        }
        outError = "MFCreateSinkWriterFromURL failed: " + FormatHrHex(hr) + " (ByteStream: " + FormatHrHex(hrBs) + ")";
        return false;
    }

    outError = "MFCreateSinkWriterFromURL failed: " + FormatHrHex(hr);
    return false;
}

} // namespace

bool SpliceTrimmedMp4(
    const std::wstring& inputMp4Path,
    const std::wstring& outputMp4Path,
    const std::vector<CutInterval100ns>& rawCuts,
    std::string& outError) {
    outError.clear();

    std::vector<CutInterval100ns> cuts = MergeCutIntervals(rawCuts);
    if (cuts.empty()) {
        std::error_code ec;
        std::filesystem::copy_file(
            inputMp4Path,
            outputMp4Path,
            std::filesystem::copy_options::overwrite_existing,
            ec);
        if (ec) {
            outError = "Dosya kopyalanamadi: " + ec.message();
            return false;
        }
        return true;
    }

    SplicerComGuard comGuard;
    SplicerMfGuard mfGuard;
    if (!mfGuard.ok) {
        outError = "MFStartup(splicer) failed.";
        return false;
    }

    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFByteStream> inStream;
    if (!OpenSourceReaderRobust(inputMp4Path, reader, inStream, outError)) {
        return false;
    }

    struct StreamDesc {
        DWORD srcIdx = 0;
        DWORD dstIdx = 0;
        bool isVideo = false;
        bool ended = false;
        bool hasLastOut = false;
        int64_t lastOutTs = 0;
        ComPtr<IMFMediaType> nativeType;
    };

    std::vector<StreamDesc> streams;
    int videoSlot = -1;

    for (DWORD i = 0; i < 16; ++i) {
        ComPtr<IMFMediaType> mt;
        const HRESULT hr = reader->GetNativeMediaType(i, 0, &mt);
        if (hr == MF_E_INVALIDSTREAMNUMBER) {
            break;
        }
        if (FAILED(hr) || !mt) {
            continue;
        }
        GUID major = GUID_NULL;
        if (FAILED(mt->GetGUID(MF_MT_MAJOR_TYPE, &major))) {
            continue;
        }
        if (major != MFMediaType_Video && major != MFMediaType_Audio) {
            continue;
        }

        StreamDesc sd;
        sd.srcIdx = i;
        sd.isVideo = (major == MFMediaType_Video);
        sd.nativeType = mt;
        if (sd.isVideo && videoSlot < 0) {
            videoSlot = static_cast<int>(streams.size());
        }
        streams.push_back(std::move(sd));
    }

    if (videoSlot < 0) {
        outError = "MP4 kaynaginda video akisi bulunamadi.";
        return false;
    }

    // Pass 1: Collect video IDR/CleanPoint timestamps so cut resume points never reference discarded frames.
    std::vector<int64_t> keyframeTs;
    {
        (void)reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        const DWORD vSrc = streams[static_cast<size_t>(videoSlot)].srcIdx;
        HRESULT hrSel = reader->SetStreamSelection(vSrc, TRUE);
        if (FAILED(hrSel)) {
            outError = "Video akisi secilemedi: " + FormatHrHex(hrSel);
            return false;
        }

        for (;;) {
            DWORD actualIdx = 0;
            DWORD flags = 0;
            LONGLONG ts = 0;
            ComPtr<IMFSample> sample;
            const HRESULT hr = reader->ReadSample(vSrc, 0, &actualIdx, &flags, &ts, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR) != 0) {
                outError = "Video keyframe taramasi hatali: " + FormatHrHex(hr);
                return false;
            }
            if (sample) {
                UINT32 clean = 0;
                const bool isKf = (SUCCEEDED(sample->GetUINT32(MFSampleExtension_CleanPoint, &clean)) && clean != 0);
                if (isKf || keyframeTs.empty()) {
                    keyframeTs.push_back(ts);
                }
            }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
                break;
            }
        }
    }

    // Snap each cut end forward to the nearest valid keyframe (tiny -15ms tolerance catches exact keyframe hits).
    for (auto& c : cuts) {
        if (c.end100ns == (std::numeric_limits<int64_t>::max)()) {
            continue;
        }
        const int64_t minSnap = (std::max)(c.start100ns + 1LL, c.end100ns - 150000LL);
        int64_t snapped = (std::numeric_limits<int64_t>::max)();
        for (int64_t kf : keyframeTs) {
            if (kf >= minSnap) {
                snapped = kf;
                break;
            }
        }
        c.end100ns = snapped;
    }
    cuts = MergeCutIntervals(std::move(cuts));

    // Pass 2: Rewind to t=0 and losslessly copy kept A/V samples into output MP4.
    (void)reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    for (const auto& s : streams) {
        (void)reader->SetStreamSelection(s.srcIdx, TRUE);
    }

    PROPVARIANT varZero{};
    ::PropVariantInit(&varZero);
    varZero.vt = VT_I8;
    varZero.hVal.QuadPart = 0;
    const HRESULT hrSeek = reader->SetCurrentPosition(GUID_NULL, varZero);
    ::PropVariantClear(&varZero);
    if (FAILED(hrSeek)) {
        outError = "Okuyucu basa sarilamadi: " + FormatHrHex(hrSeek);
        return false;
    }

    ComPtr<IMFSinkWriter> writer;
    ComPtr<IMFByteStream> outStream;
    if (!OpenSinkWriterRobust(outputMp4Path, writer, outStream, outError)) {
        return false;
    }

    for (auto& s : streams) {
        HRESULT hrAdd = writer->AddStream(s.nativeType.Get(), &s.dstIdx);
        if (FAILED(hrAdd)) {
            outError = "AddStream(splicer) failed: " + FormatHrHex(hrAdd);
            return false;
        }
        HRESULT hrIn = writer->SetInputMediaType(s.dstIdx, s.nativeType.Get(), nullptr);
        if (FAILED(hrIn)) {
            outError = "SetInputMediaType(splicer) failed: " + FormatHrHex(hrIn);
            return false;
        }
    }

    const HRESULT hrBegin = writer->BeginWriting();
    if (FAILED(hrBegin)) {
        outError = "BeginWriting(splicer) failed: " + FormatHrHex(hrBegin);
        return false;
    }

    size_t endedCount = 0;
    uint64_t videoSamplesWritten = 0;
    uint64_t totalSamplesWritten = 0;

    while (endedCount < streams.size()) {
        DWORD actualIdx = 0;
        DWORD flags = 0;
        LONGLONG llTs = 0;
        ComPtr<IMFSample> sample;
        const HRESULT hr = reader->ReadSample(MF_SOURCE_READER_ANY_STREAM, 0, &actualIdx, &flags, &llTs, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR) != 0) {
            outError = "ReadSample(splicer) failed: " + FormatHrHex(hr);
            return false;
        }

        int slot = -1;
        for (size_t i = 0; i < streams.size(); ++i) {
            if (streams[i].srcIdx == actualIdx) {
                slot = static_cast<int>(i);
                break;
            }
        }

        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0 && slot >= 0 && !streams[static_cast<size_t>(slot)].ended) {
            streams[static_cast<size_t>(slot)].ended = true;
            ++endedCount;
        }

        if (!sample || slot < 0) {
            continue;
        }

        const int64_t ts = llTs;
        bool drop = false;
        int64_t removedBefore = 0;
        for (const auto& c : cuts) {
            if (ts >= c.start100ns && ts < c.end100ns) {
                drop = true;
                break;
            }
            if (c.end100ns <= ts) {
                removedBefore += (c.end100ns - c.start100ns);
            }
        }
        if (drop) {
            continue;
        }

        auto& sd = streams[static_cast<size_t>(slot)];
        int64_t outTs = (std::max)(0LL, ts - removedBefore);
        if (sd.hasLastOut && outTs <= sd.lastOutTs) {
            outTs = sd.lastOutTs + 1;
        }
        sd.hasLastOut = true;
        sd.lastOutTs = outTs;

        (void)sample->SetSampleTime(outTs);
        UINT64 rawDts = 0;
        if (SUCCEEDED(sample->GetUINT64(MFSampleExtension_DecodeTimestamp, &rawDts))) {
            const int64_t shiftedDts = (std::max)(0LL, static_cast<int64_t>(rawDts) - removedBefore);
            (void)sample->SetUINT64(
                MFSampleExtension_DecodeTimestamp,
                static_cast<UINT64>((std::min)(shiftedDts, outTs)));
        }

        const HRESULT hrWrite = writer->WriteSample(sd.dstIdx, sample.Get());
        if (FAILED(hrWrite)) {
            outError = "WriteSample(splicer) failed: " + FormatHrHex(hrWrite);
            return false;
        }

        ++totalSamplesWritten;
        if (sd.isVideo) {
            ++videoSamplesWritten;
        }
    }

    reader.Reset();
    inStream.Reset();

    if (videoSamplesWritten == 0 || totalSamplesWritten == 0) {
        outError = "Kirpma sonrasi video karesi kalmadi.";
        return false;
    }

    const HRESULT hrFin = writer->Finalize();
    writer.Reset();
    outStream.Reset();
    if (FAILED(hrFin)) {
        outError = "Finalize(splicer) failed: " + FormatHrHex(hrFin);
        return false;
    }

    return true;
}

bool RunMacroTrimAndSpeedSelfTest(const std::wstring& outMp4Path, std::string& outLog) {
    SplicerComGuard comGuard;
    std::ostringstream oss;

    // Step 1: Create D3D11 hardware device
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID3D11DeviceContext> d3dCtx;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL chosen = D3D_FEATURE_LEVEL_11_0;
    const UINT devFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr = ::D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, devFlags,
        levels, 2, D3D11_SDK_VERSION, &d3dDevice, &chosen, &d3dCtx);
    if (FAILED(hr) || !d3dDevice) {
        oss << "Status=FAIL (D3D11CreateDevice=" << FormatHrHex(hr) << ")";
        outLog = oss.str();
        return false;
    }

    SplicerMfGuard mfGuard;
    ComPtr<IMFDXGIDeviceManager> dxgiMgr;
    UINT resetToken = 0;
    if (SUCCEEDED(::MFCreateDXGIDeviceManager(&resetToken, &dxgiMgr)) && dxgiMgr) {
        (void)dxgiMgr->ResetDevice(d3dDevice.Get(), resetToken);
    }

    const std::wstring rawPath = outMp4Path + L".raw.mp4";
    std::error_code ec;
    std::filesystem::remove(rawPath, ec);
    std::filesystem::remove(outMp4Path, ec);

    AppConfig cfg;
    cfg.outputWidth = 1280;
    cfg.outputHeight = 720;
    cfg.fps = 30;
    cfg.codec = VideoCodec::H264_QSV;
    cfg.videoBitrateKbps = 6000;
    cfg.audioBitrateKbps = 192;
    cfg.keyframeIntervalSec = 1;
    cfg.liveMacrosEnabled = true;

    MFEncoder encoder(d3dDevice.Get(), d3dCtx.Get(), dxgiMgr.Get());
    std::string err;
    if (!encoder.Start(rawPath, cfg, true, err)) {
        oss << "Status=FAIL (EncoderStart=" << err << ")";
        outLog = oss.str();
        return false;
    }

    // Create simple NV12 test surface
    constexpr uint32_t kW = 1280;
    constexpr uint32_t kH = 720;
    std::vector<uint8_t> nv12Bytes(kW * kH * 3 / 2, 128);
    for (uint32_t y = 0; y < kH; ++y) {
        std::memset(nv12Bytes.data() + y * kW, static_cast<int>(24 + (y * 180) / kH), kW);
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = kW;
    td.Height = kH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc = { 1, 0 };
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;

    D3D11_SUBRESOURCE_DATA srd{};
    srd.pSysMem = nv12Bytes.data();
    srd.SysMemPitch = kW;
    ComPtr<ID3D11Texture2D> nv12Tex;
    hr = d3dDevice->CreateTexture2D(&td, &srd, &nv12Tex);
    if (FAILED(hr) || !nv12Tex) {
        encoder.StopAndFinalize(err);
        oss << "Status=FAIL (CreateNV12=" << FormatHrHex(hr) << ")";
        outLog = oss.str();
        return false;
    }

    // Encode 7 output seconds at 30 fps (0..2s: 1x, 2..3s: simulates 2x timelapse, 3..7s: 1x with keyframe at 5.0s)
    constexpr int kTotalSec = 7;
    constexpr int kTotalFrames = kTotalSec * 30;
    const int64_t frameDur100ns = kHundredsNsPerSec / 30LL;
    std::vector<int16_t> pcm(480 * 2, 0);
    double phase = 0.0;
    int audioIdx = 0;

    for (int f = 0; f < kTotalFrames; ++f) {
        if (f == 150) {
            // Exact resume boundary (t = 5.0 s) after cutting [3.0 s, 5.0 s)
            encoder.RequestKeyFrame();
        }
        const int64_t vTs = static_cast<int64_t>(f) * frameDur100ns;
        if (!encoder.SubmitVideoFrame(nv12Tex.Get(), vTs)) {
            encoder.StopAndFinalize(err);
            oss << "Status=FAIL (SubmitVideoFrame f=" << f << ")";
            outLog = oss.str();
            return false;
        }

        const int64_t targetAudioEnd = static_cast<int64_t>(f + 1) * frameDur100ns;
        while (static_cast<int64_t>(audioIdx) * 100000LL < targetAudioEnd) {
            const int64_t aTs = static_cast<int64_t>(audioIdx) * 100000LL;
            const double freq = (aTs >= 2 * kHundredsNsPerSec && aTs < 3 * kHundredsNsPerSec) ? 880.0 : 440.0;
            for (size_t s = 0; s < 480; ++s) {
                const int16_t v = static_cast<int16_t>(std::sin(phase) * 5000.0);
                pcm[s * 2 + 0] = v;
                pcm[s * 2 + 1] = v;
                phase += (2.0 * 3.14159265358979 * freq) / 48000.0;
            }
            if (!encoder.SubmitAudioPcm(pcm.data(), 480, aTs)) {
                encoder.StopAndFinalize(err);
                oss << "Status=FAIL (SubmitAudioPcm idx=" << audioIdx << ")";
                outLog = oss.str();
                return false;
            }
            ++audioIdx;
        }
    }

    if (!encoder.StopAndFinalize(err)) {
        oss << "Status=FAIL (StopAndFinalize=" << err << ")";
        outLog = oss.str();
        return false;
    }

    // Cut [3.0 s, 5.0 s) -> expected output duration ~ 5.0 s
    std::vector<CutInterval100ns> cuts = { CutInterval100ns{ 3 * kHundredsNsPerSec, 5 * kHundredsNsPerSec } };
    if (!SpliceTrimmedMp4(rawPath, outMp4Path, cuts, err)) {
        oss << "Status=FAIL (SpliceTrimmedMp4=" << err << ")";
        outLog = oss.str();
        return false;
    }

    std::filesystem::remove(rawPath, ec);

    // Measure resulting spliced duration via IMFSourceReader
    double outDurSec = 0.0;
    {
        ComPtr<IMFSourceReader> r;
        ComPtr<IMFByteStream> bs;
        std::string rErr;
        if (OpenSourceReaderRobust(outMp4Path, r, bs, rErr)) {
            PROPVARIANT var{};
            ::PropVariantInit(&var);
            if (SUCCEEDED(r->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &var)) &&
                var.vt == VT_UI8) {
                outDurSec = static_cast<double>(var.uhVal.QuadPart) / static_cast<double>(kHundredsNsPerSec);
            }
            ::PropVariantClear(&var);
        }
    }

    const uint64_t outBytes = std::filesystem::exists(outMp4Path, ec)
        ? static_cast<uint64_t>(std::filesystem::file_size(outMp4Path, ec))
        : 0ULL;
    const bool ok = (outBytes > 20000ULL) && (outDurSec >= 4.2 && outDurSec <= 5.6);

    oss << "Encoder=" << encoder.GetActiveEncoderName()
        << ", RawFrames=" << kTotalFrames
        << ", Cut=[3.0s,5.0s)"
        << ", SplicedDurationSec=" << outDurSec
        << ", OutputBytes=" << outBytes
        << ", Status=" << (ok ? "PASS" : "FAIL");
    outLog = oss.str();
    return ok;
}

} // namespace obslite
