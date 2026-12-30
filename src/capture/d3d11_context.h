#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfobjects.h>
#include <wrl/client.h>
#include <mutex>
#include <string>

namespace obslite {

/// Manages the shared hardware D3D11 device, pass-level context mutex, multithread protection,
/// and Media Foundation DXGI device manager.
class D3D11Context {
public:
    D3D11Context() = default;
    ~D3D11Context();

    D3D11Context(const D3D11Context&) = delete;
    D3D11Context& operator=(const D3D11Context&) = delete;
    D3D11Context(D3D11Context&&) = delete;
    D3D11Context& operator=(D3D11Context&&) = delete;

    bool Initialize(std::string& outError);
    void Shutdown();

    /// Serializes multi-step ID3D11DeviceContext passes across UI, capture, overlay, scaler, and VCam.
    std::unique_lock<std::recursive_mutex> LockContext() const {
        return std::unique_lock<std::recursive_mutex>(m_ctxMutex);
    }

    ID3D11Device* GetDevice() const { return m_device.Get(); }
    ID3D11DeviceContext* GetContext() const { return m_context.Get(); }
    IDXGIDevice* GetDXGIDevice() const { return m_dxgiDevice.Get(); }
    IMFDXGIDeviceManager* GetMFDeviceManager() const { return m_mfDeviceManager.Get(); }
    UINT GetMFResetToken() const { return m_mfResetToken; }
    bool IsInitialized() const { return m_device != nullptr && m_context != nullptr; }

private:
    mutable std::recursive_mutex m_ctxMutex;
    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<IDXGIDevice> m_dxgiDevice;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> m_mfDeviceManager;
    UINT m_mfResetToken = 0;
};

} // namespace obslite
