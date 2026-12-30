#include <windows.h>
#include <d3d11.h>

#include "capture/gpu_scaler.h"
#include "capture/d3d11_context.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace obslite {

namespace {

std::string FormatHrError(const char* prefix, HRESULT hr) {
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "%s (HRESULT=0x%08lX)", prefix, static_cast<unsigned long>(hr));
    return std::string(buf);
}

DXGI_FORMAT ResolveSrvFormat(DXGI_FORMAT texFormat) {
    switch (texFormat) {
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        default:
            return texFormat;
    }
}

void ComputeScaledPreviewDims(uint32_t inW, uint32_t inH, uint32_t maxW, uint32_t& outW, uint32_t& outH) {
    if (inW <= maxW) {
        outW = (std::max)(2u, inW & ~1u);
        outH = (std::max)(2u, inH & ~1u);
        return;
    }
    const double ratio = static_cast<double>(maxW) / static_cast<double>(inW);
    outW = maxW & ~1u;
    outH = static_cast<uint32_t>(std::lround(static_cast<double>(inH) * ratio)) & ~1u;
    outW = (std::max)(2u, outW);
    outH = (std::max)(2u, outH);
}

} // namespace

GpuScaler::~GpuScaler() {
    Shutdown();
}

bool GpuScaler::Initialize(
    D3D11Context* ctx,
    uint32_t inW,
    uint32_t inH,
    uint32_t outW,
    uint32_t outH,
    std::string& outError) {
    Shutdown();
    outError.clear();

    if (!ctx || !ctx->GetDevice() || !ctx->GetContext()) {
        outError = "D3D11Context is not initialized.";
        return false;
    }

    // NV12 requires even width and height.
    const uint32_t alignedOutW = outW & ~1u;
    const uint32_t alignedOutH = outH & ~1u;
    if (inW == 0 || inH == 0 || alignedOutW < 2 || alignedOutH < 2) {
        outError = "Invalid GpuScaler dimensions.";
        return false;
    }

    m_ctx = ctx;
    m_outW = alignedOutW;
    m_outH = alignedOutH;

    HRESULT hr = m_ctx->GetDevice()->QueryInterface(IID_PPV_ARGS(&m_videoDevice));
    if (FAILED(hr) || !m_videoDevice) {
        outError = FormatHrError("Failed to query ID3D11VideoDevice", hr);
        Shutdown();
        return false;
    }

    hr = m_ctx->GetContext()->QueryInterface(IID_PPV_ARGS(&m_videoContext));
    if (FAILED(hr) || !m_videoContext) {
        outError = FormatHrError("Failed to query ID3D11VideoContext", hr);
        Shutdown();
        return false;
    }

    D3D11_TEXTURE2D_DESC nv12Desc{};
    nv12Desc.Width = m_outW;
    nv12Desc.Height = m_outH;
    nv12Desc.MipLevels = 1;
    nv12Desc.ArraySize = 1;
    nv12Desc.Format = DXGI_FORMAT_NV12;
    nv12Desc.SampleDesc = {1, 0};
    nv12Desc.Usage = D3D11_USAGE_DEFAULT;
    nv12Desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    nv12Desc.CPUAccessFlags = 0;
    nv12Desc.MiscFlags = 0;

    const uint64_t pixels = static_cast<uint64_t>(m_outW) * static_cast<uint64_t>(m_outH);
    size_t initPoolSize = kNv12PoolSize;
    if (pixels > 2560ULL * 1440ULL) {
        initPoolSize = 10;
    } else if (pixels > 1920ULL * 1080ULL) {
        initPoolSize = 16;
    }

    {
        std::lock_guard<std::mutex> poolLock(m_poolRefMutex);
        m_nv12Pool.resize(initPoolSize);
        m_vpOutputViews.resize(initPoolSize);
        m_poolInFlight.assign(initPoolSize, 0u);
        m_lastOutputTex.Reset();
        m_nextPoolSlot = 0;

        for (size_t i = 0; i < initPoolSize; ++i) {
            hr = m_ctx->GetDevice()->CreateTexture2D(&nv12Desc, nullptr, &m_nv12Pool[i]);
            if (FAILED(hr) || !m_nv12Pool[i]) {
                outError = FormatHrError("Failed to create NV12 ring pool texture", hr);
                break;
            }
        }
    }
    if (FAILED(hr)) {
        Shutdown();
        return false;
    }

    if (!RebuildVideoProcessor(inW, inH, outError)) {
        Shutdown();
        return false;
    }

    return true;
}

