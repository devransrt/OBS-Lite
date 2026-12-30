#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace obslite {

class D3D11Context;

/// Hardware D3D11 VideoProcessor scaler & BGRA->NV12 converter with a fixed FIFO round-robin NV12 pool,
/// application-tracked in-flight slot protection, unchanged-frame skip optimization, and GPU-downscaled preview SRV manager.
class GpuScaler {
public:
    static constexpr size_t kNv12PoolSize = 24;
    static constexpr uint32_t kPreviewMaxWidth = 640;

    GpuScaler() = default;
    ~GpuScaler();

    GpuScaler(const GpuScaler&) = delete;
    GpuScaler& operator=(const GpuScaler&) = delete;
    GpuScaler(GpuScaler&&) = delete;
    GpuScaler& operator=(GpuScaler&&) = delete;

    bool Initialize(D3D11Context* ctx, uint32_t inW, uint32_t inH, uint32_t outW, uint32_t outH, std::string& outError);
    void Shutdown();

    /// Scales and converts BGRA input texture to letterboxed NV12 on GPU using a fixed FIFO round-robin pool.
    /// If skipIfUnchanged is true and a valid NV12 texture is already rendered, returns the exact last output immediately.
    bool ProcessFrame(ID3D11Texture2D* bgraInput, ID3D11Texture2D** outNv12Texture, bool skipIfUnchanged = false);

    /// Application-owned in-flight tracking so a pool slot currently queued or encoding is never overwritten.
    void AcquireSlotRef(ID3D11Texture2D* nv12Texture);
    void ReleaseSlotRef(ID3D11Texture2D* nv12Texture);
    size_t GetPoolSize() const;

    /// Sets max horizontal preview resolution (e.g. 640, 1280, 1920, 3840).
    void SetPreviewMaxWidth(uint32_t maxWidth);

    /// Updates the downscaled BGRA ShaderResourceView texture on GPU for ImGui preview.
    bool UpdatePreview(ID3D11Texture2D* bgraInput, bool skipIfUnchanged = false);

    ID3D11ShaderResourceView* GetPreviewSrv() const;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GetPreviewSrvRef() const;
    uint32_t GetPreviewWidth() const;
    uint32_t GetPreviewHeight() const;

private:
    struct CachedInputView {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> view;
    };

    bool RebuildVideoProcessor(uint32_t inW, uint32_t inH, std::string& outError);
    bool RebuildPreviewPipeline(uint32_t inW, uint32_t inH, DXGI_FORMAT format);
    ID3D11VideoProcessorInputView* GetOrCreateInputView(ID3D11Texture2D* inputTex);
    ID3D11VideoProcessorInputView* GetOrCreatePreviewInputView(ID3D11Texture2D* inputTex);

    D3D11Context* m_ctx = nullptr;
    uint32_t m_inW = 0;
    uint32_t m_inH = 0;
    uint32_t m_outW = 0;
    uint32_t m_outH = 0;

    Microsoft::WRL::ComPtr<ID3D11VideoDevice> m_videoDevice;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> m_videoContext;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> m_vpEnumerator;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> m_videoProcessor;

    mutable std::mutex m_poolRefMutex;
    std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> m_nv12Pool;
    std::vector<Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView>> m_vpOutputViews;
    std::vector<uint32_t> m_poolInFlight;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_lastOutputTex;
    size_t m_nextPoolSlot = 0;

    std::array<CachedInputView, 3> m_inputViewCache;
    size_t m_nextCacheSlot = 0;

    mutable std::mutex m_previewMutex;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_previewTexture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_previewSrv;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> m_previewVpEnum;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> m_previewVp;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> m_previewOutView;
    std::array<CachedInputView, 3> m_previewInputViewCache;
    size_t m_nextPreviewCacheSlot = 0;
    bool m_previewUsesGpuScale = false;
    bool m_hasValidPreview = false;
    DXGI_FORMAT m_previewSrcFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t m_previewSrcW = 0;
    uint32_t m_previewSrcH = 0;
    std::atomic<uint32_t> m_previewMaxWidth{1920};
    uint32_t m_builtPreviewMaxW = 0;
    uint32_t m_previewWidth = 0;
    uint32_t m_previewHeight = 0;
};

} // namespace obslite
