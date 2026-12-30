#include <windows.h>
#include <unknwn.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <Windows.Graphics.Capture.Interop.h>
#include <Windows.Graphics.DirectX.Direct3D11.Interop.h>
#include <dwmapi.h>
#include <wrl/client.h>

#include "capture/wgc_capture.h"
#include "capture/d3d11_context.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cwctype>
#include <mutex>

namespace obslite {

namespace {

std::string FormatHrError(const char* prefix, HRESULT hr) {
    char buf[256]{};
    std::snprintf(buf, sizeof(buf), "%s (HRESULT=0x%08lX)", prefix, static_cast<unsigned long>(hr));
    return std::string(buf);
}

std::string WideToUtf8(const winrt::hstring& wstr) {
    if (wstr.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string result(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), result.data(), needed, nullptr, nullptr);
    return result;
}

std::wstring ToLowerCopy(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& ch : out) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return out;
}

bool EnsureWinRtApartment(std::string& outError) {
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        return true;
    } catch (const winrt::hresult_error& e) {
        if (e.code() == RPC_E_CHANGED_MODE) {
            // Thread is already initialized as STA (e.g. UI thread); WinRT calls still succeed.
            return true;
        }
        outError = FormatHrError("Failed to initialize WinRT apartment", e.code());
        return false;
    } catch (const std::exception& e) {
        outError = e.what();
        return false;
    } catch (...) {
        outError = "Unknown exception in winrt::init_apartment.";
        return false;
    }
}

int64_t QueryQpcNow() {
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    return qpc.QuadPart;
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

struct EnumWindowsCtx {
    uintptr_t excludeHwnd = 0;
    std::vector<WindowInfo>* outList = nullptr;
};

BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumWindowsCtx*>(lParam);
    if (!ctx || !ctx->outList || !hwnd) {
        return TRUE;
    }

    if (reinterpret_cast<uintptr_t>(hwnd) == ctx->excludeHwnd) {
        return TRUE;
    }

    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return TRUE;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0) {
        return TRUE;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    const int titleLen = GetWindowTextLengthW(hwnd);
    if (titleLen <= 0) {
        return TRUE;
    }

    std::wstring title(static_cast<size_t>(titleLen) + 1, L'\0');
    const int copied = GetWindowTextW(hwnd, title.data(), titleLen + 1);
    if (copied <= 0) {
        return TRUE;
    }
    title.resize(static_cast<size_t>(copied));

    RECT rc{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
        if (!GetWindowRect(hwnd, &rc)) {
            return TRUE;
        }
    }
    const int width = static_cast<int>(rc.right - rc.left);
    const int height = static_cast<int>(rc.bottom - rc.top);
    if (width <= 0 || height <= 0) {
        return TRUE;
    }

    std::wstring procName;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != 0) {
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hProc) {
            wchar_t pathBuf[MAX_PATH * 2]{};
            DWORD pathLen = static_cast<DWORD>(std::size(pathBuf));
            if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &pathLen) && pathLen > 0) {
                std::wstring fullPath(pathBuf, pathLen);
                const size_t slashPos = fullPath.find_last_of(L"\\/");
                procName = (slashPos != std::wstring::npos) ? fullPath.substr(slashPos + 1) : fullPath;
            }
            CloseHandle(hProc);
        }
    }

    WindowInfo info;
    info.hwnd = reinterpret_cast<uintptr_t>(hwnd);
    info.title = std::move(title);
    info.processName = std::move(procName);
    info.width = width;
    info.height = height;
    ctx->outList->push_back(std::move(info));

    return TRUE;
}

HWND FindTargetWindow(const AppConfig& cfg) {
    if (cfg.targetHwnd != 0) {
        HWND hwnd = reinterpret_cast<HWND>(cfg.targetHwnd);
        if (IsWindow(hwnd)) {
            return hwnd;
        }
    }

    if (cfg.targetWindowTitle.empty()) {
        return nullptr;
    }

    const auto windows = WgcCapture::EnumCapturableWindows(0);
    const std::wstring needle = ToLowerCopy(cfg.targetWindowTitle);

    for (const auto& w : windows) {
        if (ToLowerCopy(w.title) == needle) {
            return reinterpret_cast<HWND>(w.hwnd);
        }
    }
    for (const auto& w : windows) {
        if (ToLowerCopy(w.title).find(needle) != std::wstring::npos ||
            ToLowerCopy(w.processName).find(needle) != std::wstring::npos) {
            return reinterpret_cast<HWND>(w.hwnd);
        }
    }
    return nullptr;
}

} // namespace

struct WgcCapture::Impl {
    D3D11Context* ctx = nullptr;

