#pragma once

#include "core/types.h"

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace obslite {

class D3D11Context;

/// Manages OBS-style Image/Photo & Webcam PiP overlay layers composited cleanly on GPU.
/// Zero-overhead fast path: when no overlay is visible, returns the base texture untouched
/// with zero GPU copies or draw calls.
class SceneOverlayManager {
public:
    SceneOverlayManager() = default;
    ~SceneOverlayManager();

    SceneOverlayManager(const SceneOverlayManager&) = delete;
    SceneOverlayManager& operator=(const SceneOverlayManager&) = delete;

    static std::vector<WebcamDeviceInfo> EnumWebcams();
    static bool ProbeImageDimensions(const std::wstring& path, uint32_t& outW, uint32_t& outH);

    bool Initialize(D3D11Context* ctx, std::string& outError);
    void Shutdown();

    /// Synchronizes live GPU textures and active webcam capture threads from AppConfig::overlays.
    void SyncOverlays(const std::vector<SceneOverlayConfig>& configs);

    bool HasVisibleOverlays() const { return m_hasVisible.load(std::memory_order_acquire); }

    /// Composites visible overlays onto `baseTex` (preserving baseTex when no visible overlay exists).
    ID3D11Texture2D* CompositeIfNeeded(
        ID3D11Texture2D* baseTex,
        bool baseUnchanged,
        bool& outEffectiveUnchanged);

    /// Automated test verifying webcam enumeration, WIC alpha PNG load, 0-overhead fast path, and GPU blend.
    static bool RunOverlaySelfTest(std::string& outReport);

private:
    struct RuntimeOverlay {
        SceneOverlayConfig cfg{};
        Microsoft::WRL::ComPtr<ID3D11Texture2D> gpuTex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        uint32_t texW = 0;
        uint32_t texH = 0;

        // Live Webcam reader state (only active when type == Webcam && visible)
        std::atomic<bool> camStop{false};
        std::thread camThread;
        std::mutex camFrameMutex;
        std::vector<uint8_t> camBgra;
        uint32_t camW = 0;
        uint32_t camH = 0;
        uint64_t camFrameSeq = 0;
        uint64_t uploadedSeq = 0;
    };

    void StartWebcamWorker(const std::shared_ptr<RuntimeOverlay>& ov);
    static void StopWebcamWorker(const std::shared_ptr<RuntimeOverlay>& ov);
    bool EnsureCanvasTarget(uint32_t width, uint32_t height, DXGI_FORMAT format);

    D3D11Context* m_ctx = nullptr;
    bool m_initialized = false;
    std::atomic<bool> m_hasVisible{false};
    bool m_layoutDirty = true;

    std::mutex m_overlaysMutex;
    std::vector<std::shared_ptr<RuntimeOverlay>> m_overlays;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    Microsoft::WRL::ComPtr<ID3D11BlendState> m_blendState;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_rastState;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_depthState;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_canvasTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_canvasRtv;
    uint32_t m_canvasW = 0;
    uint32_t m_canvasH = 0;
    DXGI_FORMAT m_canvasFormat = DXGI_FORMAT_UNKNOWN;
};

} // namespace obslite
