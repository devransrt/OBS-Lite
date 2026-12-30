#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>

#include "capture/dxgi_capture.h"
#include "capture/d3d11_context.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "d3dcompiler.lib")

namespace obslite {

namespace {

constexpr const char kCursorShaderHlsl[] = R"(
cbuffer CursorRectCB : register(b0) {
    float4 rectNdc;
};

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid & 1u) ? 1.0f : 0.0f, (vid & 2u) ? 1.0f : 0.0f);
    o.pos = float4(rectNdc.x + uv.x * rectNdc.z, rectNdc.y + uv.y * rectNdc.w, 0.0f, 1.0f);
    o.uv = uv;
    return o;
}

Texture2D cursorTex : register(t0);
SamplerState cursorSampler : register(s0);

float4 PSMain(VSOut input) : SV_TARGET {
    return cursorTex.Sample(cursorSampler, input.uv);
}
)";

struct CursorRectCBData {
    float rectNdc[4];
};
static_assert(sizeof(CursorRectCBData) == 16, "CursorRectCB must be 16 bytes.");

struct ScopedD3dLock {
    Microsoft::WRL::ComPtr<ID3D11Multithread> mt;
    explicit ScopedD3dLock(ID3D11Device* dev) {
        if (dev && SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&mt))) && mt) {
            mt->Enter();
        }
    }
    ~ScopedD3dLock() {
        if (mt) {
            mt->Leave();
        }
    }
};

std::string FormatHrError(const char* prefix, HRESULT hr) {
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "%s (HRESULT=0x%08lX)", prefix, static_cast<unsigned long>(hr));
    return std::string(buf);
}

bool CompileShaderStage(
    const char* entryPoint,
    const char* target,
    Microsoft::WRL::ComPtr<ID3DBlob>& outBlob,
    std::string& outError) {
    Microsoft::WRL::ComPtr<ID3DBlob> errBlob;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    const HRESULT hr = D3DCompile(
        kCursorShaderHlsl,
        std::strlen(kCursorShaderHlsl),
        "CursorComposite.hlsl",
        nullptr,
        nullptr,
        entryPoint,
        target,
        flags,
        0,
        &outBlob,
        &errBlob);
    if (FAILED(hr) || !outBlob) {
        std::string msg = FormatHrError(entryPoint, hr);
        if (errBlob && errBlob->GetBufferPointer() && errBlob->GetBufferSize() > 0) {
            msg += ": ";
            msg.append(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize());
        }
        outError = std::move(msg);
        return false;
    }
    return true;
}

struct IconBitmapGuard {
    HBITMAP hbmMask = nullptr;
    HBITMAP hbmColor = nullptr;
    ~IconBitmapGuard() {
        if (hbmMask) {
            DeleteObject(hbmMask);
        }
        if (hbmColor) {
            DeleteObject(hbmColor);
        }
    }
};

struct DibSurfaceGuard {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    void* bits = nullptr;
    HGDIOBJ oldObj = nullptr;

    bool Create(int width, int height) {
        dc = CreateCompatibleDC(nullptr);
        if (!dc) {
            return false;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height; // Top-down DIB matching D3D11 row order.
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp || !bits) {
            Cleanup();
            return false;
        }
        oldObj = SelectObject(dc, bmp);
        if (!oldObj) {
            Cleanup();
            return false;
        }
        return true;
    }

    void Cleanup() {
        if (dc && oldObj) {
            SelectObject(dc, oldObj);
            oldObj = nullptr;
        }
        if (bmp) {
            DeleteObject(bmp);
            bmp = nullptr;
        }
        if (dc) {
            DeleteDC(dc);
            dc = nullptr;
        }
        bits = nullptr;
    }

    ~DibSurfaceGuard() {
        Cleanup();
    }
};

struct EnumeratedOutput {
    MonitorInfo info;
    Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
    DXGI_OUTPUT_DESC desc{};
};

std::vector<EnumeratedOutput> EnumerateAttachedOutputs() {
    std::vector<EnumeratedOutput> results;

    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return results;
    }

    int nextIndex = 0;
    for (UINT adapterIdx = 0;; ++adapterIdx) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        HRESULT hr = factory->EnumAdapters1(adapterIdx, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (FAILED(hr) || !adapter) {
            continue;
        }

        DXGI_ADAPTER_DESC1 adapterDesc{};
        if (SUCCEEDED(adapter->GetDesc1(&adapterDesc))) {
            if (adapterDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
                continue;
            }
        }

        for (UINT outputIdx = 0;; ++outputIdx) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            hr = adapter->EnumOutputs(outputIdx, &output);
            if (hr == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (FAILED(hr) || !output) {
                continue;
            }

            DXGI_OUTPUT_DESC outDesc{};
            if (FAILED(output->GetDesc(&outDesc)) || !outDesc.AttachedToDesktop) {
                continue;
            }

            Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
            if (FAILED(output.As(&output1)) || !output1) {
                continue;
            }

            EnumeratedOutput entry;
            entry.output1 = output1;
            entry.desc = outDesc;
            entry.info.index = nextIndex++;
            entry.info.width = static_cast<int>(outDesc.DesktopCoordinates.right - outDesc.DesktopCoordinates.left);
            entry.info.height = static_cast<int>(outDesc.DesktopCoordinates.bottom - outDesc.DesktopCoordinates.top);

            MONITORINFOEXW monInfo{};
            monInfo.cbSize = sizeof(monInfo);
            if (GetMonitorInfoW(outDesc.Monitor, &monInfo)) {
                entry.info.isPrimary = (monInfo.dwFlags & MONITORINFOF_PRIMARY) != 0;
            } else {
                entry.info.isPrimary = (outDesc.DesktopCoordinates.left == 0 && outDesc.DesktopCoordinates.top == 0);
            }

            DEVMODEW devMode{};
            devMode.dmSize = sizeof(devMode);
            if (EnumDisplaySettingsW(outDesc.DeviceName, ENUM_CURRENT_SETTINGS, &devMode) &&
                devMode.dmDisplayFrequency > 1) {
                entry.info.refreshHz = static_cast<int>(devMode.dmDisplayFrequency);
            } else {
                entry.info.refreshHz = 60;
            }

            DISPLAY_DEVICEW dispDev{};
            dispDev.cb = sizeof(dispDev);
            if (EnumDisplayDevicesW(outDesc.DeviceName, 0, &dispDev, 0) && dispDev.DeviceString[0] != L'\0') {
                entry.info.name = dispDev.DeviceString;
            } else {
                entry.info.name = outDesc.DeviceName;
            }

            results.push_back(std::move(entry));
        }
    }

    return results;
}

