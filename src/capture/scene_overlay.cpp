#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "capture/scene_overlay.h"
#include "capture/d3d11_context.h"

#include <windows.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <sstream>
#include <thread>

#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

namespace obslite {

namespace {

using Microsoft::WRL::ComPtr;

constexpr const char* kOverlayShaderHlsl = R"HLSL(
cbuffer OverlayCB : register(b0) {
    float4 rectNdc;   // x, y (top-left NDC), w, h (h negative down)
    float opacity;
    float mirrorX;
    float2 pad;
};
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};
VSOut VSMain(uint vid : SV_VertexID) {
    float2 corners[4] = {
        float2(0.0, 0.0),
        float2(1.0, 0.0),
        float2(0.0, 1.0),
        float2(1.0, 1.0)
    };
    float2 c = corners[vid];
    VSOut o;
    o.pos = float4(rectNdc.x + c.x * rectNdc.z, rectNdc.y + c.y * rectNdc.w, 0.0, 1.0);
    float u = (mirrorX > 0.5) ? (1.0 - c.x) : c.x;
    o.uv = float2(u, c.y);
    return o;
}
Texture2D texOverlay : register(t0);
SamplerState sampLinear : register(s0);
float4 PSMain(VSOut i) : SV_TARGET {
    float4 px = texOverlay.Sample(sampLinear, i.uv);
    px.a *= saturate(opacity);
    return px;
}
)HLSL";

struct OverlayCbData {
    float rectNdc[4];
    float opacity;
    float mirrorX;
    float pad[2];
};

struct ComScopeGuard {
    bool didInit = false;
    ComScopeGuard() {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        didInit = (hr == S_OK || hr == S_FALSE);
    }
    ~ComScopeGuard() {
        if (didInit) ::CoUninitialize();
    }
    ComScopeGuard(const ComScopeGuard&) = delete;
    ComScopeGuard& operator=(const ComScopeGuard&) = delete;
};

struct MfScopeGuard {
    bool ok = false;
    MfScopeGuard() { ok = SUCCEEDED(::MFStartup(MF_VERSION)); }
    ~MfScopeGuard() { if (ok) ::MFShutdown(); }
    MfScopeGuard(const MfScopeGuard&) = delete;
    MfScopeGuard& operator=(const MfScopeGuard&) = delete;
};

bool ContainsTokenCIW(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        hay.begin(), hay.end(),
        needle.begin(), needle.end(),
        [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
    return it != hay.end();
}

DXGI_FORMAT ResolveCanvasFormat(DXGI_FORMAT srcFmt) {
    switch (srcFmt) {
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        default:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
    }
}

bool LoadImageBgraFromFile(
    const std::wstring& path,
    std::vector<uint8_t>& outBgra,
    uint32_t& outW,
    uint32_t& outH) {
    outBgra.clear();
    outW = 0;
    outH = 0;
    if (path.empty()) return false;

    ComScopeGuard com;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        !factory) {
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(
            path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        !decoder) {
        return false;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame) {
        return false;
    }

    UINT origW = 0, origH = 0;
    if (FAILED(frame->GetSize(&origW, &origH)) || origW == 0 || origH == 0) {
        return false;
    }

    constexpr UINT kMaxSide = 1920u;
    ComPtr<IWICBitmapSource> src = frame;
    UINT targetW = origW;
    UINT targetH = origH;

    if (origW > kMaxSide || origH > kMaxSide) {
        const double s = (std::min)(
            static_cast<double>(kMaxSide) / static_cast<double>(origW),
            static_cast<double>(kMaxSide) / static_cast<double>(origH));
        targetW = (std::max)(1u, static_cast<UINT>(std::lround(static_cast<double>(origW) * s)));
        targetH = (std::max)(1u, static_cast<UINT>(std::lround(static_cast<double>(origH) * s)));

        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) && scaler &&
            SUCCEEDED(scaler->Initialize(frame.Get(), targetW, targetH, WICBitmapInterpolationModeFant))) {
            src = scaler;
        } else {
            targetW = origW;
            targetH = origH;
        }
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) || !converter) {
        return false;
    }
    if (FAILED(converter->Initialize(
            src.Get(),
            GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom))) {
        return false;
    }

    const UINT stride = targetW * 4u;
    outBgra.resize(static_cast<size_t>(stride) * targetH);
    if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(outBgra.size()), outBgra.data()))) {
        outBgra.clear();
        return false;
    }

    outW = targetW;
    outH = targetH;
    return true;
}

} // namespace

