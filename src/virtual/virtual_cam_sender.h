#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace obslite {

class D3D11Context;
struct VCamSharedBuffer;

enum class VCamRegStatus : uint8_t {
    NotInstalled = 0,
    UserRegistered = 1,
    SystemRegistered = 2
};

/// Real-time GPU->YUY2 shared-memory producer driving `OBS-Lite Virtual Camera` (DirectShow filter DLL)
/// and handling zero-dependency embedded DLL extraction & COM/DirectShow registration.
class VirtualCamSender {
public:
    VirtualCamSender() = default;
    ~VirtualCamSender();

    VirtualCamSender(const VirtualCamSender&) = delete;
    VirtualCamSender& operator=(const VirtualCamSender&) = delete;

    static std::wstring GetDllInstallPath();
    static VCamRegStatus QueryRegistrationStatus();
    static bool EnsureDllExtracted(std::string& outError);
    static bool RegisterVirtualCamera(bool systemWideUac, std::string& outError);
    static bool UnregisterVirtualCamera(std::string& outError);

    /// Opens shared frame buffer & GPU 720p downscale/staging pipeline (auto-registers per-user if needed).
    bool Start(D3D11Context* ctx, std::string& outError);
    void Stop();

    /// Throttled to 30 FPS; converts GPU BGRA capture frame to 1280x720 YUY2 with zero pipeline stall.
    void SubmitFrame(ID3D11Texture2D* bgraInput);

    bool IsRunning() const { return m_running.load(std::memory_order_acquire); }
    uint64_t GetFramesSent() const { return m_framesSent.load(std::memory_order_relaxed); }

private:
    bool EnsureScalePipeline(uint32_t inW, uint32_t inH, DXGI_FORMAT format, std::string& outError);
    ID3D11VideoProcessorInputView* GetOrCreateInputView(ID3D11Texture2D* inputTex);
    void ReleaseD3dResources();

    std::mutex m_mutex;
    D3D11Context* m_ctx = nullptr;
    HANDLE m_hMap = nullptr;
    VCamSharedBuffer* m_shm = nullptr;

    Microsoft::WRL::ComPtr<ID3D11VideoDevice> m_videoDevice;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> m_videoContext;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> m_vpEnum;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> m_vp;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_outBgraTex;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> m_outVpView;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_staging[2];
    bool m_stagingHasData[2]{};
    int m_stagingIdx = 0;

    uint32_t m_inW = 0;
    uint32_t m_inH = 0;
    DXGI_FORMAT m_inFmt = DXGI_FORMAT_UNKNOWN;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_cachedInTex;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> m_cachedInView;

    int64_t m_qpcFreq = 1;
    int64_t m_lastSubmitQpc = 0;

    std::atomic<bool> m_running{false};
    std::atomic<uint64_t> m_framesSent{0};
};

} // namespace obslite