    std::atomic<bool> shuttingDown{false};
    std::atomic<bool> captureCursor{true};
    std::atomic<uint32_t> width{0};
    std::atomic<uint32_t> height{0};

    // Never acquire frameMutex and winrtMutex simultaneously to guarantee deadlock freedom.
    std::mutex winrtMutex;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice winrtDevice{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem item{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool framePool{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session{nullptr};
    winrt::Windows::Graphics::SizeInt32 poolSize{0, 0};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::FrameArrived_revoker frameArrivedRevoker;
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem::Closed_revoker closedRevoker;

    std::mutex frameMutex;
    std::condition_variable frameCv;
    bool initialized = false;
    uint64_t frameSeq = 0;
    uint64_t lastReturnedSeq = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> gpuTexture;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> pinnedFrameTexture;
    uint32_t texWidth = 0;
    uint32_t texHeight = 0;

    bool CreateOrResizeGpuTextureLocked(uint32_t w, uint32_t h, bool clearBlack) {
        if (!ctx || !ctx->GetDevice() || w == 0 || h == 0) {
            return false;
        }
        if (gpuTexture && texWidth == w && texHeight == h) {
            return true;
        }

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc = {1, 0};
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.CPUAccessFlags = 0;
        desc.MiscFlags = 0;

        Microsoft::WRL::ComPtr<ID3D11Texture2D> newTex;
        if (FAILED(ctx->GetDevice()->CreateTexture2D(&desc, nullptr, &newTex)) || !newTex) {
            return false;
        }

        if (clearBlack) {
            auto passLock = ctx->LockContext();
            ClearTextureToBlack(ctx->GetDevice(), ctx->GetContext(), newTex.Get());
        }

        gpuTexture = std::move(newTex);
        texWidth = w;
        texHeight = h;
        width.store(w, std::memory_order_relaxed);
        height.store(h, std::memory_order_relaxed);
        return true;
    }

    void OnFrameArrived(winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const& sender) {
        if (shuttingDown.load(std::memory_order_acquire)) {
            return;
        }

        try {
            auto frame = sender.TryGetNextFrame();
            if (!frame) {
                return;
            }

            winrt::Windows::Graphics::SizeInt32 contentSize{};
            Microsoft::WRL::ComPtr<ID3D11Texture2D> srcTex;
            try {
                contentSize = frame.ContentSize();
                auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                if (FAILED(access->GetInterface(IID_PPV_ARGS(&srcTex))) || !srcTex) {
                    frame.Close();
                    return;
                }
            } catch (...) {
                try { frame.Close(); } catch (...) {}
                return;
            }

            D3D11_TEXTURE2D_DESC srcDesc{};
            srcTex->GetDesc(&srcDesc);

            const uint32_t targetW = (contentSize.Width > 0)
                ? (std::min)(static_cast<uint32_t>(contentSize.Width), srcDesc.Width)
                : srcDesc.Width;
            const uint32_t targetH = (contentSize.Height > 0)
                ? (std::min)(static_cast<uint32_t>(contentSize.Height), srcDesc.Height)
                : srcDesc.Height;

            if (targetW > 0 && targetH > 0) {
                std::lock_guard<std::mutex> lock(frameMutex);
                if (!shuttingDown.load(std::memory_order_acquire) &&
                    CreateOrResizeGpuTextureLocked(targetW, targetH, false)) {
                    D3D11_BOX srcBox{};
                    srcBox.left = 0;
                    srcBox.top = 0;
                    srcBox.front = 0;
                    srcBox.right = targetW;
                    srcBox.bottom = targetH;
                    srcBox.back = 1;
                    {
                        auto passLock = ctx->LockContext();
                        ctx->GetContext()->CopySubresourceRegion(
                            gpuTexture.Get(), 0, 0, 0, 0, srcTex.Get(), 0, &srcBox);
                    }
                    ++frameSeq;
                }
            }

            frameCv.notify_all();
            try { frame.Close(); } catch (...) {}

            if (contentSize.Width > 0 && contentSize.Height > 0 &&
                !shuttingDown.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> winrtLock(winrtMutex);
                if (!shuttingDown.load(std::memory_order_acquire) && framePool && winrtDevice &&
                    (contentSize.Width != poolSize.Width || contentSize.Height != poolSize.Height)) {
                    poolSize = contentSize;
                    framePool.Recreate(
                        winrtDevice,
                        winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                        2,
                        poolSize);
                }
            }
        } catch (...) {
            // Never allow unhandled WinRT exceptions inside callback threads.
        }
    }

    void OnClosed() {
        frameCv.notify_all();
    }
};

std::vector<WindowInfo> WgcCapture::EnumCapturableWindows(uintptr_t excludeHwnd) {
    std::vector<WindowInfo> windows;
    EnumWindowsCtx ctx{excludeHwnd, &windows};
    EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(&ctx));
    return windows;
}

WgcCapture::WgcCapture(D3D11Context* ctx)
    : m_ctx(ctx) {
}

WgcCapture::~WgcCapture() {
    Shutdown();
}

bool WgcCapture::Initialize(const AppConfig& cfg, std::string& outError) {
    Shutdown();
    outError.clear();

    if (!m_ctx || !m_ctx->GetDevice() || !m_ctx->GetContext() || !m_ctx->GetDXGIDevice()) {
        outError = "D3D11Context is not initialized.";
        return false;
    }

    if (!EnsureWinRtApartment(outError)) {
        return false;
    }

    try {
        if (!winrt::Windows::Graphics::Capture::GraphicsCaptureSession::IsSupported()) {
            outError = "Windows Graphics Capture is not supported on this OS version.";
            return false;
        }
    } catch (const winrt::hresult_error& e) {
        outError = FormatHrError("GraphicsCaptureSession::IsSupported failed", e.code());
        return false;
    } catch (...) {
        outError = "GraphicsCaptureSession::IsSupported threw an unknown exception.";
        return false;
    }

    HWND targetHwnd = FindTargetWindow(cfg);
    if (!targetHwnd || !IsWindow(targetHwnd)) {
        outError = "Target window for WGC capture was not found.";
        return false;
    }

    auto impl = std::make_shared<Impl>();
    impl->ctx = m_ctx;
    impl->captureCursor.store(cfg.captureCursor, std::memory_order_relaxed);

    try {
        winrt::com_ptr<::IInspectable> inspectableDevice;
        HRESULT hr = CreateDirect3D11DeviceFromDXGIDevice(m_ctx->GetDXGIDevice(), inspectableDevice.put());
        if (FAILED(hr) || !inspectableDevice) {
            outError = FormatHrError("CreateDirect3D11DeviceFromDXGIDevice failed", hr);
            return false;
        }
        impl->winrtDevice = inspectableDevice.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();

        auto interop = winrt::get_activation_factory<
            winrt::Windows::Graphics::Capture::GraphicsCaptureItem,
            IGraphicsCaptureItemInterop>();

        winrt::Windows::Graphics::Capture::GraphicsCaptureItem item{nullptr};
        hr = interop->CreateForWindow(
            targetHwnd,
            winrt::guid_of<winrt::Windows::Graphics::Capture::GraphicsCaptureItem>(),
            winrt::put_abi(item));
        if (FAILED(hr) || !item) {
            outError = FormatHrError("IGraphicsCaptureItemInterop::CreateForWindow failed", hr);
            return false;
        }
        impl->item = item;

        auto itemSize = item.Size();
        if (itemSize.Width <= 0 || itemSize.Height <= 0) {
            RECT rc{};
            if (GetClientRect(targetHwnd, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
                itemSize.Width = rc.right - rc.left;
                itemSize.Height = rc.bottom - rc.top;
            } else {
                outError = "Target window has zero capture dimensions (may be minimized).";
                return false;
            }
        }

        {
            std::lock_guard<std::mutex> lock(impl->frameMutex);
            if (!impl->CreateOrResizeGpuTextureLocked(
                    static_cast<uint32_t>(itemSize.Width),
                    static_cast<uint32_t>(itemSize.Height),
                    true)) {
                outError = "Failed to create initial WGC GPU texture.";
                return false;
            }
            impl->initialized = true;
        }

        impl->poolSize = itemSize;
        impl->framePool = winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
            impl->winrtDevice,
            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
            2,
            impl->poolSize);

        std::weak_ptr<Impl> weakImpl = impl;
        impl->frameArrivedRevoker = impl->framePool.FrameArrived(
            winrt::auto_revoke,
            [weakImpl](winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const& sender,
                       winrt::Windows::Foundation::IInspectable const&) {
                if (auto locked = weakImpl.lock()) {
                    locked->OnFrameArrived(sender);
                }
            });

        impl->closedRevoker = impl->item.Closed(
            winrt::auto_revoke,
            [weakImpl](winrt::Windows::Graphics::Capture::GraphicsCaptureItem const&,
                       winrt::Windows::Foundation::IInspectable const&) {
                if (auto locked = weakImpl.lock()) {
                    locked->OnClosed();
                }
            });

        impl->session = impl->framePool.CreateCaptureSession(impl->item);

        // Windows 10 Build 19045 safety guards: avoid throwing on newer OS properties.
        if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) {
            try {
                impl->session.IsCursorCaptureEnabled(impl->captureCursor.load(std::memory_order_relaxed));
            } catch (...) {
            }
        }

        if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired")) {
            try {
                impl->session.IsBorderRequired(false);
            } catch (...) {
            }
        }

        impl->session.StartCapture();
        m_impl = std::move(impl);
        return true;
    } catch (const winrt::hresult_error& e) {
        outError = FormatHrError("WGC initialization failed", e.code()) + " - " + WideToUtf8(e.message());
    } catch (const std::exception& e) {
        outError = e.what();
    } catch (...) {
        outError = "Unknown error initializing WGC capture.";
    }