SceneOverlayManager::~SceneOverlayManager() {
    Shutdown();
}

std::vector<WebcamDeviceInfo> SceneOverlayManager::EnumWebcams() {
    std::vector<WebcamDeviceInfo> list;
    ComScopeGuard com;
    MfScopeGuard mf;
    if (!mf.ok) {
        return list;
    }

    ComPtr<IMFAttributes> attrs;
    if (FAILED(::MFCreateAttributes(&attrs, 1)) || !attrs) {
        return list;
    }
    if (FAILED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) {
        return list;
    }

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    if (FAILED(::MFEnumDeviceSources(attrs.Get(), &activates, &count)) || !activates) {
        return list;
    }

    for (UINT32 i = 0; i < count; ++i) {
        if (!activates[i]) continue;
        WCHAR nameBuf[256]{};
        WCHAR linkBuf[512]{};
        UINT32 len = 0;
        std::wstring friendly;
        std::wstring symLink;
        if (SUCCEEDED(activates[i]->GetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, nameBuf, 256, &len))) {
            friendly = nameBuf;
        }
        len = 0;
        if (SUCCEEDED(activates[i]->GetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, linkBuf, 512, &len))) {
            symLink = linkBuf;
        }
        activates[i]->Release();

        if (!friendly.empty() && !ContainsTokenCIW(friendly, L"OBS-Lite")) {
            WebcamDeviceInfo info;
            info.name = std::move(friendly);
            info.symLink = std::move(symLink);
            list.push_back(std::move(info));
        }
    }
    ::CoTaskMemFree(activates);
    return list;
}

bool SceneOverlayManager::ProbeImageDimensions(const std::wstring& path, uint32_t& outW, uint32_t& outH) {
    outW = 0;
    outH = 0;
    if (path.empty()) return false;

    ComScopeGuard com;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        !factory) {
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromFilename(
            path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        !decoder) {
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame) {
        return false;
    }
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) {
        return false;
    }
    outW = w;
    outH = h;
    return true;
}

bool SceneOverlayManager::Initialize(D3D11Context* ctx, std::string& outError) {
    Shutdown();
    outError.clear();
    if (!ctx || !ctx->GetDevice() || !ctx->GetContext()) {
        outError = "D3D11Context is not ready for SceneOverlayManager.";
        return false;
    }
    m_ctx = ctx;
    ID3D11Device* dev = m_ctx->GetDevice();

    ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    HRESULT hr = ::D3DCompile(
        kOverlayShaderHlsl, std::strlen(kOverlayShaderHlsl),
        nullptr, nullptr, nullptr, "VSMain", "vs_4_0", 0, 0, &vsBlob, &errBlob);
    if (FAILED(hr) || !vsBlob) {
        outError = "Overlay VS compile failed.";
        return false;
    }
    hr = ::D3DCompile(
        kOverlayShaderHlsl, std::strlen(kOverlayShaderHlsl),
        nullptr, nullptr, nullptr, "PSMain", "ps_4_0", 0, 0, &psBlob, &errBlob);
    if (FAILED(hr) || !psBlob) {
        outError = "Overlay PS compile failed.";
        return false;
    }

    if (FAILED(dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs)) ||
        FAILED(dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps))) {
        outError = "CreateVertexShader/PixelShader failed for overlays.";
        Shutdown();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(OverlayCbData);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&cbDesc, nullptr, &m_cb))) {
        outError = "CreateBuffer(OverlayCB) failed.";
        Shutdown();
        return false;
    }

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(dev->CreateSamplerState(&samp, &m_sampler))) {
        outError = "CreateSamplerState failed for overlays.";
        Shutdown();
        return false;
    }

    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(dev->CreateBlendState(&blend, &m_blendState))) {
        outError = "CreateBlendState failed for overlays.";
        Shutdown();
        return false;
    }

    D3D11_RASTERIZER_DESC rast{};
    rast.FillMode = D3D11_FILL_SOLID;
    rast.CullMode = D3D11_CULL_NONE;
    rast.DepthClipEnable = TRUE;
    if (FAILED(dev->CreateRasterizerState(&rast, &m_rastState))) {
        outError = "CreateRasterizerState failed for overlays.";
        Shutdown();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = FALSE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(dev->CreateDepthStencilState(&ds, &m_depthState))) {
        outError = "CreateDepthStencilState failed for overlays.";
        Shutdown();
        return false;
    }

    m_initialized = true;
    return true;
}