void ClearTextureToBlack(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* tex) {
    if (!device || !context || !tex) {
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    if (SUCCEEDED(device->CreateRenderTargetView(tex, nullptr, &rtv)) && rtv) {
        const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        context->ClearRenderTargetView(rtv.Get(), black);
    }
}

int64_t QueryQpcNow() {
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    return qpc.QuadPart;
}

} // namespace

std::vector<MonitorInfo> DxgiCapture::EnumMonitors() {
    auto outputs = EnumerateAttachedOutputs();
    std::vector<MonitorInfo> monitors;
    monitors.reserve(outputs.size());
    for (auto& item : outputs) {
        monitors.push_back(std::move(item.info));
    }
    return monitors;
}

bool DxgiCapture::CreateCursorPipelineResources(
    ID3D11Device* device,
    CursorPipeline& outPipeline,
    std::string& outError) {
    outPipeline.Reset();
    outError.clear();

    if (!device) {
        outError = "D3D11 device is null.";
        return false;
    }

    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob;
    if (!CompileShaderStage("VSMain", "vs_4_0", vsBlob, outError)) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3DBlob> psBlob;
    if (!CompileShaderStage("PSMain", "ps_4_0", psBlob, outError)) {
        return false;
    }

    HRESULT hr = device->CreateVertexShader(
        vsBlob->GetBufferPointer(),
        vsBlob->GetBufferSize(),
        nullptr,
        &outPipeline.vs);
    if (FAILED(hr) || !outPipeline.vs) {
        outError = FormatHrError("CreateVertexShader failed", hr);
        outPipeline.Reset();
        return false;
    }

    hr = device->CreatePixelShader(
        psBlob->GetBufferPointer(),
        psBlob->GetBufferSize(),
        nullptr,
        &outPipeline.ps);
    if (FAILED(hr) || !outPipeline.ps) {
        outError = FormatHrError("CreatePixelShader failed", hr);
        outPipeline.Reset();
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(CursorRectCBData);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = device->CreateBuffer(&cbDesc, nullptr, &outPipeline.cb);
    if (FAILED(hr) || !outPipeline.cb) {
        outError = FormatHrError("CreateBuffer (CursorRectCB) failed", hr);
        outPipeline.Reset();
        return false;
    }

    D3D11_BLEND_DESC blendDesc{};
    blendDesc.AlphaToCoverageEnable = FALSE;
    blendDesc.IndependentBlendEnable = FALSE;
    blendDesc.RenderTarget[0].BlendEnable = TRUE;
    blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = device->CreateBlendState(&blendDesc, &outPipeline.blendState);
    if (FAILED(hr) || !outPipeline.blendState) {
        outError = FormatHrError("CreateBlendState failed", hr);
        outPipeline.Reset();
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.MaxAnisotropy = 1;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampDesc.MinLOD = 0.0f;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&sampDesc, &outPipeline.samplerState);
    if (FAILED(hr) || !outPipeline.samplerState) {
        outError = FormatHrError("CreateSamplerState failed", hr);
        outPipeline.Reset();
        return false;
    }

    D3D11_RASTERIZER_DESC rastDesc{};
    rastDesc.FillMode = D3D11_FILL_SOLID;
    rastDesc.CullMode = D3D11_CULL_NONE;
    rastDesc.FrontCounterClockwise = FALSE;
    rastDesc.DepthClipEnable = FALSE;
    rastDesc.ScissorEnable = FALSE;
    rastDesc.MultisampleEnable = FALSE;
    rastDesc.AntialiasedLineEnable = FALSE;
    hr = device->CreateRasterizerState(&rastDesc, &outPipeline.rastState);
    if (FAILED(hr) || !outPipeline.rastState) {
        outError = FormatHrError("CreateRasterizerState failed", hr);
        outPipeline.Reset();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC depthDesc{};
    depthDesc.DepthEnable = FALSE;
    depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    depthDesc.StencilEnable = FALSE;
    hr = device->CreateDepthStencilState(&depthDesc, &outPipeline.depthState);
    if (FAILED(hr) || !outPipeline.depthState) {
        outError = FormatHrError("CreateDepthStencilState failed", hr);
        outPipeline.Reset();
        return false;
    }

    outPipeline.ready = true;
    return true;
}

void DxgiCapture::RecordCursorCompositeCommands(
    ID3D11DeviceContext* cmdCtx,
    ID3D11Texture2D* dstTex,
    ID3D11Texture2D* srcTex,
    ID3D11RenderTargetView* dstRtv,
    const CursorPipeline& pipe,
    ID3D11ShaderResourceView* cursorSrv,
    const float (&rectNdc)[4],
    uint32_t targetW,
    uint32_t targetH) {
    if (!cmdCtx || !dstTex || !srcTex) {
        return;
    }

    cmdCtx->CopyResource(dstTex, srcTex);

    if (!dstRtv || !pipe.ready || !cursorSrv || targetW == 0 || targetH == 0) {
        return;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(cmdCtx->Map(pipe.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData) {
        return;
    }
    std::memcpy(mapped.pData, rectNdc, sizeof(rectNdc));
    cmdCtx->Unmap(pipe.cb.Get(), 0);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(targetW);
    vp.Height = static_cast<float>(targetH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ID3D11Buffer* cb = pipe.cb.Get();
    ID3D11SamplerState* sampler = pipe.samplerState.Get();

    cmdCtx->OMSetRenderTargets(1, &dstRtv, nullptr);
    cmdCtx->RSSetViewports(1, &vp);
    cmdCtx->RSSetState(pipe.rastState.Get());
    cmdCtx->OMSetBlendState(pipe.blendState.Get(), blendFactor, 0xFFFFFFFFu);
    cmdCtx->OMSetDepthStencilState(pipe.depthState.Get(), 0);
    cmdCtx->IASetInputLayout(nullptr);
    cmdCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    cmdCtx->VSSetShader(pipe.vs.Get(), nullptr, 0);
    cmdCtx->VSSetConstantBuffers(0, 1, &cb);
    cmdCtx->PSSetShader(pipe.ps.Get(), nullptr, 0);
    cmdCtx->PSSetShaderResources(0, 1, &cursorSrv);
    cmdCtx->PSSetSamplers(0, 1, &sampler);
    cmdCtx->Draw(4, 0);

    // Immediately unbind RTV and SRV so downstream GpuScaler::VideoProcessorBlt hits zero binding hazards.
    cmdCtx->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11ShaderResourceView* nullSrv = nullptr;
    cmdCtx->PSSetShaderResources(0, 1, &nullSrv);
}

bool DxgiCapture::VerifyCursorShaderCompile(ID3D11Device* dev, std::string& outError) {
    CursorPipeline testPipeline;
    return CreateCursorPipelineResources(dev, testPipeline, outError);
}

DxgiCapture::DxgiCapture(D3D11Context* ctx)
    : m_ctx(ctx) {
}

DxgiCapture::~DxgiCapture() {
    Shutdown();
}

bool DxgiCapture::Initialize(const AppConfig& cfg, std::string& outError) {
    Shutdown();
    outError.clear();

    if (!m_ctx || !m_ctx->GetDevice() || !m_ctx->GetContext()) {
        outError = "D3D11Context is not initialized.";
        return false;
    }

    m_monitorIndex = cfg.monitorIndex;
    m_captureCursor.store(cfg.captureCursor, std::memory_order_relaxed);

    auto outputs = EnumerateAttachedOutputs();
    if (outputs.empty()) {
        outError = "No active desktop monitors found via DXGI.";
        return false;
    }

    if (m_monitorIndex < 0 || static_cast<size_t>(m_monitorIndex) >= outputs.size()) {
        outError = "Selected monitor index is out of range.";
        return false;
    }

    const auto& selected = outputs[static_cast<size_t>(m_monitorIndex)];
    m_output1 = selected.output1;
    m_desktopRect = selected.desc.DesktopCoordinates;

    if (!ReinitDuplication(&outError)) {
        Shutdown();
        return false;
    }

    // Non-fatal if shader compilation unexpectedly fails: capture continues safely without cursor overlay.
    std::string cursorErr;
    if (!CreateCursorPipeline(cursorErr)) {
        m_cursorPipeline.Reset();
    }

    m_initialized = true;
    return true;
}

void DxgiCapture::Shutdown() {
    m_initialized = false;
    m_hasFrameData = false;
    m_hasOutputBaseline = false;
    m_desktopSeq = 0;
    m_lastCompositedSeq = 0;
    m_lastCursorVisible = false;
    m_lastCursorPos = {};
    m_lastCursorHandle = nullptr;
    m_lastCursorShapeSeq = 0;

    m_dxgiPointerSeen = false;
    m_dxgiPointerVisible = false;
    m_dxgiPointerPos = {};
    m_dxgiPointerShapeBuf.clear();
    m_dxgiPointerShapeSeq = 0;
    m_dxgiPointerW = 0;
    m_dxgiPointerH = 0;
    m_dxgiCursorSrv.Reset();
    m_dxgiCursorTex.Reset();

    m_duplication.Reset();
    m_output1.Reset();
    m_gpuCopyRtv.Reset();
    m_gpuCopyTexture.Reset();
    m_cleanDesktopTexture.Reset();

    m_cursorSrv.Reset();
    m_cursorTex.Reset();
    m_cachedCursorHandle = nullptr;
    m_cursorW = 0;
    m_cursorH = 0;
    m_cursorHotX = 0;
    m_cursorHotY = 0;

    m_deferredContext.Reset();
    m_cursorPipeline.Reset();

    m_desktopRect = {};
    m_width = 0;
    m_height = 0;
}

bool DxgiCapture::CreateCursorPipeline(std::string& outError) {
    m_deferredContext.Reset();
    if (!m_ctx || !m_ctx->GetDevice()) {
        outError = "D3D11Context is not initialized.";
        return false;
    }

    if (!CreateCursorPipelineResources(m_ctx->GetDevice(), m_cursorPipeline, outError)) {
        return false;
    }

    // Deferred context isolates cursor render state into an atomic command list
    // so concurrent UI thread ImGui rendering on the shared immediate context is never disturbed.
    (void)m_ctx->GetDevice()->CreateDeferredContext(0, &m_deferredContext);
    return true;
}

bool DxgiCapture::CreateInternalTextures(uint32_t width, uint32_t height, std::string& outError) {
    if (width == 0 || height == 0) {
        outError = "Invalid monitor dimensions (0x0).";
        return false;
    }

    ID3D11Device* device = m_ctx->GetDevice();
    ID3D11DeviceContext* context = m_ctx->GetContext();

    D3D11_TEXTURE2D_DESC cleanDesc{};
    cleanDesc.Width = width;
    cleanDesc.Height = height;
    cleanDesc.MipLevels = 1;
    cleanDesc.ArraySize = 1;
    cleanDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    cleanDesc.SampleDesc = {1, 0};
    cleanDesc.Usage = D3D11_USAGE_DEFAULT;
    cleanDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    cleanDesc.CPUAccessFlags = 0;
    cleanDesc.MiscFlags = 0;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> cleanTex;
    HRESULT hr = device->CreateTexture2D(&cleanDesc, nullptr, &cleanTex);
    if (FAILED(hr) || !cleanTex) {
        outError = FormatHrError("Failed to create DXGI clean desktop texture", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Texture2D> gpuCopyTex;
    hr = device->CreateTexture2D(&cleanDesc, nullptr, &gpuCopyTex);
    if (FAILED(hr) || !gpuCopyTex) {
        outError = FormatHrError("Failed to create DXGI GPU copy texture", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> gpuCopyRtv;
    hr = device->CreateRenderTargetView(gpuCopyTex.Get(), nullptr, &gpuCopyRtv);
    if (FAILED(hr) || !gpuCopyRtv) {
        outError = FormatHrError("Failed to create DXGI GPU copy render target view", hr);
        return false;
    }

    {
        ScopedD3dLock gpuLock(device);
        ClearTextureToBlack(device, context, cleanTex.Get());
        const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        context->ClearRenderTargetView(gpuCopyRtv.Get(), black);
    }

    m_cleanDesktopTexture = std::move(cleanTex);
    m_gpuCopyTexture = std::move(gpuCopyTex);
    m_gpuCopyRtv = std::move(gpuCopyRtv);
    m_width = width;
    m_height = height;
    m_hasFrameData = false;
    m_hasOutputBaseline = false;
    m_desktopSeq = 0;
    m_lastCompositedSeq = 0;
    m_lastCursorVisible = false;
    m_lastCursorPos = {};
    m_lastCursorHandle = nullptr;
    m_lastCursorShapeSeq = 0;
    return true;
}

bool DxgiCapture::ReinitDuplication(std::string* outError) {
    m_duplication.Reset();
    m_dxgiPointerSeen = false;
    m_dxgiPointerVisible = false;
    m_dxgiPointerPos = {};

    if (!m_output1) {
        auto outputs = EnumerateAttachedOutputs();
        if (m_monitorIndex >= 0 && static_cast<size_t>(m_monitorIndex) < outputs.size()) {
            m_output1 = outputs[static_cast<size_t>(m_monitorIndex)].output1;
            m_desktopRect = outputs[static_cast<size_t>(m_monitorIndex)].desc.DesktopCoordinates;
        }
    }

    if (!m_output1) {
        if (outError) {
            *outError = "DXGI output is no longer available.";
        }
        return false;
    }

    HRESULT hr = m_output1->DuplicateOutput(m_ctx->GetDevice(), &m_duplication);
    if (FAILED(hr) || !m_duplication) {
        // Output interface itself may have gone stale after display topology change; try refreshing it once.
        auto outputs = EnumerateAttachedOutputs();
        if (m_monitorIndex >= 0 && static_cast<size_t>(m_monitorIndex) < outputs.size()) {
            m_output1 = outputs[static_cast<size_t>(m_monitorIndex)].output1;
            m_desktopRect = outputs[static_cast<size_t>(m_monitorIndex)].desc.DesktopCoordinates;
            if (m_output1) {
                hr = m_output1->DuplicateOutput(m_ctx->GetDevice(), &m_duplication);
            }
        }
    }

    if (FAILED(hr) || !m_duplication) {
        if (outError) {
            *outError = FormatHrError("IDXGIOutput1::DuplicateOutput failed", hr);
        }
        m_duplication.Reset();
        return false;
    }

    DXGI_OUTDUPL_DESC duplDesc{};
    m_duplication->GetDesc(&duplDesc);

    uint32_t texW = duplDesc.ModeDesc.Width;
    uint32_t texH = duplDesc.ModeDesc.Height;
    if (texW == 0 || texH == 0) {
        texW = static_cast<uint32_t>(m_desktopRect.right - m_desktopRect.left);
        texH = static_cast<uint32_t>(m_desktopRect.bottom - m_desktopRect.top);
    }

    if (!m_cleanDesktopTexture || !m_gpuCopyTexture || !m_gpuCopyRtv || texW != m_width || texH != m_height) {
        std::string texErr;
        if (!CreateInternalTextures(texW, texH, texErr)) {
            if (outError) {
                *outError = texErr;
            }
            m_duplication.Reset();
            return false;
        }
    }

    return true;
}

bool DxgiCapture::AcquireNextFrame(uint32_t timeoutMs, CapturedFrame& outFrame) {
    outFrame = CapturedFrame{};
    if (!m_initialized || !m_ctx) {
        return false;
    }

    if (!m_duplication) {
        // Attempt seamless recovery (e.g. after UAC prompt or lock screen).
        if (!ReinitDuplication(nullptr)) {
            bool unchanged = false;
            outFrame.texture = PrepareOutputTexture(unchanged);
            outFrame.width = m_width;
            outFrame.height = m_height;
            outFrame.qpcTimestamp = QueryQpcNow();
            outFrame.timedOut = true;
            outFrame.unchanged = unchanged;
            return outFrame.texture != nullptr;
        }
    }

    bool anyAcquired = false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        const UINT waitMs = (attempt == 0) ? timeoutMs : 0u;
        DXGI_OUTDUPL_FRAME_INFO frameInfo{};
        Microsoft::WRL::ComPtr<IDXGIResource> desktopResource;
        HRESULT hr = m_duplication->AcquireNextFrame(waitMs, &frameInfo, &desktopResource);

        if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
            break;
        }

        if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
            m_duplication.Reset();
            m_output1.Reset();
            ReinitDuplication(nullptr);
            if (!anyAcquired) {
                bool unchanged = false;
                outFrame.texture = PrepareOutputTexture(unchanged);
                outFrame.width = m_width;
                outFrame.height = m_height;
                outFrame.qpcTimestamp = QueryQpcNow();
                outFrame.timedOut = true;
                outFrame.unchanged = unchanged;
                return outFrame.texture != nullptr;
            }
            break;
        }

        if (FAILED(hr) || !desktopResource) {
            if (!anyAcquired) {
                return false;
            }
            break;
        }

        anyAcquired = true;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> desktopTex;
        hr = desktopResource.As(&desktopTex);
        if (SUCCEEDED(hr) && desktopTex) {
            D3D11_TEXTURE2D_DESC srcDesc{};
            desktopTex->GetDesc(&srcDesc);

            if (srcDesc.Width != m_width || srcDesc.Height != m_height) {
                std::string dummyErr;
                CreateInternalTextures(srcDesc.Width, srcDesc.Height, dummyErr);
            }

            if (m_cleanDesktopTexture &&
                (frameInfo.AccumulatedFrames > 0 || frameInfo.LastPresentTime.QuadPart != 0 || !m_hasFrameData)) {
                auto passLock = m_ctx->LockContext();
                ScopedD3dLock gpuLock(m_ctx->GetDevice());
                m_ctx->GetContext()->CopyResource(m_cleanDesktopTexture.Get(), desktopTex.Get());
                m_hasFrameData = true;
                ++m_desktopSeq;
            }
        }

        if (frameInfo.LastMouseUpdateTime.QuadPart != 0) {
            m_dxgiPointerSeen = true;
            m_dxgiPointerVisible = (frameInfo.PointerPosition.Visible != FALSE);
            m_dxgiPointerPos = frameInfo.PointerPosition.Position;
        }

        if (frameInfo.PointerShapeBufferSize > 0) {
            m_dxgiPointerShapeBuf.resize(frameInfo.PointerShapeBufferSize);
            UINT reqSize = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shapeInfo{};
            if (SUCCEEDED(m_duplication->GetFramePointerShape(
                    static_cast<UINT>(m_dxgiPointerShapeBuf.size()),
                    m_dxgiPointerShapeBuf.data(),
                    &reqSize,
                    &shapeInfo))) {
                m_dxgiPointerSeen = true;
                UpdateDxgiPointerShape(shapeInfo, m_dxgiPointerShapeBuf.data(), reqSize);
            }
        }

        desktopTex.Reset();
        desktopResource.Reset();
        m_duplication->ReleaseFrame();
    }

    bool unchanged = false;
    outFrame.texture = PrepareOutputTexture(unchanged);
    outFrame.width = m_width;
    outFrame.height = m_height;
    outFrame.qpcTimestamp = QueryQpcNow();
    outFrame.timedOut = !anyAcquired;
    outFrame.unchanged = unchanged;
    return outFrame.texture != nullptr;
}

void DxgiCapture::ReleaseFrame() {
    // DXGI frame is copied on GPU and released immediately inside AcquireNextFrame
    // so GPU cursor compositing and downstream GPU scaling never stall DXGI.
}

void DxgiCapture::SetCaptureCursor(bool enabled) {
    m_captureCursor.store(enabled, std::memory_order_relaxed);
}

ID3D11Texture2D* DxgiCapture::PrepareOutputTexture(bool& outUnchanged) {
    outUnchanged = false;
    if (!m_cleanDesktopTexture) {
        return nullptr;
    }

    const bool pipelineReady = m_captureCursor.load(std::memory_order_relaxed) &&
                               (m_gpuCopyTexture != nullptr) &&
                               (m_gpuCopyRtv != nullptr) &&
                               m_cursorPipeline.ready;
    if (!pipelineReady) {
        outUnchanged = m_hasOutputBaseline &&
                       (m_desktopSeq == m_lastCompositedSeq) &&
                       !m_lastCursorVisible;
        m_hasOutputBaseline = true;
        m_lastCompositedSeq = m_desktopSeq;
        m_lastCursorVisible = false;
        return m_cleanDesktopTexture.Get();
    }

    if (m_dxgiPointerSeen) {
        if (!m_dxgiPointerVisible) {
            // DXGI reports cursor hidden or baked into software desktop frame: never draw a second cursor!
            outUnchanged = m_hasOutputBaseline &&
                           (m_desktopSeq == m_lastCompositedSeq) &&
                           !m_lastCursorVisible;
            m_hasOutputBaseline = true;
            m_lastCompositedSeq = m_desktopSeq;
            m_lastCursorVisible = false;
            return m_cleanDesktopTexture.Get();
        }

        const int drawX = static_cast<int>(m_dxgiPointerPos.x);
        const int drawY = static_cast<int>(m_dxgiPointerPos.y);
        int cursorW = m_dxgiPointerW;
        int cursorH = m_dxgiPointerH;
        ID3D11ShaderResourceView* srv = m_dxgiCursorSrv.Get();
        HCURSOR fallbackCursor = nullptr;
        const uint64_t shapeKey = m_dxgiPointerShapeSeq;

        if (!srv || cursorW <= 0 || cursorH <= 0) {
            CURSORINFO ci{};
            ci.cbSize = sizeof(ci);
            if (GetCursorInfo(&ci) && ((ci.flags & CURSOR_SHOWING) != 0) && ci.hCursor) {
                int dummyHotX = 0;
                int dummyHotY = 0;
                if (UpdateCursorTexture(ci.hCursor, cursorW, cursorH, dummyHotX, dummyHotY)) {
                    srv = m_cursorSrv.Get();
                    fallbackCursor = ci.hCursor;
                }
            }
        }

        if (!srv || cursorW <= 0 || cursorH <= 0) {
            outUnchanged = m_hasOutputBaseline &&
                           (m_desktopSeq == m_lastCompositedSeq) &&
                           !m_lastCursorVisible;
            m_hasOutputBaseline = true;
            m_lastCompositedSeq = m_desktopSeq;
            m_lastCursorVisible = false;
            return m_cleanDesktopTexture.Get();
        }

        if (m_hasOutputBaseline &&
            (m_desktopSeq == m_lastCompositedSeq) &&
            m_lastCursorVisible &&
            drawX == m_lastCursorPos.x &&
            drawY == m_lastCursorPos.y &&
            shapeKey == m_lastCursorShapeSeq &&
            fallbackCursor == m_lastCursorHandle) {
            outUnchanged = true;
            return m_gpuCopyTexture.Get();
        }

        DrawCursorOnGpuTexture(drawX, drawY, cursorW, cursorH, srv);
        m_hasOutputBaseline = true;
        m_lastCompositedSeq = m_desktopSeq;
        m_lastCursorVisible = true;
        m_lastCursorPos = POINT{ drawX, drawY };
        m_lastCursorHandle = fallbackCursor;
        m_lastCursorShapeSeq = shapeKey;
        outUnchanged = false;
        return m_gpuCopyTexture.Get();
    }

    // Fallback path only before first DXGI LastMouseUpdateTime arrives after capture init
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    const bool cursorVisible = GetCursorInfo(&ci) &&
                               ((ci.flags & CURSOR_SHOWING) != 0) &&
                               (ci.hCursor != nullptr) &&
                               PtInRect(&m_desktopRect, ci.ptScreenPos);

    if (!cursorVisible) {
        outUnchanged = m_hasOutputBaseline &&
                       (m_desktopSeq == m_lastCompositedSeq) &&
                       !m_lastCursorVisible;
        m_hasOutputBaseline = true;
        m_lastCompositedSeq = m_desktopSeq;
        m_lastCursorVisible = false;
        return m_cleanDesktopTexture.Get();
    }

    int cursorW = 0;
    int cursorH = 0;
    int hotX = 0;
    int hotY = 0;
    const bool haveTex = UpdateCursorTexture(ci.hCursor, cursorW, cursorH, hotX, hotY) &&
                         (m_cursorSrv != nullptr) &&
                         (cursorW > 0) &&
                         (cursorH > 0);
    const int drawX = static_cast<int>(ci.ptScreenPos.x - m_desktopRect.left) - hotX;
    const int drawY = static_cast<int>(ci.ptScreenPos.y - m_desktopRect.top) - hotY;

    if (m_hasOutputBaseline &&
        (m_desktopSeq == m_lastCompositedSeq) &&
        m_lastCursorVisible &&
        drawX == m_lastCursorPos.x &&
        drawY == m_lastCursorPos.y &&
        ci.hCursor == m_lastCursorHandle &&
        haveTex) {
        outUnchanged = true;
        return m_gpuCopyTexture.Get();
    }

    DrawCursorOnGpuTexture(drawX, drawY, cursorW, cursorH, haveTex ? m_cursorSrv.Get() : nullptr);
    m_hasOutputBaseline = true;
    m_lastCompositedSeq = m_desktopSeq;
    m_lastCursorVisible = true;
    m_lastCursorPos = POINT{ drawX, drawY };
    m_lastCursorHandle = ci.hCursor;
    m_lastCursorShapeSeq = 0;
    outUnchanged = false;
    return m_gpuCopyTexture.Get();
}

bool DxgiCapture::UploadCursorBgraTexture(const uint32_t* bgraPixels, int width, int height) {
    if (!bgraPixels || width <= 0 || height <= 0 || !m_ctx || !m_ctx->GetDevice()) {
        return false;
    }

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = static_cast<UINT>(width);
    texDesc.Height = static_cast<UINT>(height);
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc = {1, 0};
    texDesc.Usage = D3D11_USAGE_IMMUTABLE;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = bgraPixels;
    initData.SysMemPitch = static_cast<UINT>(width * 4);

    ID3D11Device* device = m_ctx->GetDevice();
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cursorTex;
    HRESULT hr = device->CreateTexture2D(&texDesc, &initData, &cursorTex);
    if (FAILED(hr) || !cursorTex) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cursorSrv;
    hr = device->CreateShaderResourceView(cursorTex.Get(), nullptr, &cursorSrv);
    if (FAILED(hr) || !cursorSrv) {
        return false;
    }

    m_cursorTex = std::move(cursorTex);
    m_cursorSrv = std::move(cursorSrv);
    return true;
}

bool DxgiCapture::UpdateDxgiPointerShape(
    const DXGI_OUTDUPL_POINTER_SHAPE_INFO& shapeInfo,
    const uint8_t* shapeBytes,
    size_t byteSize) {
    if (!shapeBytes || byteSize == 0 || shapeInfo.Width == 0 || shapeInfo.Height == 0 || !m_ctx || !m_ctx->GetDevice()) {
        return false;
    }

    const int width = std::clamp(static_cast<int>(shapeInfo.Width), 1, 256);
    int height = static_cast<int>(shapeInfo.Height);
    if (shapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        height /= 2;
    }
    height = std::clamp(height, 1, 256);

    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint32_t> bgra(pixelCount, 0u);
    std::vector<uint8_t> xorMask(pixelCount, 0u);
    bool hasXorPixels = false;

    if (shapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
        const size_t minRowBytes = static_cast<size_t>(width) * 4u;
        if (shapeInfo.Pitch < minRowBytes || static_cast<size_t>(height) * shapeInfo.Pitch > byteSize) {
            return false;
        }
        bool allPremultiplied = true;
        for (int y = 0; y < height; ++y) {
            const uint8_t* row = shapeBytes + static_cast<size_t>(y) * shapeInfo.Pitch;
            for (int x = 0; x < width; ++x) {
                uint32_t px = 0;
                std::memcpy(&px, row + static_cast<size_t>(x) * 4u, 4);
                const uint32_t b = px & 0xFFu;
                const uint32_t g = (px >> 8) & 0xFFu;
                const uint32_t r = (px >> 16) & 0xFFu;
                const uint32_t a = (px >> 24) & 0xFFu;
                if (a > 0u && a < 255u && (r > a || g > a || b > a)) {
                    allPremultiplied = false;
                }
                bgra[static_cast<size_t>(y) * width + x] = px;
            }
        }
        if (allPremultiplied) {
            for (uint32_t& px : bgra) {
                const uint32_t a = (px >> 24) & 0xFFu;
                if (a > 0u && a < 255u) {
                    const uint32_t b = (std::min)(255u, ((px & 0xFFu) * 255u + a / 2u) / a);
                    const uint32_t g = (std::min)(255u, (((px >> 8) & 0xFFu) * 255u + a / 2u) / a);
                    const uint32_t r = (std::min)(255u, (((px >> 16) & 0xFFu) * 255u + a / 2u) / a);
                    px = (a << 24) | (r << 16) | (g << 8) | b;
                }
            }
        }
    } else if (shapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
        const size_t minRowBytes = static_cast<size_t>(width) * 4u;
        if (shapeInfo.Pitch < minRowBytes || static_cast<size_t>(height) * shapeInfo.Pitch > byteSize) {
            return false;
        }
        for (int y = 0; y < height; ++y) {
            const uint8_t* row = shapeBytes + static_cast<size_t>(y) * shapeInfo.Pitch;
            for (int x = 0; x < width; ++x) {
                uint32_t px = 0;
                std::memcpy(&px, row + static_cast<size_t>(x) * 4u, 4);
                const uint32_t rgb = px & 0x00FFFFFFu;
                const uint32_t mask = (px >> 24) & 0xFFu;
                const size_t idx = static_cast<size_t>(y) * width + x;
                if (mask == 0u) {
                    bgra[idx] = 0xFF000000u | rgb;
                } else if (rgb == 0u) {
                    bgra[idx] = 0u;
                } else {
                    xorMask[idx] = 1u;
                    hasXorPixels = true;
                    bgra[idx] = 0xFF181818u;
                }
            }
        }
    } else if (shapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        const size_t minRowBytes = static_cast<size_t>((width + 7) / 8);
        if (shapeInfo.Pitch < minRowBytes || static_cast<size_t>(height * 2) * shapeInfo.Pitch > byteSize) {
            return false;
        }
        for (int y = 0; y < height; ++y) {
            const uint8_t* andRow = shapeBytes + static_cast<size_t>(y) * shapeInfo.Pitch;
            const uint8_t* xorRow = shapeBytes + static_cast<size_t>(y + height) * shapeInfo.Pitch;
            for (int x = 0; x < width; ++x) {
                const uint8_t bitMask = static_cast<uint8_t>(0x80u >> (x & 7));
                const bool andBit = (andRow[x >> 3] & bitMask) != 0u;
                const bool xorBit = (xorRow[x >> 3] & bitMask) != 0u;
                const size_t idx = static_cast<size_t>(y) * width + x;
                if (!andBit) {
                    bgra[idx] = xorBit ? 0xFFFFFFFFu : 0xFF000000u;
                } else if (!xorBit) {
                    bgra[idx] = 0u;
                } else {
                    xorMask[idx] = 1u;
                    hasXorPixels = true;
                    bgra[idx] = 0xFF181818u;
                }
            }
        }
    } else {
        return false;
    }

    if (hasXorPixels) {
        constexpr uint32_t kXorOutlineBgra = 0xD8F8F8F8u;
        const size_t stride = static_cast<size_t>(width);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const size_t idx = static_cast<size_t>(y) * stride + static_cast<size_t>(x);
                if (bgra[idx] != 0u) {
                    continue;
                }
                const bool nearXor =
                    (x > 0 && xorMask[idx - 1] != 0u) ||
                    (x + 1 < width && xorMask[idx + 1] != 0u) ||
                    (y > 0 && xorMask[idx - stride] != 0u) ||
                    (y + 1 < height && xorMask[idx + stride] != 0u);
                if (nearXor) {
                    bgra[idx] = kXorOutlineBgra;
                }
            }
        }
    }

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = static_cast<UINT>(width);
    texDesc.Height = static_cast<UINT>(height);
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc = {1, 0};
    texDesc.Usage = D3D11_USAGE_IMMUTABLE;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = bgra.data();
    initData.SysMemPitch = static_cast<UINT>(width * 4);

    ID3D11Device* device = m_ctx->GetDevice();
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cursorTex;
    HRESULT hr = device->CreateTexture2D(&texDesc, &initData, &cursorTex);
    if (FAILED(hr) || !cursorTex) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cursorSrv;
    hr = device->CreateShaderResourceView(cursorTex.Get(), nullptr, &cursorSrv);
    if (FAILED(hr) || !cursorSrv) {
        return false;
    }

    m_dxgiCursorTex = std::move(cursorTex);
    m_dxgiCursorSrv = std::move(cursorSrv);
    m_dxgiPointerW = width;
    m_dxgiPointerH = height;
    ++m_dxgiPointerShapeSeq;
    return true;
}

bool DxgiCapture::UpdateCursorTexture(HCURSOR hCursor, int& outW, int& outH, int& outHotX, int& outHotY) {
    outW = 0;
    outH = 0;
    outHotX = 0;
    outHotY = 0;

    if (!hCursor || !m_ctx || !m_ctx->GetDevice()) {
        return false;
    }

    if (hCursor == m_cachedCursorHandle && m_cursorSrv && m_cursorW > 0 && m_cursorH > 0) {
        outW = m_cursorW;
        outH = m_cursorH;
        outHotX = m_cursorHotX;
        outHotY = m_cursorHotY;
        return true;
    }

    m_cursorSrv.Reset();
    m_cursorTex.Reset();
    m_cachedCursorHandle = nullptr;
    m_cursorW = 0;
    m_cursorH = 0;
    m_cursorHotX = 0;
    m_cursorHotY = 0;

    ICONINFO iconInfo{};
    IconBitmapGuard iconGuard;
    int width = 0;
    int height = 0;
    int hotX = 0;
    int hotY = 0;

    if (GetIconInfo(hCursor, &iconInfo)) {
        iconGuard.hbmMask = iconInfo.hbmMask;
        iconGuard.hbmColor = iconInfo.hbmColor;
        hotX = static_cast<int>(iconInfo.xHotspot);
        hotY = static_cast<int>(iconInfo.yHotspot);

        BITMAP bmp{};
        if (iconInfo.hbmColor != nullptr && GetObjectW(iconInfo.hbmColor, sizeof(bmp), &bmp) == sizeof(bmp)) {
            width = bmp.bmWidth;
            height = std::abs(bmp.bmHeight);
        } else if (iconInfo.hbmMask != nullptr && GetObjectW(iconInfo.hbmMask, sizeof(bmp), &bmp) == sizeof(bmp)) {
            width = bmp.bmWidth;
            // Monochrome cursors pack AND mask and XOR mask vertically in hbmMask.
            height = std::abs(bmp.bmHeight) / 2;
        }
    }

    if (width <= 0 || height <= 0) {
        width = GetSystemMetrics(SM_CXCURSOR);
        height = GetSystemMetrics(SM_CYCURSOR);
    }
    width = std::clamp(width, 1, 256);
    height = std::clamp(height, 1, 256);

    DibSurfaceGuard blackSurf;
    DibSurfaceGuard whiteSurf;
    if (!blackSurf.Create(width, height) || !whiteSurf.Create(width, height)) {
        return false;
    }

    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    auto* blackPixels = static_cast<uint32_t*>(blackSurf.bits);
    auto* whitePixels = static_cast<uint32_t*>(whiteSurf.bits);
    std::fill_n(blackPixels, pixelCount, 0x00000000u);
    std::fill_n(whitePixels, pixelCount, 0x00FFFFFFu);

    if (!DrawIconEx(blackSurf.dc, 0, 0, hCursor, width, height, 0, nullptr, DI_NORMAL) ||
        !DrawIconEx(whiteSurf.dc, 0, 0, hCursor, width, height, 0, nullptr, DI_NORMAL)) {
        return false;
    }
    GdiFlush();

    std::vector<uint32_t> bgraPixels(pixelCount, 0u);
    std::vector<uint8_t> xorMask(pixelCount, 0u);
    bool hasXorPixels = false;

    for (size_t i = 0; i < pixelCount; ++i) {
        const uint32_t bp = blackPixels[i];
        const uint32_t wp = whitePixels[i];

        const int bB = static_cast<int>(bp & 0xFFu);
        const int bG = static_cast<int>((bp >> 8) & 0xFFu);
        const int bR = static_cast<int>((bp >> 16) & 0xFFu);

        const int wB = static_cast<int>(wp & 0xFFu);
        const int wG = static_cast<int>((wp >> 8) & 0xFFu);
        const int wR = static_cast<int>((wp >> 16) & 0xFFu);

        const int dB = wB - bB;
        const int dG = wG - bG;
        const int dR = wR - bR;
        const int lumBlack = (299 * bR + 587 * bG + 114 * bB) / 1000;
        const int lumWhite = (299 * wR + 587 * wG + 114 * wB) / 1000;
        const int lumDiff = lumWhite - lumBlack;

        if (lumDiff < -8 || dR < -8 || dG < -8 || dB < -8) {
            // Monochrome/XOR inverted cursor pixel (e.g. I-beam caret or crosshair).
            xorMask[i] = 1u;
            hasXorPixels = true;
            bgraPixels[i] = 0xFF181818u;
            continue;
        }

        const int avgDiff = std::clamp((dR + dG + dB + 1) / 3, 0, 255);
        const int alpha = 255 - avgDiff;
        if (alpha <= 0) {
            bgraPixels[i] = 0x00000000u;
            continue;
        }

        const int outR = std::clamp((bR * 255 + alpha / 2) / alpha, 0, 255);
        const int outG = std::clamp((bG * 255 + alpha / 2) / alpha, 0, 255);
        const int outB = std::clamp((bB * 255 + alpha / 2) / alpha, 0, 255);
        bgraPixels[i] = (static_cast<uint32_t>(alpha) << 24) |
                        (static_cast<uint32_t>(outR) << 16) |
                        (static_cast<uint32_t>(outG) << 8) |
                        static_cast<uint32_t>(outB);
    }

    if (hasXorPixels) {
        constexpr uint32_t kXorOutlineBgra = 0xD8F8F8F8u;
        const size_t stride = static_cast<size_t>(width);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const size_t idx = static_cast<size_t>(y) * stride + static_cast<size_t>(x);
                if (bgraPixels[idx] != 0u) {
                    continue;
                }
                const bool nearXor =
                    (x > 0 && xorMask[idx - 1] != 0u) ||
                    (x + 1 < width && xorMask[idx + 1] != 0u) ||
                    (y > 0 && xorMask[idx - stride] != 0u) ||
                    (y + 1 < height && xorMask[idx + stride] != 0u);
                if (nearXor) {
                    bgraPixels[idx] = kXorOutlineBgra;
                }
            }
        }
    }

    if (!UploadCursorBgraTexture(bgraPixels.data(), width, height)) {
        return false;
    }

    m_cachedCursorHandle = hCursor;
    m_cursorW = width;
    m_cursorH = height;
    m_cursorHotX = hotX;
    m_cursorHotY = hotY;

    outW = m_cursorW;
    outH = m_cursorH;
    outHotX = m_cursorHotX;
    outHotY = m_cursorHotY;
    return true;
}

void DxgiCapture::DrawCursorOnGpuTexture(
    int drawX,
    int drawY,
    int cursorW,
    int cursorH,
    ID3D11ShaderResourceView* cursorSrv) {
    if (!m_gpuCopyTexture || !m_gpuCopyRtv || !m_cleanDesktopTexture || !m_ctx || !m_ctx->GetContext()) {
        return;
    }

    ID3D11DeviceContext* immediateCtx = m_ctx->GetContext();
    const bool haveCursorTex = m_cursorPipeline.ready &&
                               (cursorSrv != nullptr) &&
                               (cursorW > 0) &&
                               (cursorH > 0) &&
                               (m_width > 0) &&
                               (m_height > 0);

    float rectNdc[4]{};
    if (haveCursorTex) {
        const float fw = static_cast<float>(m_width);
        const float fh = static_cast<float>(m_height);
        rectNdc[0] = (2.0f * static_cast<float>(drawX) / fw) - 1.0f;
        rectNdc[1] = 1.0f - (2.0f * static_cast<float>(drawY) / fh);
        rectNdc[2] = 2.0f * static_cast<float>(cursorW) / fw;
        rectNdc[3] = -2.0f * static_cast<float>(cursorH) / fh;
    }

    ID3D11ShaderResourceView* srvToDraw = haveCursorTex ? cursorSrv : nullptr;

    if (m_deferredContext) {
        RecordCursorCompositeCommands(
            m_deferredContext.Get(),
            m_gpuCopyTexture.Get(),
            m_cleanDesktopTexture.Get(),
            m_gpuCopyRtv.Get(),
            m_cursorPipeline,
            srvToDraw,
            rectNdc,
            m_width,
            m_height);

        Microsoft::WRL::ComPtr<ID3D11CommandList> cmdList;
        if (SUCCEEDED(m_deferredContext->FinishCommandList(FALSE, &cmdList)) && cmdList) {
            auto passLock = m_ctx->LockContext();
            ScopedD3dLock gpuLock(m_ctx->GetDevice());
            immediateCtx->ExecuteCommandList(cmdList.Get(), TRUE);
            return;
        }
    }

    auto passLock = m_ctx->LockContext();
    ScopedD3dLock gpuLock(m_ctx->GetDevice());
    RecordCursorCompositeCommands(
        immediateCtx,
        m_gpuCopyTexture.Get(),
        m_cleanDesktopTexture.Get(),
        m_gpuCopyRtv.Get(),
        m_cursorPipeline,
        srvToDraw,
        rectNdc,
        m_width,
        m_height);
}

} // namespace obslite
