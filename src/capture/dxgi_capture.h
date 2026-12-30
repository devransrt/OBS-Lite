#pragma once

#include "core/interfaces.h"
#include "core/types.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace obslite {

class D3D11Context;

/// Desktop Duplication API (DXGI) capture backend for monitors.
class DxgiCapture final : public ICaptureBackend {
public:
    static std::vector<MonitorInfo> EnumMonitors();
    static bool VerifyCursorShaderCompile(ID3D11Device* dev, std::string& outError);

    explicit DxgiCapture(D3D11Context* ctx);
    ~DxgiCapture() override;

    DxgiCapture(const DxgiCapture&) = delete;
    DxgiCapture& operator=(const DxgiCapture&) = delete;

    bool Initialize(const AppConfig& cfg, std::string& outError) override;
    void Shutdown() override;
    bool AcquireNextFrame(uint32_t timeoutMs, CapturedFrame& outFrame) override;
    void ReleaseFrame() override;
    void SetCaptureCursor(bool enabled) override;
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    const char* GetName() const override { return "DXGI DDA"; }

private:
    struct CursorPipeline {
        Microsoft::WRL::ComPtr<ID3D11VertexShader> vs;
        Microsoft::WRL::ComPtr<ID3D11PixelShader> ps;
        Microsoft::WRL::ComPtr<ID3D11Buffer> cb;
        Microsoft::WRL::ComPtr<ID3D11BlendState> blendState;
        Microsoft::WRL::ComPtr<ID3D11SamplerState> samplerState;
        Microsoft::WRL::ComPtr<ID3D11RasterizerState> rastState;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthState;
        bool ready = false;

        void Reset() {
            ready = false;
            depthState.Reset();
            rastState.Reset();
            samplerState.Reset();
            blendState.Reset();
            cb.Reset();
            ps.Reset();
            vs.Reset();
        }
    };

    static bool CreateCursorPipelineResources(ID3D11Device* device, CursorPipeline& outPipeline, std::string& outError);
    static void RecordCursorCompositeCommands(
        ID3D11DeviceContext* cmdCtx,
        ID3D11Texture2D* dstTex,
        ID3D11Texture2D* srcTex,
        ID3D11RenderTargetView* dstRtv,
        const CursorPipeline& pipe,
        ID3D11ShaderResourceView* cursorSrv,
        const float (&rectNdc)[4],
        uint32_t targetW,
        uint32_t targetH);

    bool CreateInternalTextures(uint32_t width, uint32_t height, std::string& outError);
    bool CreateCursorPipeline(std::string& outError);
    bool UpdateDxgiPointerShape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& shapeInfo, const uint8_t* shapeBytes, size_t byteSize);
    bool UploadCursorBgraTexture(const uint32_t* bgraPixels, int width, int height);
    bool UpdateCursorTexture(HCURSOR hCursor, int& outW, int& outH, int& outHotX, int& outHotY);
    bool ReinitDuplication(std::string* outError = nullptr);
    ID3D11Texture2D* PrepareOutputTexture(bool& outUnchanged);
    void DrawCursorOnGpuTexture(int drawX, int drawY, int cursorW, int cursorH, ID3D11ShaderResourceView* cursorSrv);

    D3D11Context* m_ctx = nullptr;
    int m_monitorIndex = 0;
    std::atomic<bool> m_captureCursor{true};
    bool m_initialized = false;
    bool m_hasFrameData = false;
    uint64_t m_desktopSeq = 0;
    uint64_t m_lastCompositedSeq = 0;
    bool m_hasOutputBaseline = false;
    bool m_lastCursorVisible = false;
    POINT m_lastCursorPos{};
    HCURSOR m_lastCursorHandle = nullptr;
    uint64_t m_lastCursorShapeSeq = 0;

    // Frame-synchronized DXGI hardware pointer tracking (prevents async GetCursorInfo flicker/double cursor)
    bool m_dxgiPointerSeen = false;
    bool m_dxgiPointerVisible = false;
    POINT m_dxgiPointerPos{};
    std::vector<uint8_t> m_dxgiPointerShapeBuf;
    uint64_t m_dxgiPointerShapeSeq = 0;
    int m_dxgiPointerW = 0;
    int m_dxgiPointerH = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_dxgiCursorTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_dxgiCursorSrv;

    Microsoft::WRL::ComPtr<IDXGIOutput1> m_output1;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_duplication;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_cleanDesktopTexture;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_gpuCopyTexture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_gpuCopyRtv;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_deferredContext;
    CursorPipeline m_cursorPipeline;

    HCURSOR m_cachedCursorHandle = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_cursorTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_cursorSrv;
    int m_cursorW = 0;
    int m_cursorH = 0;
    int m_cursorHotX = 0;
    int m_cursorHotY = 0;

    RECT m_desktopRect{};
    uint32_t m_width = 0;
    uint32_t m_height = 0;
};

} // namespace obslite