void SceneOverlayManager::Shutdown() {
    std::vector<std::shared_ptr<RuntimeOverlay>> toStop;
    {
        std::lock_guard<std::mutex> lock(m_overlaysMutex);
        toStop.swap(m_overlays);
        m_hasVisible.store(false, std::memory_order_release);
    }
    for (const auto& ov : toStop) {
        StopWebcamWorker(ov);
    }

    m_canvasRtv.Reset();
    m_canvasTex.Reset();
    m_canvasW = 0;
    m_canvasH = 0;
    m_canvasFormat = DXGI_FORMAT_UNKNOWN;
    m_depthState.Reset();
    m_rastState.Reset();
    m_blendState.Reset();
    m_sampler.Reset();
    m_cb.Reset();
    m_ps.Reset();
    m_vs.Reset();
    m_ctx = nullptr;
    m_initialized = false;
}

void SceneOverlayManager::StopWebcamWorker(const std::shared_ptr<RuntimeOverlay>& ov) {
    if (!ov) return;
    ov->camStop.store(true, std::memory_order_release);
    if (ov->camThread.joinable()) {
        ov->camThread.join();
    }
}

void SceneOverlayManager::StartWebcamWorker(const std::shared_ptr<RuntimeOverlay>& ov) {
    if (!ov) return;
    ov->camStop.store(false, std::memory_order_release);
    ov->camThread = std::thread([ov]() {
        ComScopeGuard com;
        MfScopeGuard mf;
        if (!mf.ok) {
            return;
        }

        std::wstring targetLink = ov->cfg.pathOrSymLink;
        if (targetLink.empty()) {
            const auto cams = EnumWebcams();
            if (!cams.empty()) {
                targetLink = cams[0].symLink;
            }
        }
        if (targetLink.empty()) {
            return;
        }

        ComPtr<IMFAttributes> srcAttrs;
        if (FAILED(::MFCreateAttributes(&srcAttrs, 2)) || !srcAttrs) {
            return;
        }
        (void)srcAttrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        (void)srcAttrs->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, targetLink.c_str());

        ComPtr<IMFMediaSource> mediaSource;
        if (FAILED(::MFCreateDeviceSource(srcAttrs.Get(), &mediaSource)) || !mediaSource) {
            // Fallback to first active webcam if symbolic link changed
            const auto cams = EnumWebcams();
            if (cams.empty() || cams[0].symLink.empty()) {
                return;
            }
            (void)srcAttrs->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, cams[0].symLink.c_str());
            if (FAILED(::MFCreateDeviceSource(srcAttrs.Get(), &mediaSource)) || !mediaSource) {
                return;
            }
        }

        ComPtr<IMFAttributes> readerAttrs;
        (void)::MFCreateAttributes(&readerAttrs, 2);
        if (readerAttrs) {
            (void)readerAttrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
            (void)readerAttrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        }

        ComPtr<IMFSourceReader> reader;
        if (FAILED(::MFCreateSourceReaderFromMediaSource(mediaSource.Get(), readerAttrs.Get(), &reader)) || !reader) {
            mediaSource->Shutdown();
            return;
        }

        // Pick best native resolution <= 1280x720 with good FPS
        ComPtr<IMFMediaType> bestNative;
        uint64_t bestScore = 0;
        for (DWORD idx = 0;; ++idx) {
            ComPtr<IMFMediaType> nt;
            if (reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, idx, &nt) != S_OK) {
                break;
            }
            UINT32 w = 0, h = 0, fpsNum = 30, fpsDen = 1;
            if (FAILED(::MFGetAttributeSize(nt.Get(), MF_MT_FRAME_SIZE, &w, &h)) || w == 0 || h == 0) {
                continue;
            }
            (void)::MFGetAttributeRatio(nt.Get(), MF_MT_FRAME_RATE, &fpsNum, &fpsDen);
            const double fps = (fpsDen > 0) ? (static_cast<double>(fpsNum) / static_cast<double>(fpsDen)) : 30.0;
            uint64_t score = 0;
            if (w <= 1280 && h <= 720 && fps >= 24.0) {
                score = 1000000000ULL + static_cast<uint64_t>(w) * h + static_cast<uint64_t>(fps) * 100ULL;
            } else if (w <= 1920 && h <= 1080) {
                score = 500000000ULL + static_cast<uint64_t>(fps) * 1000ULL - static_cast<uint64_t>(w);
            } else {
                score = 1000ULL + static_cast<uint64_t>(fps);
            }
            if (score > bestScore) {
                bestScore = score;
                bestNative = nt;
            }
        }
        if (bestNative) {
            (void)reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, bestNative.Get());
        }

        ComPtr<IMFMediaType> outMt;
        if (SUCCEEDED(::MFCreateMediaType(&outMt)) && outMt) {
            (void)outMt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            (void)outMt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            (void)reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, outMt.Get());
        }

        UINT32 frameW = 640, frameH = 480;
        LONG srcStride = 0;
        {
            ComPtr<IMFMediaType> curMt;
            if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &curMt)) && curMt) {
                (void)::MFGetAttributeSize(curMt.Get(), MF_MT_FRAME_SIZE, &frameW, &frameH);
                UINT32 rawStride = 0;
                if (SUCCEEDED(curMt->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride))) {
                    srcStride = static_cast<LONG>(rawStride);
                }
            }
        }
        if (frameW == 0) frameW = 640;
        if (frameH == 0) frameH = 480;

        std::vector<uint8_t> staging;
        while (!ov->camStop.load(std::memory_order_acquire)) {
            DWORD actualIdx = 0;
            DWORD flags = 0;
            LONGLONG ts = 0;
            ComPtr<IMFSample> sample;
            const HRESULT hr = reader->ReadSample(
                MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &actualIdx, &flags, &ts, &sample);
            if (ov->camStop.load(std::memory_order_acquire)) {
                break;
            }
            if (FAILED(hr) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) != 0) {
                ::Sleep(30);
                continue;
            }
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
                ComPtr<IMFMediaType> curMt;
                if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &curMt)) && curMt) {
                    (void)::MFGetAttributeSize(curMt.Get(), MF_MT_FRAME_SIZE, &frameW, &frameH);
                    UINT32 rawStride = 0;
                    if (SUCCEEDED(curMt->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride))) {
                        srcStride = static_cast<LONG>(rawStride);
                    }
                }
            }
            if (!sample) {
                ::Sleep(8);
                continue;
            }

            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) {
                continue;
            }
            BYTE* ptr = nullptr;
            DWORD maxLen = 0, curLen = 0;
            if (FAILED(buf->Lock(&ptr, &maxLen, &curLen)) || !ptr || curLen < frameW * frameH * 4u) {
                if (ptr) buf->Unlock();
                continue;
            }

            const LONG rowPitch = (srcStride != 0) ? srcStride : static_cast<LONG>(frameW * 4u);
            const size_t dstRowBytes = static_cast<size_t>(frameW) * 4u;
            staging.resize(dstRowBytes * frameH);
            for (UINT32 y = 0; y < frameH; ++y) {
                const uint8_t* srcRow = (rowPitch > 0)
                    ? (ptr + static_cast<size_t>(y) * static_cast<size_t>(rowPitch))
                    : (ptr + static_cast<size_t>(frameH - 1u - y) * static_cast<size_t>(-rowPitch));
                uint8_t* dstRow = staging.data() + static_cast<size_t>(y) * dstRowBytes;
                std::memcpy(dstRow, srcRow, dstRowBytes);
                for (UINT32 x = 0; x < frameW; ++x) {
                    dstRow[x * 4u + 3u] = 255u;
                }
            }
            buf->Unlock();

            {
                std::lock_guard<std::mutex> fLock(ov->camFrameMutex);
                ov->camBgra.swap(staging);
                ov->camW = frameW;
                ov->camH = frameH;
                ++ov->camFrameSeq;
            }
        }

        reader.Reset();
        if (mediaSource) {
            (void)mediaSource->Shutdown();
            mediaSource.Reset();
        }
    });
}