void GpuScaler::Shutdown() {
    for (auto& entry : m_inputViewCache) {
        entry.view.Reset();
        entry.texture.Reset();
    }
    m_nextCacheSlot = 0;

    {
        std::lock_guard<std::mutex> poolLock(m_poolRefMutex);
        m_vpOutputViews.clear();
        m_nv12Pool.clear();
        m_poolInFlight.clear();
        m_lastOutputTex.Reset();
        m_nextPoolSlot = 0;
    }

    m_videoProcessor.Reset();
    m_vpEnumerator.Reset();
    m_videoContext.Reset();
    m_videoDevice.Reset();

    {
        std::lock_guard<std::mutex> lock(m_previewMutex);
        for (auto& entry : m_previewInputViewCache) {
            entry.view.Reset();
            entry.texture.Reset();
        }
        m_nextPreviewCacheSlot = 0;
        m_previewOutView.Reset();
        m_previewVp.Reset();
        m_previewVpEnum.Reset();
        m_previewSrv.Reset();
        m_previewTexture.Reset();
        m_previewUsesGpuScale = false;
        m_hasValidPreview = false;
        m_previewSrcFormat = DXGI_FORMAT_UNKNOWN;
        m_previewSrcW = 0;
        m_previewSrcH = 0;
        m_previewWidth = 0;
        m_previewHeight = 0;
    }

    m_ctx = nullptr;
    m_inW = 0;
    m_inH = 0;
    m_outW = 0;
    m_outH = 0;
}

void GpuScaler::AcquireSlotRef(ID3D11Texture2D* nv12Texture) {
    if (!nv12Texture) {
        return;
    }
    std::lock_guard<std::mutex> poolLock(m_poolRefMutex);
    for (size_t i = 0; i < m_nv12Pool.size(); ++i) {
        if (m_nv12Pool[i].Get() == nv12Texture) {
            ++m_poolInFlight[i];
            return;
        }
    }
}

void GpuScaler::ReleaseSlotRef(ID3D11Texture2D* nv12Texture) {
    if (!nv12Texture) {
        return;
    }
    std::lock_guard<std::mutex> poolLock(m_poolRefMutex);
    for (size_t i = 0; i < m_nv12Pool.size(); ++i) {
        if (m_nv12Pool[i].Get() == nv12Texture) {
            if (m_poolInFlight[i] > 0) {
                --m_poolInFlight[i];
            }
            return;
        }
    }
}

size_t GpuScaler::GetPoolSize() const {
    std::lock_guard<std::mutex> poolLock(m_poolRefMutex);
    return m_nv12Pool.size();
}

