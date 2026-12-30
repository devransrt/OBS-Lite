#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace obslite {

/// Manages the Win32 PerMonitorV2 DPI-aware dark window, DXGI SwapChain,
/// Dear ImGui Win32/DX11 lifecycle, smart reactive frame pacing, and offscreen WIC PNG rendering.
class Win32Shell {
public:
    Win32Shell() = default;
    ~Win32Shell();

    Win32Shell(const Win32Shell&) = delete;
    Win32Shell& operator=(const Win32Shell&) = delete;

    bool Create(
        HINSTANCE hInst,
        ID3D11Device* d3dDevice,
        ID3D11DeviceContext* d3dContext,
        int clientW,
        int clientH,
        bool headlessHidden,
        const std::function<void()>& onInitThemeAndFonts,
        std::string& outError);

    void Destroy();

    HWND GetHwnd() const { return m_hwnd; }
    HICON GetAppIcon() const { return m_appIcon; }

    void SetCallbacks(
        std::function<bool()> onCanClose,
        std::function<bool(UINT, WPARAM, LPARAM)> onExtraMsg);
    void SetContextLockCallback(std::function<std::unique_lock<std::recursive_mutex>()> lockFn);

    void ShowAndFocus();
    void HideToTray();
    void SetDarkTitleBar(bool dark);
    bool IsMinimized() const;
    bool IsVisible() const;

    void BeginImGuiFrame();
    void RenderAndPresent(
        bool previewActive,
        bool isRecording,
        float clearR = 0.114f,
        float clearG = 0.122f,
        float clearB = 0.149f);

    /// Pumps Win32 messages. Returns false once WM_QUIT is received (outQuit = true).
    bool PumpMessages(bool& outQuit, bool lowPowerWait = false, uint32_t maxWaitMs = 15);

    /// Renders ImGui drawUiFn offscreen at (width x height) and saves PNG via WIC.
    bool RenderOffscreenToPng(
        uint32_t width,
        uint32_t height,
        const std::wstring& pngPath,
        const std::function<void()>& drawUiFn,
        std::string& outError);

private:
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool CreateSwapChainAndRtv(int clientW, int clientH, std::string& outError);
    bool CreateMainRenderTarget();
    void ResizeSwapChain(UINT width, UINT height);
    void WaitWithInputWake(uint32_t waitMs) const;

    HINSTANCE m_hInst = nullptr;
    HWND m_hwnd = nullptr;
    HICON m_appIcon = nullptr;
    HICON m_smallIcon = nullptr;
    HBRUSH m_bgBrush = nullptr;
    bool m_classRegistered = false;
    bool m_imguiInitialized = false;
    bool m_minimized = false;
    bool m_isFlipModel = false;

    Microsoft::WRL::ComPtr<ID3D11Device> m_d3dDevice;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_d3dContext;
    Microsoft::WRL::ComPtr<IDXGISwapChain> m_swapChain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_mainRtv;

    std::function<bool()> m_onCanClose;
    std::function<bool(UINT, WPARAM, LPARAM)> m_onExtraMsg;
    std::function<std::unique_lock<std::recursive_mutex>()> m_lockCtxFn;

    uint64_t m_lastInputTickMs = 0;
    std::chrono::steady_clock::time_point m_lastPresentTime{};
    float m_smoothWheelV = 0.0f;
    float m_smoothWheelH = 0.0f;
};

} // namespace obslite