void SceneOverlayManager::SyncOverlays(const std::vector<SceneOverlayConfig>& configs) {
    if (!m_initialized || !m_ctx || !m_ctx->GetDevice()) {
        return;
    }

    std::vector<std::shared_ptr<RuntimeOverlay>> existing;
    std::vector<std::shared_ptr<RuntimeOverlay>> toStop;
    {
        std::lock_guard<std::mutex> lock(m_overlaysMutex);
        existing.swap(m_overlays);
    }

    std::vector<std::shared_ptr<RuntimeOverlay>> nextList;
    nextList.reserve(configs.size());
    bool anyVisible = false;

    for (const auto& cfg : configs) {
        if (cfg.visible) {
            anyVisible = true;
        }
        std::shared_ptr<RuntimeOverlay> found;
        for (auto& prev : existing) {
            if (prev &&
                prev->cfg.id == cfg.id &&
                prev->cfg.type == cfg.type &&
                prev->cfg.pathOrSymLink == cfg.pathOrSymLink) {
                found = prev;
                prev.reset();
                break;
            }
        }

        if (found) {
            const bool prevVis = found->cfg.visible;
            found->cfg = cfg;
            if (cfg.type == OverlaySourceType::Webcam) {
                if (!prevVis && cfg.visible) {
                    StartWebcamWorker(found);
                } else if (prevVis && !cfg.visible) {
                    StopWebcamWorker(found);
                }
            }
            nextList.push_back(std::move(found));
            continue;
        }

        auto ov = std::make_shared<RuntimeOverlay>();
        ov->cfg = cfg;
        if (cfg.type == OverlaySourceType::Image) {
            std::vector<uint8_t> pixels;
            uint32_t iw = 0, ih = 0;
            if (LoadImageBgraFromFile(cfg.pathOrSymLink, pixels, iw, ih) && !pixels.empty()) {
                D3D11_TEXTURE2D_DESC td{};
                td.Width = iw;
                td.Height = ih;
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc = { 1, 0 };
                td.Usage = D3D11_USAGE_IMMUTABLE;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                D3D11_SUBRESOURCE_DATA srd{ pixels.data(), iw * 4u, 0 };
                ComPtr<ID3D11Texture2D> tex;
                ComPtr<ID3D11ShaderResourceView> srv;
                if (SUCCEEDED(m_ctx->GetDevice()->CreateTexture2D(&td, &srd, &tex)) && tex &&
                    SUCCEEDED(m_ctx->GetDevice()->CreateShaderResourceView(tex.Get(), nullptr, &srv)) && srv) {
                    ov->gpuTex = std::move(tex);
                    ov->srv = std::move(srv);
                    ov->texW = iw;
                    ov->texH = ih;
                }
            }
        } else if (cfg.type == OverlaySourceType::Webcam && cfg.visible) {
            StartWebcamWorker(ov);
        }
        nextList.push_back(std::move(ov));
    }

    for (auto& leftover : existing) {
        if (leftover) {
            toStop.push_back(std::move(leftover));
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_overlaysMutex);
        m_overlays.swap(nextList);
        m_hasVisible.store(anyVisible, std::memory_order_release);
        m_layoutDirty = true;
    }

    for (const auto& oldOv : toStop) {
        StopWebcamWorker(oldOv);
    }
}

