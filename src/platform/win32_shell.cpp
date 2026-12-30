#include "platform/win32_shell.h"
#include "ui/obs_theme.h"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <dwmapi.h>
#include <wincodec.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "windowscodecs.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace obslite {

namespace {

constexpr wchar_t kWindowClassName[] = L"OBSLiteMainWindowClass";
constexpr int kAppIconResourceId = 101; // IDI_APPICON in resources/app.rc
constexpr DWORD kDwmAttrImmersiveDarkMode = 20;
constexpr DWORD kDwmAttrImmersiveDarkModeFallback = 19;

std::string FormatHr(const char* prefix, HRESULT hr) {
    char buf[128]{};
    std::snprintf(buf, sizeof(buf), "%s (HRESULT=0x%08X)", prefix, static_cast<unsigned int>(hr));
    return std::string(buf);
}

void EnablePerMonitorV2Dpi() {
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        auto fn = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            ::GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn && fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            return;
        }
    }
    ::ImGui_ImplWin32_EnableDpiAwareness();
}

void EnableDarkTitlebar(HWND hwnd, BOOL useDark) {
    if (!hwnd) return;
    HRESULT hr = ::DwmSetWindowAttribute(hwnd, kDwmAttrImmersiveDarkMode, &useDark, sizeof(useDark));
    if (FAILED(hr)) {
        ::DwmSetWindowAttribute(hwnd, kDwmAttrImmersiveDarkModeFallback, &useDark, sizeof(useDark));
    }
}

UINT QueryWindowDpi(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        auto fn = reinterpret_cast<GetDpiForWindowFn>(::GetProcAddress(user32, "GetDpiForWindow"));
        if (fn && hwnd) {
            const UINT dpi = fn(hwnd);
            if (dpi > 0) return dpi;
        }
    }
    return 96;
}

void AdjustClientRectForStyle(RECT& rc, DWORD style, DWORD exStyle, UINT dpi) {
    using AdjustWindowRectExForDpiFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        auto fn = reinterpret_cast<AdjustWindowRectExForDpiFn>(
            ::GetProcAddress(user32, "AdjustWindowRectExForDpi"));
        if (fn && fn(&rc, style, FALSE, exStyle, dpi)) {
            return;
        }
    }
    ::AdjustWindowRectEx(&rc, style, FALSE, exStyle);
}

class ComScope {
public:
    ComScope() {
        m_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        m_shouldUninit = (m_hr == S_OK || m_hr == S_FALSE);
    }

    ~ComScope() {
        if (m_shouldUninit) {
            ::CoUninitialize();
        }
    }

    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

    bool IsUsable() const {
        return SUCCEEDED(m_hr) || m_hr == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT m_hr = E_FAIL;
    bool m_shouldUninit = false;
};

struct MappedTextureUnmapGuard {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Resource* res = nullptr;
    bool mapped = false;

    ~MappedTextureUnmapGuard() {
        if (mapped && ctx && res) {
            ctx->Unmap(res, 0);
        }
    }
};

} // namespace

Win32Shell::~Win32Shell() {
    Destroy();
}