bool GpuScaler::RebuildVideoProcessor(uint32_t inW, uint32_t inH, std::string& outError) {
    if (!m_videoDevice || !m_videoContext || m_nv12Pool.empty() || !m_nv12Pool[0] || inW == 0 || inH == 0) {
        outError = "Video device not ready for rebuilding video processor.";
        return false;
    }

    for (auto& entry : m_inputViewCache) {
        entry.view.Reset();
        entry.texture.Reset();
    }
    m_nextCacheSlot = 0;

    for (auto& ov : m_vpOutputViews) {
        ov.Reset();
    }
    m_videoProcessor.Reset();
    m_vpEnumerator.Reset();
    m_lastOutputTex.Reset();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC contentDesc{};
    contentDesc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    contentDesc.InputFrameRate = {60, 1};
    contentDesc.InputWidth = inW;
    contentDesc.InputHeight = inH;
    contentDesc.OutputFrameRate = {60, 1};
    contentDesc.OutputWidth = m_outW;
    contentDesc.OutputHeight = m_outH;
    contentDesc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    HRESULT hr = m_videoDevice->CreateVideoProcessorEnumerator(&contentDesc, &m_vpEnumerator);
    if (FAILED(hr) || !m_vpEnumerator) {
        outError = FormatHrError("CreateVideoProcessorEnumerator failed", hr);
        return false;
    }

    hr = m_videoDevice->CreateVideoProcessor(m_vpEnumerator.Get(), 0, &m_videoProcessor);
    if (FAILED(hr) || !m_videoProcessor) {
        outError = FormatHrError("CreateVideoProcessor failed", hr);
        return false;
    }

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
    ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovDesc.Texture2D.MipSlice = 0;

    {
        std::lock_guard<std::mutex> poolLock(m_poolRefMutex);
        m_vpOutputViews.resize(m_nv12Pool.size());
        if (m_poolInFlight.size() != m_nv12Pool.size()) {
            m_poolInFlight.assign(m_nv12Pool.size(), 0u);
        }
        for (size_t i = 0; i < m_nv12Pool.size(); ++i) {
            hr = m_videoDevice->CreateVideoProcessorOutputView(
                m_nv12Pool[i].Get(),
                m_vpEnumerator.Get(),
                &ovDesc,
                &m_vpOutputViews[i]);
            if (FAILED(hr) || !m_vpOutputViews[i]) {
                outError = FormatHrError("CreateVideoProcessorOutputView failed", hr);
                return false;
            }
        }
    }

    D3D11_VIDEO_COLOR bgColor{};
    bgColor.RGBA = {0.0f, 0.0f, 0.0f, 1.0f};
    m_videoContext->VideoProcessorSetOutputBackgroundColor(m_videoProcessor.Get(), FALSE, &bgColor);

    m_videoContext->VideoProcessorSetStreamFrameFormat(
        m_videoProcessor.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    m_videoContext->VideoProcessorSetStreamAutoProcessingMode(
        m_videoProcessor.Get(), 0, FALSE);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE inCs{};
    inCs.Usage = 0;
    inCs.RGB_Range = 0; // Full range (0..255)
    inCs.YCbCr_Matrix = 1; // BT.709
    inCs.YCbCr_xvYCC = 0;
    inCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
    m_videoContext->VideoProcessorSetStreamColorSpace(m_videoProcessor.Get(), 0, &inCs);

    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
    outCs.Usage = 0;
    outCs.RGB_Range = 0;
    outCs.YCbCr_Matrix = 1; // BT.709
    outCs.YCbCr_xvYCC = 0;
    outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    m_videoContext->VideoProcessorSetOutputColorSpace(m_videoProcessor.Get(), &outCs);

    // Letterbox preserving source aspect ratio inside outW x outH.
    const double scaleX = static_cast<double>(m_outW) / static_cast<double>(inW);
    const double scaleY = static_cast<double>(m_outH) / static_cast<double>(inH);
    const double scale = (std::min)(scaleX, scaleY);

    uint32_t dstW = static_cast<uint32_t>(std::lround(static_cast<double>(inW) * scale));
    uint32_t dstH = static_cast<uint32_t>(std::lround(static_cast<double>(inH) * scale));
    dstW = (std::max)(1u, (std::min)(dstW, m_outW));
    dstH = (std::max)(1u, (std::min)(dstH, m_outH));

    const LONG dstX = static_cast<LONG>((m_outW - dstW) / 2);
    const LONG dstY = static_cast<LONG>((m_outH - dstH) / 2);

    RECT srcRect{0, 0, static_cast<LONG>(inW), static_cast<LONG>(inH)};
    RECT dstRect{dstX, dstY, dstX + static_cast<LONG>(dstW), dstY + static_cast<LONG>(dstH)};
    RECT targetRect{0, 0, static_cast<LONG>(m_outW), static_cast<LONG>(m_outH)};

    m_videoContext->VideoProcessorSetStreamSourceRect(m_videoProcessor.Get(), 0, TRUE, &srcRect);
    m_videoContext->VideoProcessorSetStreamDestRect(m_videoProcessor.Get(), 0, TRUE, &dstRect);
    m_videoContext->VideoProcessorSetOutputTargetRect(m_videoProcessor.Get(), TRUE, &targetRect);

    // Enable subtle hardware edge enhancement when upscaling (e.g. 1080p -> 4K UHD) for crisper text/edges
    if (m_outW > inW || m_outH > inH) {
        D3D11_VIDEO_PROCESSOR_CAPS vpCaps{};
        if (SUCCEEDED(m_vpEnumerator->GetVideoProcessorCaps(&vpCaps)) &&
            (vpCaps.FilterCaps & D3D11_VIDEO_PROCESSOR_FILTER_CAPS_EDGE_ENHANCEMENT) != 0) {
            D3D11_VIDEO_PROCESSOR_FILTER_RANGE range{};
            if (SUCCEEDED(m_vpEnumerator->GetVideoProcessorFilterRange(
                    D3D11_VIDEO_PROCESSOR_FILTER_EDGE_ENHANCEMENT, &range)) &&
                range.Maximum > range.Default) {
                const int level = range.Default + (std::max)(1, (range.Maximum - range.Default) / 4);
                m_videoContext->VideoProcessorSetStreamFilter(
                    m_videoProcessor.Get(), 0, D3D11_VIDEO_PROCESSOR_FILTER_EDGE_ENHANCEMENT, TRUE, level);
            }
        }
    }

    m_inW = inW;
    m_inH = inH;
    return true;
}

void GpuScaler::SetPreviewMaxWidth(uint32_t maxWidth) {
    m_previewMaxWidth.store(std::clamp(maxWidth, 320u, 7680u), std::memory_order_relaxed);
}

bool GpuScaler::RebuildPreviewPipeline(uint32_t inW, uint32_t inH, DXGI_FORMAT format) {
    for (auto& entry : m_previewInputViewCache) {
        entry.view.Reset();
        entry.texture.Reset();
    }
    m_nextPreviewCacheSlot = 0;
    m_previewOutView.Reset();
    m_previewVp.Reset();
    m_previewVpEnum.Reset();
    m_previewSrv.Reset();
    m_previewTexture.Reset();
    m_previewUsesGpuScale = false;
    m_hasValidPreview = false;

    const uint32_t targetMaxW = (std::max)(320u, m_previewMaxWidth.load(std::memory_order_relaxed));
    uint32_t prevW = 0;
    uint32_t prevH = 0;
    ComputeScaledPreviewDims(inW, inH, targetMaxW, prevW, prevH);
    m_builtPreviewMaxW = targetMaxW;

    // Try GPU-downscaled preview texture first (dramatically reduces DDR4 copy bandwidth).
    if (m_videoDevice && m_videoContext && (prevW != inW || prevH != inH)) {
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC pDesc{};
        pDesc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        pDesc.InputFrameRate = {30, 1};
        pDesc.InputWidth = inW;
        pDesc.InputHeight = inH;
        pDesc.OutputFrameRate = {30, 1};
        pDesc.OutputWidth = prevW;
        pDesc.OutputHeight = prevH;
        pDesc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

        Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vpEnum;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp;
        if (SUCCEEDED(m_videoDevice->CreateVideoProcessorEnumerator(&pDesc, &vpEnum)) && vpEnum &&
            SUCCEEDED(m_videoDevice->CreateVideoProcessor(vpEnum.Get(), 0, &vp)) && vp) {
            D3D11_TEXTURE2D_DESC previewDesc{};
            previewDesc.Width = prevW;
            previewDesc.Height = prevH;
            previewDesc.MipLevels = 1;
            previewDesc.ArraySize = 1;
            previewDesc.Format = ResolveSrvFormat(format);
            previewDesc.SampleDesc = {1, 0};
            previewDesc.Usage = D3D11_USAGE_DEFAULT;
            previewDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

            Microsoft::WRL::ComPtr<ID3D11Texture2D> newTex;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> newSrv;
            Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> newOutView;

            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = previewDesc.Format;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MipLevels = 1;

            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
            ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;

            if (SUCCEEDED(m_ctx->GetDevice()->CreateTexture2D(&previewDesc, nullptr, &newTex)) && newTex &&
                SUCCEEDED(m_ctx->GetDevice()->CreateShaderResourceView(newTex.Get(), &srvDesc, &newSrv)) && newSrv &&
                SUCCEEDED(m_videoDevice->CreateVideoProcessorOutputView(newTex.Get(), vpEnum.Get(), &ovDesc, &newOutView)) && newOutView) {
                m_videoContext->VideoProcessorSetStreamFrameFormat(vp.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
                m_videoContext->VideoProcessorSetStreamAutoProcessingMode(vp.Get(), 0, FALSE);

                // Full-range RGB -> Full-range RGB preserves crisp 1:1 desktop/game colors.
                D3D11_VIDEO_PROCESSOR_COLOR_SPACE rgbFull{};
                rgbFull.Usage = 0;
                rgbFull.RGB_Range = 0;
                rgbFull.YCbCr_Matrix = 1;
                rgbFull.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
                m_videoContext->VideoProcessorSetStreamColorSpace(vp.Get(), 0, &rgbFull);
                m_videoContext->VideoProcessorSetOutputColorSpace(vp.Get(), &rgbFull);

                RECT srcRc{0, 0, static_cast<LONG>(inW), static_cast<LONG>(inH)};
                RECT dstRc{0, 0, static_cast<LONG>(prevW), static_cast<LONG>(prevH)};
                m_videoContext->VideoProcessorSetStreamSourceRect(vp.Get(), 0, TRUE, &srcRc);
                m_videoContext->VideoProcessorSetStreamDestRect(vp.Get(), 0, TRUE, &dstRc);
                m_videoContext->VideoProcessorSetOutputTargetRect(vp.Get(), TRUE, &dstRc);

                m_previewTexture = std::move(newTex);
                m_previewSrv = std::move(newSrv);
                m_previewVpEnum = std::move(vpEnum);
                m_previewVp = std::move(vp);
                m_previewOutView = std::move(newOutView);
                m_previewUsesGpuScale = true;
                m_previewSrcFormat = format;
                m_previewSrcW = inW;
                m_previewSrcH = inH;
                m_previewWidth = prevW;
                m_previewHeight = prevH;
                return true;
            }
        }
    }

    // Fallback: native-size CopyResource texture.
    D3D11_TEXTURE2D_DESC previewDesc{};
    previewDesc.Width = inW;
    previewDesc.Height = inH;
    previewDesc.MipLevels = 1;
    previewDesc.ArraySize = 1;
    previewDesc.Format = format;
    previewDesc.SampleDesc = {1, 0};
    previewDesc.Usage = D3D11_USAGE_DEFAULT;
    previewDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> newTex;
    if (FAILED(m_ctx->GetDevice()->CreateTexture2D(&previewDesc, nullptr, &newTex)) || !newTex) {
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = ResolveSrvFormat(format);
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> newSrv;
    if (FAILED(m_ctx->GetDevice()->CreateShaderResourceView(newTex.Get(), &srvDesc, &newSrv)) || !newSrv) {
        return false;
    }

    m_previewTexture = std::move(newTex);
    m_previewSrv = std::move(newSrv);
    m_previewUsesGpuScale = false;
    m_previewSrcFormat = format;
    m_previewSrcW = inW;
    m_previewSrcH = inH;
    m_previewWidth = inW;
    m_previewHeight = inH;
    return true;
}

ID3D11VideoProcessorInputView* GpuScaler::GetOrCreateInputView(ID3D11Texture2D* inputTex) {
    if (!inputTex || !m_videoDevice || !m_vpEnumerator) {
        return nullptr;
    }

    for (const auto& entry : m_inputViewCache) {
        if (entry.texture.Get() == inputTex && entry.view) {
            return entry.view.Get();
        }
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
    ivDesc.FourCC = 0;
    ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivDesc.Texture2D.MipSlice = 0;
    ivDesc.Texture2D.ArraySlice = 0;

    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> newView;
    const HRESULT hr = m_videoDevice->CreateVideoProcessorInputView(
        inputTex,
        m_vpEnumerator.Get(),
        &ivDesc,
        &newView);
    if (FAILED(hr) || !newView) {
        return nullptr;
    }

    CachedInputView& slot = m_inputViewCache[m_nextCacheSlot];
    slot.texture = inputTex;
    slot.view = newView;
    m_nextCacheSlot = (m_nextCacheSlot + 1) % m_inputViewCache.size();

    return newView.Get();
}

ID3D11VideoProcessorInputView* GpuScaler::GetOrCreatePreviewInputView(ID3D11Texture2D* inputTex) {
    if (!inputTex || !m_videoDevice || !m_previewVpEnum) {
        return nullptr;
    }

    for (const auto& entry : m_previewInputViewCache) {
        if (entry.texture.Get() == inputTex && entry.view) {
            return entry.view.Get();
        }
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
    ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;

    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> newView;
    const HRESULT hr = m_videoDevice->CreateVideoProcessorInputView(
        inputTex,
        m_previewVpEnum.Get(),
        &ivDesc,
        &newView);
    if (FAILED(hr) || !newView) {
        return nullptr;
    }

    CachedInputView& slot = m_previewInputViewCache[m_nextPreviewCacheSlot];
    slot.texture = inputTex;
    slot.view = newView;
    m_nextPreviewCacheSlot = (m_nextPreviewCacheSlot + 1) % m_previewInputViewCache.size();
    return newView.Get();
}

bool GpuScaler::ProcessFrame(ID3D11Texture2D* bgraInput, ID3D11Texture2D** outNv12Texture, bool skipIfUnchanged) {
    if (outNv12Texture) {
        *outNv12Texture = nullptr;
    }
    if (!bgraInput || !outNv12Texture || !m_ctx || !m_ctx->GetContext() ||
        !m_videoDevice || !m_videoContext || m_nv12Pool.empty() || !m_nv12Pool[0]) {
        return false;
    }

    D3D11_TEXTURE2D_DESC inDesc{};
    bgraInput->GetDesc(&inDesc);
    if (inDesc.Width == 0 || inDesc.Height == 0) {
        return false;
    }

    if (inDesc.Width != m_inW || inDesc.Height != m_inH) {
        std::string rebuildErr;
        if (!RebuildVideoProcessor(inDesc.Width, inDesc.Height, rebuildErr)) {
            return false;
        }
    }

    if (skipIfUnchanged && m_lastOutputTex) {
        *outNv12Texture = m_lastOutputTex.Get();
        return true;
    }

    ID3D11VideoProcessorInputView* inputView = GetOrCreateInputView(bgraInput);
    if (!inputView || !m_videoProcessor || !m_vpEnumerator) {
        return false;
    }

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inputView;

    size_t slot = m_nv12Pool.size();
    {
        std::lock_guard<std::mutex> poolLock(m_poolRefMutex);
        const size_t poolCount = m_nv12Pool.size();
        for (size_t offset = 0; offset < poolCount; ++offset) {
            const size_t cand = (m_nextPoolSlot + offset) % poolCount;
            if (m_nv12Pool[cand] && m_vpOutputViews[cand] && m_poolInFlight[cand] == 0) {
                slot = cand;
                break;
            }
        }
    }

    // All pool slots are currently queued/submitting in the encode pipeline: drop cleanly
    // with zero Sleep() stalls and zero per-frame CreateTexture2D allocations.
    if (slot >= m_nv12Pool.size() || !m_vpOutputViews[slot]) {
        return false;
    }

    {
        auto passLock = m_ctx->LockContext();
        const HRESULT hr = m_videoContext->VideoProcessorBlt(
            m_videoProcessor.Get(),
            m_vpOutputViews[slot].Get(),
            0,
            1,
            &stream);
        if (FAILED(hr)) {
            return false;
        }
        m_ctx->GetContext()->Flush();
    }

    m_lastOutputTex = m_nv12Pool[slot];
    m_nextPoolSlot = (slot + 1) % m_nv12Pool.size();
    *outNv12Texture = m_lastOutputTex.Get();
    return true;
}

bool GpuScaler::UpdatePreview(ID3D11Texture2D* bgraInput, bool skipIfUnchanged) {
    if (!bgraInput || !m_ctx || !m_ctx->GetDevice() || !m_ctx->GetContext()) {
        return false;
    }

    D3D11_TEXTURE2D_DESC inDesc{};
    bgraInput->GetDesc(&inDesc);
    if (inDesc.Width == 0 || inDesc.Height == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_previewMutex);

    const uint32_t targetMaxW = (std::max)(320u, m_previewMaxWidth.load(std::memory_order_relaxed));
    if (!m_previewTexture || !m_previewSrv ||
        m_previewSrcW != inDesc.Width ||
        m_previewSrcH != inDesc.Height ||
        m_previewSrcFormat != inDesc.Format ||
        m_builtPreviewMaxW != targetMaxW) {
        if (!RebuildPreviewPipeline(inDesc.Width, inDesc.Height, inDesc.Format)) {
            return false;
        }
    }

    if (skipIfUnchanged && m_hasValidPreview) {
        return true;
    }

    if (m_previewUsesGpuScale && m_previewVp && m_previewOutView && m_videoContext) {
        if (ID3D11VideoProcessorInputView* iv = GetOrCreatePreviewInputView(bgraInput)) {
            D3D11_VIDEO_PROCESSOR_STREAM stream{};
            stream.Enable = TRUE;
            stream.pInputSurface = iv;
            auto passLock = m_ctx->LockContext();
            if (SUCCEEDED(m_videoContext->VideoProcessorBlt(m_previewVp.Get(), m_previewOutView.Get(), 0, 1, &stream))) {
                m_hasValidPreview = true;
                return true;
            }
        }
        // If VideoProcessorBlt on BGRA preview fails unexpectedly, fall back cleanly to full-res CopyResource.
        m_previewUsesGpuScale = false;
        if (!RebuildPreviewPipeline(inDesc.Width, inDesc.Height, inDesc.Format)) {
            return false;
        }
    }

    auto passLock = m_ctx->LockContext();
    m_ctx->GetContext()->CopyResource(m_previewTexture.Get(), bgraInput);
    m_hasValidPreview = true;
    return true;
}

ID3D11ShaderResourceView* GpuScaler::GetPreviewSrv() const {
    std::lock_guard<std::mutex> lock(m_previewMutex);
    return m_previewSrv.Get();
}

Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GpuScaler::GetPreviewSrvRef() const {
    std::lock_guard<std::mutex> lock(m_previewMutex);
    return m_previewSrv;
}

uint32_t GpuScaler::GetPreviewWidth() const {
    std::lock_guard<std::mutex> lock(m_previewMutex);
    return m_previewWidth;
}

uint32_t GpuScaler::GetPreviewHeight() const {
    std::lock_guard<std::mutex> lock(m_previewMutex);
    return m_previewHeight;
}

} // namespace obslite
