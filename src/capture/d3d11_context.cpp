#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mfapi.h>

#include "capture/d3d11_context.h"

#include <array>
#include <cstdio>

namespace obslite {

namespace {

std::string FormatHrError(const char* context, HRESULT hr) {
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "%s (HRESULT=0x%08lX)", context, static_cast<unsigned long>(hr));
    return std::string(buf);
}

Microsoft::WRL::ComPtr<IDXGIAdapter1> FindDisplayOwningAdapter() {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return nullptr;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter1> firstDisplayAdapter;
    for (UINT aIdx = 0;; ++aIdx) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(aIdx, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        if (!adapter) continue;

        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            continue;
        }

        for (UINT oIdx = 0;; ++oIdx) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(oIdx, &output) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (!output) continue;

            DXGI_OUTPUT_DESC outDesc{};
            if (SUCCEEDED(output->GetDesc(&outDesc)) && outDesc.AttachedToDesktop) {
                if (!firstDisplayAdapter) {
                    firstDisplayAdapter = adapter;
                }
                MONITORINFOEXW mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(outDesc.Monitor, &mi) && (mi.dwFlags & MONITORINFOF_PRIMARY)) {
                    return adapter;
                }
                if (outDesc.DesktopCoordinates.left == 0 && outDesc.DesktopCoordinates.top == 0) {
                    return adapter;
                }
            }
        }
    }
    return firstDisplayAdapter;
}

} // namespace

D3D11Context::~D3D11Context() {
    Shutdown();
}

bool D3D11Context::Initialize(std::string& outError) {
    Shutdown();
    outError.clear();

    constexpr std::array<D3D_FEATURE_LEVEL, 4> kFeatureLevels = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };

    const UINT flagsVideo = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    const UINT flagsBasic = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL actualLevel = D3D_FEATURE_LEVEL_11_0;

    auto tryCreate = [&](IDXGIAdapter* adapter, D3D_DRIVER_TYPE drvType, UINT flags) -> HRESULT {
        HRESULT hr = D3D11CreateDevice(
            adapter,
            drvType,
            nullptr,
            flags,
            kFeatureLevels.data(),
            static_cast<UINT>(kFeatureLevels.size()),
            D3D11_SDK_VERSION,
            &m_device,
            &actualLevel,
            &m_context);
        if (hr == E_INVALIDARG) {
            hr = D3D11CreateDevice(
                adapter,
                drvType,
                nullptr,
                flags,
                kFeatureLevels.data() + 1,
                static_cast<UINT>(kFeatureLevels.size() - 1),
                D3D11_SDK_VERSION,
                &m_device,
                &actualLevel,
                &m_context);
        }
        return hr;
    };

    Microsoft::WRL::ComPtr<IDXGIAdapter1> displayAdapter = FindDisplayOwningAdapter();
    HRESULT hr = E_FAIL;

    if (displayAdapter) {
        hr = tryCreate(displayAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, flagsVideo);
        if (FAILED(hr)) {
            hr = tryCreate(displayAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, flagsBasic);
        }
    }
    if (FAILED(hr)) {
        hr = tryCreate(nullptr, D3D_DRIVER_TYPE_HARDWARE, flagsVideo);
    }
    if (FAILED(hr)) {
        hr = tryCreate(nullptr, D3D_DRIVER_TYPE_HARDWARE, flagsBasic);
    }
    if (FAILED(hr)) {
        hr = tryCreate(nullptr, D3D_DRIVER_TYPE_WARP, flagsVideo);
    }
    if (FAILED(hr)) {
        hr = tryCreate(nullptr, D3D_DRIVER_TYPE_WARP, flagsBasic);
    }

    if (FAILED(hr) || !m_device || !m_context) {
        outError = FormatHrError("Failed to create D3D11 device", hr);
        Shutdown();
        return false;
    }

    // Critical for sharing the device/context across capture callbacks, scaler, ImGui, and Media Foundation.
    Microsoft::WRL::ComPtr<ID3D11Multithread> multithread;
    if (SUCCEEDED(m_device.As(&multithread)) && multithread) {
        multithread->SetMultithreadProtected(TRUE);
    }

    if (SUCCEEDED(m_device.As(&m_dxgiDevice)) && m_dxgiDevice) {
        // Lower recording device GPU priority so foreground 3D games keep scheduling priority.
        (void)m_dxgiDevice->SetGPUThreadPriority(-1);
    }

    if (SUCCEEDED(MFCreateDXGIDeviceManager(&m_mfResetToken, &m_mfDeviceManager)) && m_mfDeviceManager) {
        if (FAILED(m_mfDeviceManager->ResetDevice(m_device.Get(), m_mfResetToken))) {
            m_mfDeviceManager.Reset();
            m_mfResetToken = 0;
        }
    } else {
        m_mfDeviceManager.Reset();
        m_mfResetToken = 0;
    }

    return true;
}

void D3D11Context::Shutdown() {
    m_mfDeviceManager.Reset();
    m_mfResetToken = 0;
    m_dxgiDevice.Reset();
    if (m_context) {
        m_context->ClearState();
        m_context->Flush();
        m_context.Reset();
    }
    m_device.Reset();
}

} // namespace obslite