    // Ensure partial WinRT resources are torn down cleanly on failure.
    if (impl) {
        impl->shuttingDown.store(true, std::memory_order_release);
        impl->frameArrivedRevoker.revoke();
        impl->closedRevoker.revoke();
        try {
            if (impl->session) {
                impl->session.Close();
            }
        } catch (...) {
        }
        try {
            if (impl->framePool) {
                impl->framePool.Close();
            }
        } catch (...) {
        }
    }
    return false;
}

void WgcCapture::Shutdown() {
    auto impl = std::move(m_impl);
    if (!impl) {
        return;
    }

    impl->shuttingDown.store(true, std::memory_order_release);
    impl->frameCv.notify_all();

    try {
        impl->frameArrivedRevoker.revoke();
    } catch (...) {
    }
    try {
        impl->closedRevoker.revoke();
    } catch (...) {
    }

    {
        std::lock_guard<std::mutex> winrtLock(impl->winrtMutex);
        try {
            if (impl->session) {
                impl->session.Close();
                impl->session = nullptr;
            }
        } catch (...) {
            impl->session = nullptr;
        }
        try {
            if (impl->framePool) {
                impl->framePool.Close();
                impl->framePool = nullptr;
            }
        } catch (...) {
            impl->framePool = nullptr;
        }
        impl->item = nullptr;
        impl->winrtDevice = nullptr;
    }

    {
        std::lock_guard<std::mutex> frameLock(impl->frameMutex);
        impl->initialized = false;
        impl->pinnedFrameTexture.Reset();
        impl->gpuTexture.Reset();
        impl->texWidth = 0;
        impl->texHeight = 0;
    }

    impl->width.store(0, std::memory_order_relaxed);
    impl->height.store(0, std::memory_order_relaxed);
}