bool Win32Shell::Create(
    HINSTANCE hInst,
    ID3D11Device* d3dDevice,
    ID3D11DeviceContext* d3dContext,
    int clientW,
    int clientH,
    bool headlessHidden,
    const std::function<void()>& onInitThemeAndFonts,
    std::string& outError) {

    Destroy();
    outError.clear();

    if (!d3dDevice || !d3dContext) {
        outError = "D3D11 device veya context gecersiz.";
        return false;
    }
    if (clientW <= 0) clientW = 1160;
    if (clientH <= 0) clientH = 740;

    m_hInst = hInst ? hInst : ::GetModuleHandleW(nullptr);
    m_d3dDevice = d3dDevice;
    m_d3dContext = d3dContext;
    m_lastInputTickMs = ::GetTickCount64();
    m_lastPresentTime = std::chrono::steady_clock::now();

    EnablePerMonitorV2Dpi();

    m_appIcon = static_cast<HICON>(::LoadImageW(
        m_hInst, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON), LR_SHARED));
    m_smallIcon = static_cast<HICON>(::LoadImageW(
        m_hInst, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    if (!m_appIcon) {
        m_appIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
    }
    if (!m_smallIcon) {
        m_smallIcon = m_appIcon;
    }

    m_bgBrush = ::CreateSolidBrush(RGB(29, 31, 38));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &Win32Shell::StaticWndProc;
    wc.hInstance = m_hInst;
    wc.hIcon = m_appIcon;
    wc.hIconSm = m_smallIcon;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = m_bgBrush;
    wc.lpszClassName = kWindowClassName;

    if (!::RegisterClassExW(&wc)) {
        const DWORD err = ::GetLastError();
        if (err != ERROR_CLASS_ALREADY_EXISTS) {
            outError = "Pencere sinifi kaydedilemedi (Win32 error=" + std::to_string(err) + ").";
            Destroy();
            return false;
        }
    }
    m_classRegistered = true;

    const DWORD style = WS_OVERLAPPEDWINDOW;
    const DWORD exStyle = WS_EX_APPWINDOW;

    RECT wr{ 0, 0, clientW, clientH };
    AdjustClientRectForStyle(wr, style, exStyle, 96);
    const int winW = wr.right - wr.left;
    const int winH = wr.bottom - wr.top;

    RECT workArea{ 0, 0, 1920, 1080 };
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int x = (std::max)(static_cast<int>(workArea.left),
        static_cast<int>(workArea.left + ((workArea.right - workArea.left) - winW) / 2));
    const int y = (std::max)(static_cast<int>(workArea.top),
        static_cast<int>(workArea.top + ((workArea.bottom - workArea.top) - winH) / 2));

    m_hwnd = ::CreateWindowExW(
        exStyle,
        kWindowClassName,
        L"OBS-Lite",
        style,
        x, y, winW, winH,
        nullptr,
        nullptr,
        m_hInst,
        this);

    if (!m_hwnd) {
        outError = "Ana pencere olusturulamadi (Win32 error=" + std::to_string(::GetLastError()) + ").";
        Destroy();
        return false;
    }

    EnableDarkTitlebar(m_hwnd, TRUE);

    // Re-adjust client dimensions using the window's actual monitor DPI if different from 96.
    const UINT actualDpi = QueryWindowDpi(m_hwnd);
    if (actualDpi != 96) {
        const int scaledW = ::MulDiv(clientW, static_cast<int>(actualDpi), 96);
        const int scaledH = ::MulDiv(clientH, static_cast<int>(actualDpi), 96);
        RECT dpiRect{ 0, 0, scaledW, scaledH };
        AdjustClientRectForStyle(dpiRect, style, exStyle, actualDpi);
        const int adjW = (std::min)(static_cast<int>(dpiRect.right - dpiRect.left),
            static_cast<int>(workArea.right - workArea.left));
        const int adjH = (std::min)(static_cast<int>(dpiRect.bottom - dpiRect.top),
            static_cast<int>(workArea.bottom - workArea.top));
        const int adjX = (std::max)(static_cast<int>(workArea.left),
            static_cast<int>(workArea.left + ((workArea.right - workArea.left) - adjW) / 2));
        const int adjY = (std::max)(static_cast<int>(workArea.top),
            static_cast<int>(workArea.top + ((workArea.bottom - workArea.top) - adjH) / 2));
        ::SetWindowPos(m_hwnd, nullptr, adjX, adjY, adjW, adjH, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    RECT actualClient{};
    ::GetClientRect(m_hwnd, &actualClient);
    const int swW = (std::max)(1, static_cast<int>(actualClient.right - actualClient.left));
    const int swH = (std::max)(1, static_cast<int>(actualClient.bottom - actualClient.top));

    if (!CreateSwapChainAndRtv(swW, swH, outError)) {
        Destroy();
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    if (!::ImGui_ImplWin32_Init(m_hwnd)) {
        outError = "ImGui_ImplWin32_Init basarisiz.";
        ImGui::DestroyContext();
        Destroy();
        return false;
    }

    if (!::ImGui_ImplDX11_Init(m_d3dDevice.Get(), m_d3dContext.Get())) {
        outError = "ImGui_ImplDX11_Init basarisiz.";
        ::ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        Destroy();
        return false;
    }

    m_imguiInitialized = true;

    if (onInitThemeAndFonts) {
        onInitThemeAndFonts();
    }

    if (!headlessHidden) {
        ::ShowWindow(m_hwnd, SW_SHOWDEFAULT);
        ::UpdateWindow(m_hwnd);
    }

    return true;
}

void Win32Shell::Destroy() {
    if (m_d3dContext) {
        m_d3dContext->OMSetRenderTargets(0, nullptr, nullptr);
    }

    if (m_imguiInitialized) {
        ::ImGui_ImplDX11_Shutdown();
        ::ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        m_imguiInitialized = false;
    }

    m_mainRtv.Reset();
    m_swapChain.Reset();
    m_d3dContext.Reset();
    m_d3dDevice.Reset();

    if (m_hwnd) {
        ::DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }

    if (m_classRegistered && m_hInst) {
        ::UnregisterClassW(kWindowClassName, m_hInst);
        m_classRegistered = false;
    }

    if (m_bgBrush) {
        ::DeleteObject(m_bgBrush);
        m_bgBrush = nullptr;
    }

    m_appIcon = nullptr;
    m_smallIcon = nullptr;
    m_hInst = nullptr;
    m_onCanClose = nullptr;
    m_onExtraMsg = nullptr;
    m_minimized = false;
}

void Win32Shell::SetCallbacks(
    std::function<bool()> onCanClose,
    std::function<bool(UINT, WPARAM, LPARAM)> onExtraMsg) {
    m_onCanClose = std::move(onCanClose);
    m_onExtraMsg = std::move(onExtraMsg);
}

void Win32Shell::SetContextLockCallback(std::function<std::unique_lock<std::recursive_mutex>()> lockFn) {
    m_lockCtxFn = std::move(lockFn);
}

void Win32Shell::ShowAndFocus() {
    if (!m_hwnd) return;
    if (::IsIconic(m_hwnd)) {
        ::ShowWindow(m_hwnd, SW_RESTORE);
    } else {
        ::ShowWindow(m_hwnd, SW_SHOW);
    }
    ::SetForegroundWindow(m_hwnd);
    ::SetFocus(m_hwnd);
    m_lastInputTickMs = ::GetTickCount64();
}

void Win32Shell::HideToTray() {
    if (!m_hwnd) return;
    ::ShowWindow(m_hwnd, SW_HIDE);
}

void Win32Shell::SetDarkTitleBar(bool dark) {
    if (!m_hwnd) return;
    EnableDarkTitlebar(m_hwnd, dark ? TRUE : FALSE);
    if (::IsWindowVisible(m_hwnd)) {
        ::SetWindowPos(
            m_hwnd,
            nullptr,
            0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
}

bool Win32Shell::IsMinimized() const {
    return m_hwnd != nullptr && (m_minimized || ::IsIconic(m_hwnd) != FALSE);
}

bool Win32Shell::IsVisible() const {
    return m_hwnd != nullptr && ::IsWindowVisible(m_hwnd) != FALSE;
}

void Win32Shell::BeginImGuiFrame() {
    if (!m_imguiInitialized) return;
    ::ImGui_ImplDX11_NewFrame();
    ::ImGui_ImplWin32_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    if (io.DeltaTime <= 0.0f) {
        io.DeltaTime = 1.0f / 60.0f;
    }

    // Gentle damped smooth scrolling (~2.6x slower & silky smooth)
    m_smoothWheelV += io.MouseWheel * 0.38f;
    m_smoothWheelH += io.MouseWheelH * 0.38f;
    const float alpha = std::clamp(1.0f - std::exp(-io.DeltaTime * 20.0f), 0.14f, 1.0f);
    if (std::fabs(m_smoothWheelV) > 0.0015f) {
        io.MouseWheel = m_smoothWheelV * alpha;
        m_smoothWheelV -= io.MouseWheel;
        m_lastInputTickMs = ::GetTickCount64();
    } else {
        m_smoothWheelV = 0.0f;
        io.MouseWheel = 0.0f;
    }
    if (std::fabs(m_smoothWheelH) > 0.0015f) {
        io.MouseWheelH = m_smoothWheelH * alpha;
        m_smoothWheelH -= io.MouseWheelH;
        m_lastInputTickMs = ::GetTickCount64();
    } else {
        m_smoothWheelH = 0.0f;
        io.MouseWheelH = 0.0f;
    }

    ImGui::NewFrame();
}

void Win32Shell::RenderAndPresent(bool previewActive, bool isRecording, float clearR, float clearG, float clearB) {
    if (!m_imguiInitialized) return;

    ImGui::Render();

    if (IsMinimized() || !IsVisible() || !m_mainRtv || !m_swapChain || !m_d3dContext) {
        WaitWithInputWake(30);
        return;
    }

    RECT rc{};
    ::GetClientRect(m_hwnd, &rc);
    const float vpW = static_cast<float>((std::max)(1L, rc.right - rc.left));
    const float vpH = static_cast<float>((std::max)(1L, rc.bottom - rc.top));

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = vpW;
    vp.Height = vpH;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    {
        auto gpuLock = m_lockCtxFn ? m_lockCtxFn() : std::unique_lock<std::recursive_mutex>{};
        ID3D11RenderTargetView* rtv = m_mainRtv.Get();
        const float clearColor[4] = { clearR, clearG, clearB, 1.0f };
        m_d3dContext->OMSetRenderTargets(1, &rtv, nullptr);
        m_d3dContext->RSSetViewports(1, &vp);
        m_d3dContext->ClearRenderTargetView(rtv, clearColor);

        ::ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        m_swapChain->Present(0, 0);
    }

    // Smart reactive frame pacing without blocking GPU mutex on VSync:
    // - Recent user interaction or active widget: ~60 Hz (16 ms)
    // - Active live preview without active drag: ~30 Hz (33/34 ms)
    // - Idle static or recording with preview paused: ~10 Hz (100 ms, wakes instantly on OS input)
    const auto now = std::chrono::steady_clock::now();
    const uint64_t nowMs = ::GetTickCount64();
    const bool recentlyInteracted =
        (nowMs - m_lastInputTickMs) < 400 ||
        ImGui::IsAnyItemActive() ||
        std::fabs(m_smoothWheelV) > 0.0015f ||
        std::fabs(m_smoothWheelH) > 0.0015f;

    uint32_t targetFrameMs = 16;
    if (!recentlyInteracted) {
        if (previewActive) {
            targetFrameMs = isRecording ? 34 : 33;
        } else {
            targetFrameMs = 100;
        }
    }

    if (targetFrameMs > 0) {
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastPresentTime).count();
        if (elapsedMs < static_cast<long long>(targetFrameMs)) {
            const uint32_t waitMs = static_cast<uint32_t>(static_cast<long long>(targetFrameMs) - elapsedMs);
            WaitWithInputWake(waitMs);
        }
    }

    m_lastPresentTime = std::chrono::steady_clock::now();
}

bool Win32Shell::PumpMessages(bool& outQuit, bool lowPowerWait, uint32_t maxWaitMs) {
    outQuit = false;

    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            outQuit = true;
            return false;
        }
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    if (lowPowerWait && maxWaitMs > 0) {
        WaitWithInputWake(maxWaitMs);
        while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                outQuit = true;
                return false;
            }
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }

    return true;
}

bool Win32Shell::RenderOffscreenToPng(
    uint32_t width,
    uint32_t height,
    const std::wstring& pngPath,
    const std::function<void()>& drawUiFn,
    std::string& outError) {

    outError.clear();
    if (!m_imguiInitialized || !m_d3dDevice || !m_d3dContext) {
        outError = "Win32Shell veya D3D11 baslatilmamis.";
        return false;
    }
    if (width == 0 || height == 0 || pngPath.empty() || !drawUiFn) {
        outError = "RenderOffscreenToPng parametreleri gecersiz.";
        return false;
    }

    // Preserve current pipeline render target and viewport state
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> prevRtv;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> prevDsv;
    auto gpuLock = m_lockCtxFn ? m_lockCtxFn() : std::unique_lock<std::recursive_mutex>{};
    m_d3dContext->OMGetRenderTargets(1, &prevRtv, &prevDsv);

    UINT prevVpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT prevVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    m_d3dContext->RSGetViewports(&prevVpCount, prevVps);

    D3D11_TEXTURE2D_DESC rtDesc{};
    rtDesc.Width = width;
    rtDesc.Height = height;
    rtDesc.MipLevels = 1;
    rtDesc.ArraySize = 1;
    rtDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    rtDesc.SampleDesc.Count = 1;
    rtDesc.SampleDesc.Quality = 0;
    rtDesc.Usage = D3D11_USAGE_DEFAULT;
    rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> offscreenTex;
    HRESULT hr = m_d3dDevice->CreateTexture2D(&rtDesc, nullptr, &offscreenTex);
    if (FAILED(hr)) {
        outError = FormatHr("Offscreen render hedefi olusturulamadi", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> offscreenRtv;
    hr = m_d3dDevice->CreateRenderTargetView(offscreenTex.Get(), nullptr, &offscreenRtv);
    if (FAILED(hr)) {
        outError = FormatHr("Offscreen RTV olusturulamadi", hr);
        return false;
    }

    D3D11_TEXTURE2D_DESC stagingDesc = rtDesc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> stagingTex;
    hr = m_d3dDevice->CreateTexture2D(&stagingDesc, nullptr, &stagingTex);
    if (FAILED(hr)) {
        outError = FormatHr("Offscreen staging texture olusturulamadi", hr);
        return false;
    }

    D3D11_VIEWPORT offscreenVp{};
    offscreenVp.TopLeftX = 0.0f;
    offscreenVp.TopLeftY = 0.0f;
    offscreenVp.Width = static_cast<float>(width);
    offscreenVp.Height = static_cast<float>(height);
    offscreenVp.MinDepth = 0.0f;
    offscreenVp.MaxDepth = 1.0f;

    const float clearColor[4] = {
        ObsTheme::BgWindow.x,
        ObsTheme::BgWindow.y,
        ObsTheme::BgWindow.z,
        1.0f
    };

    // Run 3 frames so ImGui auto-sizing, modals, and tables settle cleanly, then render final frame
    for (int frameIdx = 0; frameIdx < 3; ++frameIdx) {
        ::ImGui_ImplDX11_NewFrame();
        ::ImGui_ImplWin32_NewFrame();

        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);

        ImGui::NewFrame();
        drawUiFn();
        ImGui::Render();

        if (frameIdx == 2) {
            ID3D11RenderTargetView* rtv = offscreenRtv.Get();
            m_d3dContext->OMSetRenderTargets(1, &rtv, nullptr);
            m_d3dContext->RSSetViewports(1, &offscreenVp);
            m_d3dContext->ClearRenderTargetView(rtv, clearColor);
            ::ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        }
    }

    m_d3dContext->CopyResource(stagingTex.Get(), offscreenTex.Get());

    // Restore pipeline state
    ID3D11RenderTargetView* restoreRtv = prevRtv.Get();
    m_d3dContext->OMSetRenderTargets(restoreRtv ? 1u : 0u, restoreRtv ? &restoreRtv : nullptr, prevDsv.Get());
    if (prevVpCount > 0) {
        m_d3dContext->RSSetViewports(prevVpCount, prevVps);
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = m_d3dContext->Map(stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr) || !mapped.pData) {
        outError = FormatHr("Staging texture map edilemedi", hr);
        return false;
    }

    MappedTextureUnmapGuard unmapGuard{ m_d3dContext.Get(), stagingTex.Get(), true };

    const std::filesystem::path outPath(pngPath);
    if (outPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(outPath.parent_path(), ec);
    }

    ComScope com;
    if (!com.IsUsable()) {
        outError = "COM WIC kodlamasi icin baslatilamadi.";
        return false;
    }

    Microsoft::WRL::ComPtr<IWICImagingFactory> wicFactory;
    hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
    if (FAILED(hr) || !wicFactory) {
        outError = FormatHr("IWICImagingFactory olusturulamadi", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<IWICStream> stream;
    hr = wicFactory->CreateStream(&stream);
    if (FAILED(hr)) {
        outError = FormatHr("WIC stream olusturulamadi", hr);
        return false;
    }

    hr = stream->InitializeFromFilename(pngPath.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) {
        outError = FormatHr("PNG dosyasi acilamadi", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    hr = wicFactory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (FAILED(hr)) {
        outError = FormatHr("WIC PNG encoder olusturulamadi", hr);
        return false;
    }

    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        outError = FormatHr("WIC PNG encoder baslatilamadi", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(&frame, nullptr);
    if (FAILED(hr)) {
        outError = FormatHr("WIC frame olusturulamadi", hr);
        return false;
    }

    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) {
        outError = FormatHr("WIC frame baslatilamadi", hr);
        return false;
    }

    hr = frame->SetSize(width, height);
    if (FAILED(hr)) {
        outError = FormatHr("WIC frame boyutlandirilamadi", hr);
        return false;
    }

    WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&pixelFormat);
    if (FAILED(hr)) {
        outError = FormatHr("WIC piksel formati ayarlanamadi", hr);
        return false;
    }

    if (IsEqualGUID(pixelFormat, GUID_WICPixelFormat32bppBGRA)) {
        hr = frame->WritePixels(
            height,
            mapped.RowPitch,
            mapped.RowPitch * height,
            static_cast<BYTE*>(mapped.pData));
    } else if (IsEqualGUID(pixelFormat, GUID_WICPixelFormat24bppBGR)) {
        const UINT dstStride = width * 3;
        std::vector<BYTE> bgrBuf(static_cast<size_t>(dstStride) * height);
        const BYTE* srcBase = static_cast<const BYTE*>(mapped.pData);
        for (uint32_t y = 0; y < height; ++y) {
            const BYTE* srcRow = srcBase + static_cast<size_t>(y) * mapped.RowPitch;
            BYTE* dstRow = bgrBuf.data() + static_cast<size_t>(y) * dstStride;
            for (uint32_t x = 0; x < width; ++x) {
                dstRow[x * 3 + 0] = srcRow[x * 4 + 0];
                dstRow[x * 3 + 1] = srcRow[x * 4 + 1];
                dstRow[x * 3 + 2] = srcRow[x * 4 + 2];
            }
        }
        hr = frame->WritePixels(height, dstStride, static_cast<UINT>(bgrBuf.size()), bgrBuf.data());
    } else {
        outError = "WIC PNG encoder desteklenmeyen piksel formati dondurdu.";
        return false;
    }

    if (FAILED(hr)) {
        outError = FormatHr("WIC PNG piksel yazimi basarisiz", hr);
        return false;
    }

    hr = frame->Commit();
    if (FAILED(hr)) {
        outError = FormatHr("WIC PNG frame commit basarisiz", hr);
        return false;
    }

    hr = encoder->Commit();
    if (FAILED(hr)) {
        outError = FormatHr("WIC PNG encoder commit basarisiz", hr);
        return false;
    }

    return true;
}

bool Win32Shell::CreateSwapChainAndRtv(int clientW, int clientH, std::string& outError) {
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    HRESULT hr = m_d3dDevice.As(&dxgiDevice);
    if (FAILED(hr) || !dxgiDevice) {
        outError = FormatHr("ID3D11Device -> IDXGIDevice sorgusu basarisiz", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    hr = dxgiDevice->GetAdapter(&adapter);
    if (FAILED(hr) || !adapter) {
        outError = FormatHr("IDXGIDevice::GetAdapter basarisiz", hr);
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIFactory2> factory2;
    HRESULT hrFactory2 = adapter->GetParent(IID_PPV_ARGS(&factory2));

    Microsoft::WRL::ComPtr<IDXGIFactory> factory;
    HRESULT hrFactory = adapter->GetParent(IID_PPV_ARGS(&factory));
    if (FAILED(hrFactory) || !factory) {
        outError = FormatHr("IDXGIAdapter::GetParent(IDXGIFactory) basarisiz", hrFactory);
        return false;
    }

    HRESULT hrFlip = E_NOINTERFACE;
    m_isFlipModel = false;

    if (SUCCEEDED(hrFactory2) && factory2) {
        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = static_cast<UINT>(clientW);
        scDesc.Height = static_cast<UINT>(clientH);
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.Stereo = FALSE;
        scDesc.SampleDesc.Count = 1;
        scDesc.SampleDesc.Quality = 0;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 3;
        scDesc.Scaling = DXGI_SCALING_STRETCH;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        scDesc.Flags = 0;

        Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain1;
        hrFlip = factory2->CreateSwapChainForHwnd(
            m_d3dDevice.Get(),
            m_hwnd,
            &scDesc,
            nullptr,
            nullptr,
            &swapChain1);
        if (SUCCEEDED(hrFlip) && swapChain1) {
            m_swapChain = swapChain1;
            m_isFlipModel = true;
        }
    }

    if (!m_swapChain) {
        DXGI_SWAP_CHAIN_DESC legacyDesc{};
        legacyDesc.BufferCount = 1;
        legacyDesc.BufferDesc.Width = static_cast<UINT>(clientW);
        legacyDesc.BufferDesc.Height = static_cast<UINT>(clientH);
        legacyDesc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        legacyDesc.BufferDesc.RefreshRate.Numerator = 60;
        legacyDesc.BufferDesc.RefreshRate.Denominator = 1;
        legacyDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        legacyDesc.OutputWindow = m_hwnd;
        legacyDesc.SampleDesc.Count = 1;
        legacyDesc.SampleDesc.Quality = 0;
        legacyDesc.Windowed = TRUE;
        legacyDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        legacyDesc.Flags = 0;

        const HRESULT hrLegacy = factory->CreateSwapChain(m_d3dDevice.Get(), &legacyDesc, &m_swapChain);
        if (FAILED(hrLegacy) || !m_swapChain) {
            outError = FormatHr("DXGI SwapChain olusturulamadi (FLIP_DISCARD", hrFlip)
                + "; " + FormatHr("DISCARD fallback", hrLegacy) + ")";
            return false;
        }
    }

    factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER);

    if (!CreateMainRenderTarget()) {
        outError = "SwapChain arka tampon RTV olusturulamadi.";
        return false;
    }

    return true;
}

bool Win32Shell::CreateMainRenderTarget() {
    if (!m_swapChain || !m_d3dDevice) return false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;
    HRESULT hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr) || !backBuffer) {
        return false;
    }

    hr = m_d3dDevice->CreateRenderTargetView(backBuffer.Get(), nullptr, &m_mainRtv);
    return SUCCEEDED(hr) && m_mainRtv != nullptr;
}

void Win32Shell::ResizeSwapChain(UINT width, UINT height) {
    if (!m_swapChain || !m_d3dContext || width == 0 || height == 0) return;

    auto gpuLock = m_lockCtxFn ? m_lockCtxFn() : std::unique_lock<std::recursive_mutex>{};
    m_d3dContext->OMSetRenderTargets(0, nullptr, nullptr);
    m_mainRtv.Reset();

    const HRESULT hr = m_swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (SUCCEEDED(hr)) {
        CreateMainRenderTarget();
    }
}

void Win32Shell::WaitWithInputWake(uint32_t waitMs) const {
    if (waitMs == 0) return;
    ::MsgWaitForMultipleObjectsEx(0, nullptr, waitMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}

LRESULT CALLBACK Win32Shell::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Win32Shell* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<Win32Shell*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Win32Shell*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->HandleWndProc(hwnd, msg, wParam, lParam);
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT Win32Shell::HandleWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_INPUT) {
        if (m_onExtraMsg && m_onExtraMsg(msg, wParam, lParam)) {
            m_lastInputTickMs = ::GetTickCount64();
        }
        return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
        (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
        msg == WM_SIZE ||
        msg == WM_ACTIVATE ||
        msg == WM_HOTKEY) {
        m_lastInputTickMs = ::GetTickCount64();
    }

    if (::ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
        return 1;
    }

    if (m_onExtraMsg && m_onExtraMsg(msg, wParam, lParam)) {
        return 0;
    }

    switch (msg) {
        case WM_SIZE:
            m_minimized = (wParam == SIZE_MINIMIZED);
            if (wParam != SIZE_MINIMIZED) {
                const UINT newW = LOWORD(lParam);
                const UINT newH = HIWORD(lParam);
                if (newW > 0 && newH > 0) {
                    ResizeSwapChain(newW, newH);
                }
            }
            return 0;

        case WM_DPICHANGED: {
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                ::SetWindowPos(
                    hwnd,
                    nullptr,
                    suggested->left,
                    suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (mmi) {
                const UINT dpi = QueryWindowDpi(hwnd);
                mmi->ptMinTrackSize.x = ::MulDiv(800, static_cast<int>(dpi), 96);
                mmi->ptMinTrackSize.y = ::MulDiv(520, static_cast<int>(dpi), 96);
            }
            return 0;
        }

        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0) == SC_KEYMENU) {
                return 0;
            }
            break;

        case WM_CLOSE:
            if (m_onCanClose && !m_onCanClose()) {
                return 0;
            }
            ::DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            m_hwnd = nullptr;
            ::PostQuitMessage(0);
            return 0;

        default:
            break;
    }

    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace obslite