bool SceneOverlayManager::EnsureCanvasTarget(uint32_t width, uint32_t height, DXGI_FORMAT format) {
    if (!m_ctx || !m_ctx->GetDevice() || width == 0 || height == 0) {
        return false;
    }
    const DXGI_FORMAT safeFmt = ResolveCanvasFormat(format);
    if (m_canvasTex && m_canvasRtv && m_canvasW == width && m_canvasH == height && m_canvasFormat == safeFmt) {
        return true;
    }

    m_canvasRtv.Reset();
    m_canvasTex.Reset();

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = safeFmt;
    td.SampleDesc = { 1, 0 };
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(m_ctx->GetDevice()->CreateTexture2D(&td, nullptr, &tex)) || !tex ||
        FAILED(m_ctx->GetDevice()->CreateRenderTargetView(tex.Get(), nullptr, &rtv)) || !rtv) {
        return false;
    }

    m_canvasTex = std::move(tex);
    m_canvasRtv = std::move(rtv);
    m_canvasW = width;
    m_canvasH = height;
    m_canvasFormat = safeFmt;
    return true;
}

ID3D11Texture2D* SceneOverlayManager::CompositeIfNeeded(
    ID3D11Texture2D* baseTex,
    bool baseUnchanged,
    bool& outEffectiveUnchanged) {
    outEffectiveUnchanged = baseUnchanged;
    if (!baseTex || !m_initialized || !m_ctx || !m_ctx->GetContext() ||
        !m_hasVisible.load(std::memory_order_acquire)) {
        return baseTex;
    }

    D3D11_TEXTURE2D_DESC baseDesc{};
    baseTex->GetDesc(&baseDesc);
    if (baseDesc.Width == 0 || baseDesc.Height == 0) {
        return baseTex;
    }

    std::lock_guard<std::mutex> lock(m_overlaysMutex);

    bool anyDrawable = false;
    bool anyWebcamUpdated = false;
    std::vector<uint8_t> camStaging;

    for (const auto& ov : m_overlays) {
        if (!ov || !ov->cfg.visible) continue;
        if (ov->cfg.type == OverlaySourceType::Webcam) {
            uint64_t newSeq = 0;
            uint32_t cw = 0, ch = 0;
            {
                std::lock_guard<std::mutex> fLock(ov->camFrameMutex);
                if (ov->camFrameSeq != ov->uploadedSeq && ov->camW > 0 && ov->camH > 0 && !ov->camBgra.empty()) {
                    camStaging = ov->camBgra;
                    cw = ov->camW;
                    ch = ov->camH;
                    newSeq = ov->camFrameSeq;
                }
            }
            if (newSeq != 0 && cw > 0 && ch > 0) {
                auto passLock = m_ctx->LockContext();
                if (!ov->gpuTex || !ov->srv || ov->texW != cw || ov->texH != ch) {
                    D3D11_TEXTURE2D_DESC wd{};
                    wd.Width = cw;
                    wd.Height = ch;
                    wd.MipLevels = 1;
                    wd.ArraySize = 1;
                    wd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    wd.SampleDesc = { 1, 0 };
                    wd.Usage = D3D11_USAGE_DEFAULT;
                    wd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    ComPtr<ID3D11Texture2D> wTex;
                    ComPtr<ID3D11ShaderResourceView> wSrv;
                    if (SUCCEEDED(m_ctx->GetDevice()->CreateTexture2D(&wd, nullptr, &wTex)) && wTex &&
                        SUCCEEDED(m_ctx->GetDevice()->CreateShaderResourceView(wTex.Get(), nullptr, &wSrv)) && wSrv) {
                        ov->gpuTex = std::move(wTex);
                        ov->srv = std::move(wSrv);
                        ov->texW = cw;
                        ov->texH = ch;
                    }
                }
                if (ov->gpuTex && ov->srv) {
                    m_ctx->GetContext()->UpdateSubresource(
                        ov->gpuTex.Get(), 0, nullptr, camStaging.data(), cw * 4u, 0);
                    ov->uploadedSeq = newSeq;
                    anyWebcamUpdated = true;
                }
            }
        }
        if (ov->srv) {
            anyDrawable = true;
        }
    }

    if (!anyDrawable) {
        return baseTex;
    }

    if (baseUnchanged && !anyWebcamUpdated && !m_layoutDirty &&
        m_canvasTex && m_canvasW == baseDesc.Width && m_canvasH == baseDesc.Height) {
        outEffectiveUnchanged = true;
        return m_canvasTex.Get();
    }

    auto passLock = m_ctx->LockContext();
    if (!EnsureCanvasTarget(baseDesc.Width, baseDesc.Height, baseDesc.Format)) {
        return baseTex;
    }

    ID3D11DeviceContext* ctx = m_ctx->GetContext();
    ctx->CopyResource(m_canvasTex.Get(), baseTex);

    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(baseDesc.Width);
    vp.Height = static_cast<float>(baseDesc.Height);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    ID3D11RenderTargetView* rtv = m_canvasRtv.Get();
    ID3D11Buffer* cb = m_cb.Get();
    ID3D11SamplerState* samp = m_sampler.Get();
    const float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(m_rastState.Get());
    ctx->OMSetBlendState(m_blendState.Get(), blendFactor, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(m_depthState.Get(), 0);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetShader(m_ps.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetSamplers(0, 1, &samp);

    for (const auto& ov : m_overlays) {
        if (!ov || !ov->cfg.visible || !ov->srv) continue;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) && mapped.pData) {
            auto* cbData = static_cast<OverlayCbData*>(mapped.pData);
            cbData->rectNdc[0] = (2.0f * ov->cfg.normX) - 1.0f;
            cbData->rectNdc[1] = 1.0f - (2.0f * ov->cfg.normY);
            cbData->rectNdc[2] = 2.0f * ov->cfg.normW;
            cbData->rectNdc[3] = -2.0f * ov->cfg.normH;
            cbData->opacity = std::clamp(ov->cfg.opacity, 0.0f, 1.0f);
            cbData->mirrorX = ov->cfg.mirrorX ? 1.0f : 0.0f;
            cbData->pad[0] = 0.0f;
            cbData->pad[1] = 0.0f;
            ctx->Unmap(cb, 0);
        }

        ID3D11ShaderResourceView* srv = ov->srv.Get();
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->Draw(4, 0);
    }

    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);

    m_layoutDirty = false;
    outEffectiveUnchanged = false;
    return m_canvasTex.Get();
}