bool WgcCapture::AcquireNextFrame(uint32_t timeoutMs, CapturedFrame& outFrame) {
    outFrame = CapturedFrame{};
    auto impl = m_impl;
    if (!impl) {
        return false;
    }

    std::unique_lock<std::mutex> lock(impl->frameMutex);
    if (!impl->initialized || impl->shuttingDown.load(std::memory_order_acquire)) {
        return false;
    }

    if (impl->frameSeq == impl->lastReturnedSeq && timeoutMs > 0) {
        impl->frameCv.wait_for(
            lock,
            std::chrono::milliseconds(timeoutMs),
            [&]() {
                return impl->frameSeq != impl->lastReturnedSeq ||
                       impl->shuttingDown.load(std::memory_order_acquire);
            });
    }

    if (impl->shuttingDown.load(std::memory_order_acquire)) {
        return false;
    }

    const bool timedOut = (impl->frameSeq == impl->lastReturnedSeq);
    impl->lastReturnedSeq = impl->frameSeq;
    impl->pinnedFrameTexture = impl->gpuTexture;

    outFrame.texture = impl->pinnedFrameTexture.Get();
    outFrame.width = impl->texWidth;
    outFrame.height = impl->texHeight;
    outFrame.qpcTimestamp = QueryQpcNow();
    outFrame.timedOut = timedOut;
    outFrame.unchanged = timedOut;
    return outFrame.texture != nullptr;
}

void WgcCapture::ReleaseFrame() {
    auto impl = m_impl;
    if (!impl) {
        return;
    }
    std::lock_guard<std::mutex> lock(impl->frameMutex);
    impl->pinnedFrameTexture.Reset();
}

void WgcCapture::SetCaptureCursor(bool enabled) {
    auto impl = m_impl;
    if (!impl) {
        return;
    }

    impl->captureCursor.store(enabled, std::memory_order_relaxed);

    std::lock_guard<std::mutex> winrtLock(impl->winrtMutex);
    if (impl->shuttingDown.load(std::memory_order_acquire) || !impl->session) {
        return;
    }

    try {
        if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) {
            impl->session.IsCursorCaptureEnabled(enabled);
        }
    } catch (...) {
    }
}

uint32_t WgcCapture::GetWidth() const {
    auto impl = m_impl;
    return impl ? impl->width.load(std::memory_order_relaxed) : 0;
}

uint32_t WgcCapture::GetHeight() const {
    auto impl = m_impl;
    return impl ? impl->height.load(std::memory_order_relaxed) : 0;
}

} // namespace obslite