bool SceneOverlayManager::RunOverlaySelfTest(std::string& outReport) {
    std::ostringstream oss;
    ComScopeGuard com;

    const auto webcams = EnumWebcams();

    wchar_t tempDir[MAX_PATH]{};
    ::GetTempPathW(MAX_PATH, tempDir);
    const std::wstring pngPath = (std::filesystem::path(tempDir) / L"obslite_selftest_ov.png").wstring();
    std::error_code ec;
    std::filesystem::remove(pngPath, ec);

    // Write a 128x128 semi-transparent pure-blue BGRA PNG via WIC
    bool wrotePng = false;
    {
        std::vector<uint8_t> px(128u * 128u * 4u);
        for (size_t i = 0; i < 128u * 128u; ++i) {
            px[i * 4 + 0] = 255; // B
            px[i * 4 + 1] = 80;  // G
            px[i * 4 + 2] = 20;  // R
            px[i * 4 + 3] = 200; // A (~78% opacity)
        }
        ComPtr<IWICImagingFactory> fac;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> enc;
        ComPtr<IWICBitmapFrameEncode> frm;
        if (SUCCEEDED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac))) &&
            fac &&
            SUCCEEDED(fac->CreateStream(&stream)) && stream &&
            SUCCEEDED(stream->InitializeFromFilename(pngPath.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(fac->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && enc &&
            SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(enc->CreateNewFrame(&frm, nullptr)) && frm &&
            SUCCEEDED(frm->Initialize(nullptr)) &&
            SUCCEEDED(frm->SetSize(128, 128))) {
            WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
            if (SUCCEEDED(frm->SetPixelFormat(&pf)) &&
                SUCCEEDED(frm->WritePixels(128, 128u * 4u, static_cast<UINT>(px.size()), px.data())) &&
                SUCCEEDED(frm->Commit()) &&
                SUCCEEDED(enc->Commit())) {
                wrotePng = true;
            }
        }
    }

    uint32_t probeW = 0, probeH = 0;
    const bool probeOk = ProbeImageDimensions(pngPath, probeW, probeH) && (probeW == 128 && probeH == 128);

    D3D11Context d3d;
    std::string err;
    const bool d3dOk = d3d.Initialize(err);
    SceneOverlayManager mgr;
    const bool initOk = d3dOk && mgr.Initialize(&d3d, err);

    bool fastPathOk = false;
    bool blendOk = false;
    if (initOk && wrotePng) {
        constexpr uint32_t kW = 1280, kH = 720;
        std::vector<uint32_t> basePixels(static_cast<size_t>(kW) * kH, 0xFF1E1E1Eu);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = kW;
        td.Height = kH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc = { 1, 0 };
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA srd{ basePixels.data(), kW * 4u, 0 };
        ComPtr<ID3D11Texture2D> baseTex;
        d3d.GetDevice()->CreateTexture2D(&td, &srd, &baseTex);

        // Zero overlays -> fast path must return exact pointer without copying
        bool effUnchanged = false;
        ID3D11Texture2D* outEmpty = mgr.CompositeIfNeeded(baseTex.Get(), true, effUnchanged);
        fastPathOk = (outEmpty == baseTex.Get()) && effUnchanged && !mgr.HasVisibleOverlays();

        // Visible overlay at [0.5, 0.5, 0.25, 0.25]
        SceneOverlayConfig ov;
        ov.id = 1;
        ov.type = OverlaySourceType::Image;
        ov.name = L"TestPNG";
        ov.pathOrSymLink = pngPath;
        ov.normX = 0.50f;
        ov.normY = 0.50f;
        ov.normW = 0.25f;
        ov.normH = 0.25f;
        ov.opacity = 1.0f;
        ov.visible = true;
        mgr.SyncOverlays({ ov });

        effUnchanged = true;
        ID3D11Texture2D* compTex = mgr.CompositeIfNeeded(baseTex.Get(), false, effUnchanged);
        if (compTex && compTex != baseTex.Get() && !effUnchanged) {
            D3D11_TEXTURE2D_DESC stg = td;
            stg.Usage = D3D11_USAGE_STAGING;
            stg.BindFlags = 0;
            stg.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> stgTex;
            if (SUCCEEDED(d3d.GetDevice()->CreateTexture2D(&stg, nullptr, &stgTex)) && stgTex) {
                d3d.GetContext()->CopyResource(stgTex.Get(), compTex);
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(d3d.GetContext()->Map(stgTex.Get(), 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
                    const uint8_t* ptr = static_cast<const uint8_t*>(mapped.pData);
                    const uint32_t bgPx = *reinterpret_cast<const uint32_t*>(ptr + 20u * mapped.RowPitch + 20u * 4u);
                    const uint8_t* ovPx = ptr + 450u * mapped.RowPitch + 800u * 4u; // inside [640..960, 360..540]
                    const bool bgPreserved = (bgPx == 0xFF1E1E1Eu);
                    const bool ovBlendedBlue = (ovPx[0] > 180) && (ovPx[2] < 40);
                    blendOk = bgPreserved && ovBlendedBlue;
                    d3d.GetContext()->Unmap(stgTex.Get(), 0);
                }
            }
        }
    }

    mgr.Shutdown();
    d3d.Shutdown();
    std::filesystem::remove(pngPath, ec);

    const bool passed = wrotePng && probeOk && d3dOk && initOk && fastPathOk && blendOk;
    oss << "webcamsDetected=" << webcams.size()
        << " wrotePng=" << (wrotePng ? 1 : 0)
        << " probe128=" << (probeOk ? 1 : 0)
        << " fastPath=" << (fastPathOk ? 1 : 0)
        << " gpuBlend=" << (blendOk ? 1 : 0)
        << "\n" << (passed ? "PASS" : "FAIL") << "\n";
    outReport = oss.str();
    return passed;
}

} // namespace obslite
