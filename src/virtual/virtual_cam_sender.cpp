#include "virtual/virtual_cam_sender.h"
#include "virtual/vcam_shared_mem.h"
#include "capture/d3d11_context.h"

#include <windows.h>
#include <d3d11_4.h>
#include <shlobj.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#pragma comment(lib, "shell32.lib")

#ifndef IDR_VCAM_DLL
#define IDR_VCAM_DLL 201
#endif

namespace obslite {

namespace {

constexpr const wchar_t* kClsidKeySuffix = L"CLSID\\{E5A4C912-7B38-4D62-9F0E-6A4B8C2D1E55}\\InprocServer32";
constexpr const wchar_t* kCatKeySuffix   = L"CLSID\\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\{E5A4C912-7B38-4D62-9F0E-6A4B8C2D1E55}";

bool RegistryKeyExists(HKEY root, const wchar_t* subKey) {
    HKEY hKey = nullptr;
    if (::RegOpenKeyExW(root, subKey, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        ::RegCloseKey(hKey);
        return true;
    }
    return false;
}

bool RunProcessHidden(const std::wstring& exe, const std::wstring& args, DWORD& outExitCode) {
    outExitCode = 1;
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    ::WaitForSingleObject(pi.hProcess, 15000);
    ::GetExitCodeProcess(pi.hProcess, &outExitCode);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return true;
}

bool RunProcessElevated(const std::wstring& exe, const std::wstring& args, DWORD& outExitCode) {
    outExitCode = 1;
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exe.c_str();
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    if (!::ShellExecuteExW(&sei)) {
        return false;
    }
    if (sei.hProcess) {
        ::WaitForSingleObject(sei.hProcess, 20000);
        ::GetExitCodeProcess(sei.hProcess, &outExitCode);
        ::CloseHandle(sei.hProcess);
    }
    return true;
}

inline uint8_t ClampByteInt(int v) {
    return static_cast<uint8_t>((v < 0) ? 0 : ((v > 255) ? 255 : v));
}

void ConvertBgraRowsToYuy2(
    const uint8_t* srcBgra,
    UINT srcPitch,
    uint8_t* dstYuy2,
    uint32_t width,
    uint32_t height) {
    const size_t dstPitch = static_cast<size_t>(width) * 2u;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* s = srcBgra + static_cast<size_t>(y) * srcPitch;
        uint8_t* d = dstYuy2 + static_cast<size_t>(y) * dstPitch;
        for (uint32_t x = 0; x + 1 < width; x += 2) {
            const int b0 = s[0], g0 = s[1], r0 = s[2];
            const int b1 = s[4], g1 = s[5], r1 = s[6];
            s += 8;

            const int y0 = ((66 * r0 + 129 * g0 + 25 * b0 + 128) >> 8) + 16;
            const int y1 = ((66 * r1 + 129 * g1 + 25 * b1 + 128) >> 8) + 16;

            const int rAvg = (r0 + r1 + 1) >> 1;
            const int gAvg = (g0 + g1 + 1) >> 1;
            const int bAvg = (b0 + b1 + 1) >> 1;
            const int u = ((-38 * rAvg - 74 * gAvg + 112 * bAvg + 128) >> 8) + 128;
            const int v = ((112 * rAvg - 94 * gAvg - 18 * bAvg + 128) >> 8) + 128;

            d[0] = ClampByteInt(y0);
            d[1] = ClampByteInt(u);
            d[2] = ClampByteInt(y1);
            d[3] = ClampByteInt(v);
            d += 4;
        }
    }
}

} // namespace

VirtualCamSender::~VirtualCamSender() {
    Stop();
}

std::wstring VirtualCamSender::GetDllInstallPath() {
    std::filesystem::path base;
    PWSTR localApp = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &localApp)) && localApp) {
        base = std::filesystem::path(localApp);
        ::CoTaskMemFree(localApp);
    } else {
        wchar_t tmp[MAX_PATH]{};
        ::GetTempPathW(MAX_PATH, tmp);
        base = std::filesystem::path(tmp);
    }
    return (base / L"OBS-Lite" / L"vcam" / L"OBS-Lite-VCam.dll").wstring();
}

VCamRegStatus VirtualCamSender::QueryRegistrationStatus() {
    const std::wstring hklmClsid = std::wstring(L"SOFTWARE\\Classes\\") + kClsidKeySuffix;
    const std::wstring hklmCat   = std::wstring(L"SOFTWARE\\Classes\\") + kCatKeySuffix;
    if (RegistryKeyExists(HKEY_LOCAL_MACHINE, hklmClsid.c_str()) &&
        RegistryKeyExists(HKEY_LOCAL_MACHINE, hklmCat.c_str())) {
        return VCamRegStatus::SystemRegistered;
    }

    const std::wstring hkcuClsid = std::wstring(L"Software\\Classes\\") + kClsidKeySuffix;
    const std::wstring hkcuCat   = std::wstring(L"Software\\Classes\\") + kCatKeySuffix;
    if (RegistryKeyExists(HKEY_CURRENT_USER, hkcuClsid.c_str()) &&
        RegistryKeyExists(HKEY_CURRENT_USER, hkcuCat.c_str())) {
        return VCamRegStatus::UserRegistered;
    }

    return VCamRegStatus::NotInstalled;
}

bool VirtualCamSender::EnsureDllExtracted(std::string& outError) {
    outError.clear();
    const std::filesystem::path dllPath(GetDllInstallPath());
    std::error_code ec;
    std::filesystem::create_directories(dllPath.parent_path(), ec);
    if (ec) {
        outError = "Sanal kamera klasoru olusturulamadi.";
        return false;
    }

    HMODULE hSelf = ::GetModuleHandleW(nullptr);
    HRSRC hRes = ::FindResourceW(hSelf, MAKEINTRESOURCEW(IDR_VCAM_DLL), RT_RCDATA);
    if (!hRes) {
        outError = "Uygulama icindeki OBS-Lite-VCam.dll kaynagi bulunamadi.";
        return false;
    }
    HGLOBAL hMem = ::LoadResource(hSelf, hRes);
    const DWORD sizeBytes = ::SizeofResource(hSelf, hRes);
    const void* rawData = hMem ? ::LockResource(hMem) : nullptr;
    if (!rawData || sizeBytes == 0) {
        outError = "OBS-Lite-VCam.dll bellekten okunamadi.";
        return false;
    }

    // Avoid overwriting if an identical-size DLL is currently loaded by Chrome/Discord/Zoom
    if (std::filesystem::exists(dllPath, ec)) {
        const auto existingSize = std::filesystem::file_size(dllPath, ec);
        if (!ec && existingSize == sizeBytes) {
            std::ifstream ifs(dllPath, std::ios::binary);
            if (ifs.is_open()) {
                std::vector<uint8_t> existing(sizeBytes);
                ifs.read(reinterpret_cast<char*>(existing.data()), static_cast<std::streamsize>(sizeBytes));
                if (ifs.good() && std::memcmp(existing.data(), rawData, sizeBytes) == 0) {
                    return true;
                }
            }
        }
    }

    std::ofstream ofs(dllPath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        // If another app currently holds a lock on the same DLL, allow using existing file on disk.
        if (std::filesystem::exists(dllPath, ec)) {
            return true;
        }
        outError = "OBS-Lite-VCam.dll diske yazilamadi.";
        return false;
    }
    ofs.write(static_cast<const char*>(rawData), static_cast<std::streamsize>(sizeBytes));
    ofs.flush();
    if (!ofs.good()) {
        outError = "OBS-Lite-VCam.dll yazma islemi tamamlanamadi.";
        return false;
    }
    return true;
}

bool VirtualCamSender::RegisterVirtualCamera(bool systemWideUac, std::string& outError) {
    if (!EnsureDllExtracted(outError)) {
        return false;
    }
    const std::wstring dllPath = GetDllInstallPath();

    DWORD exitCode = 1;
    if (systemWideUac) {
        const std::wstring args = L"/s \"" + dllPath + L"\"";
        if (!RunProcessElevated(L"regsvr32.exe", args, exitCode) || exitCode != 0) {
            outError = "Yonetici izniyle sistem geneli Sanal Kamera kaydi iptal edildi veya basarisiz oldu.";
            return false;
        }
    } else {
        const std::wstring args = L"/s /n /i:user \"" + dllPath + L"\"";
        if (!RunProcessHidden(L"regsvr32.exe", args, exitCode) || exitCode != 0) {
            outError = "Kullanici duzeyinde Sanal Kamera kaydi basarisiz oldu.";
            return false;
        }
    }
    return true;
}

bool VirtualCamSender::UnregisterVirtualCamera(std::string& outError) {
    outError.clear();
    const VCamRegStatus st = QueryRegistrationStatus();
    if (st == VCamRegStatus::NotInstalled) {
        return true;
    }
    const std::wstring dllPath = GetDllInstallPath();
    if (!std::filesystem::exists(dllPath)) {
        // Fallback cleanup if DLL was deleted before unregister
        const std::wstring hkcuClsid = std::wstring(L"Software\\Classes\\CLSID\\{E5A4C912-7B38-4D62-9F0E-6A4B8C2D1E55}");
        const std::wstring hkcuCat   = std::wstring(L"Software\\Classes\\") + kCatKeySuffix;
        ::RegDeleteTreeW(HKEY_CURRENT_USER, hkcuCat.c_str());
        ::RegDeleteTreeW(HKEY_CURRENT_USER, hkcuClsid.c_str());
        return true;
    }

    DWORD exitCode = 1;
    const std::wstring args = L"/s /u \"" + dllPath + L"\"";
    if (st == VCamRegStatus::SystemRegistered) {
        if (!RunProcessElevated(L"regsvr32.exe", args, exitCode) || exitCode != 0) {
            outError = "Sistem geneli Sanal Kamera kaldirilamadi (UAC iptal edildi veya yetki yetersiz).";
            return false;
        }
    } else {
        if (!RunProcessHidden(L"regsvr32.exe", args, exitCode) || exitCode != 0) {
            outError = "Sanal Kamera kaydi kaldirilamadi.";
            return false;
        }
    }
    return true;
}

bool VirtualCamSender::Start(D3D11Context* ctx, std::string& outError) {
    std::lock_guard<std::mutex> lk(m_mutex);
    outError.clear();

    if (!ctx || !ctx->GetDevice() || !ctx->GetContext()) {
        outError = "Direct3D 11 baslatilmadigi icin Sanal Kamera acilamadi.";
        return false;
    }

    if (QueryRegistrationStatus() == VCamRegStatus::NotInstalled) {
        std::string regErr;
        if (!RegisterVirtualCamera(false, regErr)) {
            outError = regErr;
            return false;
        }
    }

    if (m_running.load(std::memory_order_acquire)) {
        return true;
    }

    LARGE_INTEGER freqLi{};
    ::QueryPerformanceFrequency(&freqLi);
    m_qpcFreq = (std::max<int64_t>)(1, freqLi.QuadPart);
    m_lastSubmitQpc = 0;

    SECURITY_DESCRIPTOR sd{};
    ::InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    ::SetSecurityDescriptorDacl(&sd, TRUE, nullptr, FALSE);
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = &sd;
    sa.bInheritHandle = FALSE;

    m_hMap = ::CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        &sa,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(sizeof(VCamSharedBuffer)),
        kVCamSharedMemName);
    if (!m_hMap) {
        outError = "Sanal Kamera paylasimli bellek alani olusturulamadi.";
        return false;
    }

    m_shm = static_cast<VCamSharedBuffer*>(
        ::MapViewOfFile(m_hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(VCamSharedBuffer)));
    if (!m_shm) {
        ::CloseHandle(m_hMap);
        m_hMap = nullptr;
        outError = "Sanal Kamera bellek gorunumu eslenemedi.";
        return false;
    }

    m_shm->magic = kVCamMagic;
    m_shm->version = kVCamVersion;
    m_shm->width = kVCamWidth;
    m_shm->height = kVCamHeight;
    m_shm->fps = kVCamFps;
    m_shm->writeSlot = 0;
    m_shm->frameSeq = 0;
    ::InterlockedExchange64(&m_shm->heartbeatTickMs, static_cast<LONG64>(::GetTickCount64()));
    ::InterlockedExchange(&m_shm->active, 1);

    m_ctx = ctx;
    m_framesSent.store(0, std::memory_order_relaxed);
    m_running.store(true, std::memory_order_release);
    return true;
}

void VirtualCamSender::Stop() {
    std::lock_guard<std::mutex> lk(m_mutex);
    m_running.store(false, std::memory_order_release);

    if (m_shm) {
        ::InterlockedExchange(&m_shm->active, 0);
        ::InterlockedExchange64(&m_shm->heartbeatTickMs, 0);
        ::UnmapViewOfFile(m_shm);
        m_shm = nullptr;
    }
    if (m_hMap) {
        ::CloseHandle(m_hMap);
        m_hMap = nullptr;
    }
    ReleaseD3dResources();
    m_ctx = nullptr;
}

void VirtualCamSender::ReleaseD3dResources() {
    m_cachedInView.Reset();
    m_cachedInTex.Reset();
    m_staging[0].Reset();
    m_staging[1].Reset();
    m_stagingHasData[0] = false;
    m_stagingHasData[1] = false;
    m_stagingIdx = 0;
    m_outVpView.Reset();
    m_outBgraTex.Reset();
    m_vp.Reset();
    m_vpEnum.Reset();
    m_videoContext.Reset();
    m_videoDevice.Reset();
    m_inW = 0;
    m_inH = 0;
    m_inFmt = DXGI_FORMAT_UNKNOWN;
}

bool VirtualCamSender::EnsureScalePipeline(uint32_t inW, uint32_t inH, DXGI_FORMAT format, std::string& outError) {
    if (!m_ctx || !m_ctx->GetDevice() || !m_ctx->GetContext()) {
        outError = "D3D11Context gecersiz.";
        return false;
    }

    if (m_vp && m_outBgraTex && m_staging[0] && m_staging[1] &&
        m_inW == inW && m_inH == inH && m_inFmt == format) {
        return true;
    }

    ReleaseD3dResources();

    ID3D11Device* dev = m_ctx->GetDevice();
    ID3D11DeviceContext* ctx = m_ctx->GetContext();

    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&m_videoDevice))) || !m_videoDevice ||
        FAILED(ctx->QueryInterface(IID_PPV_ARGS(&m_videoContext))) || !m_videoContext) {
        outError = "VideoProcessor arayuzu acilamadi.";
        return false;
    }

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC contentDesc{};
    contentDesc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    contentDesc.InputWidth = inW;
    contentDesc.InputHeight = inH;
    contentDesc.OutputWidth = kVCamWidth;
    contentDesc.OutputHeight = kVCamHeight;
    contentDesc.InputFrameRate = { kVCamFps, 1 };
    contentDesc.OutputFrameRate = { kVCamFps, 1 };
    contentDesc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    if (FAILED(m_videoDevice->CreateVideoProcessorEnumerator(&contentDesc, &m_vpEnum)) || !m_vpEnum) {
        outError = "VCam VideoProcessorEnumerator olusturulamadi.";
        ReleaseD3dResources();
        return false;
    }
    if (FAILED(m_videoDevice->CreateVideoProcessor(m_vpEnum.Get(), 0, &m_vp)) || !m_vp) {
        outError = "VCam VideoProcessor olusturulamadi.";
        ReleaseD3dResources();
        return false;
    }

    D3D11_TEXTURE2D_DESC outDesc{};
    outDesc.Width = kVCamWidth;
    outDesc.Height = kVCamHeight;
    outDesc.MipLevels = 1;
    outDesc.ArraySize = 1;
    outDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    outDesc.SampleDesc = {1, 0};
    outDesc.Usage = D3D11_USAGE_DEFAULT;
    outDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(dev->CreateTexture2D(&outDesc, nullptr, &m_outBgraTex)) || !m_outBgraTex) {
        outError = "VCam cikis dokusu olusturulamadi.";
        ReleaseD3dResources();
        return false;
    }

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovDesc{};
    ovDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(m_videoDevice->CreateVideoProcessorOutputView(m_outBgraTex.Get(), m_vpEnum.Get(), &ovDesc, &m_outVpView)) || !m_outVpView) {
        outError = "VCam OutputView olusturulamadi.";
        ReleaseD3dResources();
        return false;
    }

    D3D11_TEXTURE2D_DESC stDesc = outDesc;
    stDesc.Usage = D3D11_USAGE_STAGING;
    stDesc.BindFlags = 0;
    stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (int i = 0; i < 2; ++i) {
        if (FAILED(dev->CreateTexture2D(&stDesc, nullptr, &m_staging[i])) || !m_staging[i]) {
            outError = "VCam staging tamponu olusturulamadi.";
            ReleaseD3dResources();
            return false;
        }
    }

    m_inW = inW;
    m_inH = inH;
    m_inFmt = format;
    return true;
}

ID3D11VideoProcessorInputView* VirtualCamSender::GetOrCreateInputView(ID3D11Texture2D* inputTex) {
    if (!inputTex || !m_videoDevice || !m_vpEnum) {
        return nullptr;
    }
    if (m_cachedInTex.Get() == inputTex && m_cachedInView) {
        return m_cachedInView.Get();
    }
    m_cachedInView.Reset();
    m_cachedInTex.Reset();

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivDesc{};
    ivDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    if (FAILED(m_videoDevice->CreateVideoProcessorInputView(inputTex, m_vpEnum.Get(), &ivDesc, &m_cachedInView)) || !m_cachedInView) {
        return nullptr;
    }
    m_cachedInTex = inputTex;
    return m_cachedInView.Get();
}

void VirtualCamSender::SubmitFrame(ID3D11Texture2D* bgraInput) {
    if (!m_running.load(std::memory_order_acquire) || !bgraInput) {
        return;
    }

    LARGE_INTEGER nowLi{};
    ::QueryPerformanceCounter(&nowLi);
    if (m_lastSubmitQpc != 0) {
        const double elapsedMs = static_cast<double>(nowLi.QuadPart - m_lastSubmitQpc) * 1000.0 / static_cast<double>(m_qpcFreq);
        if (elapsedMs < 31.5) {
            return;
        }
    }
    m_lastSubmitQpc = nowLi.QuadPart;

    std::lock_guard<std::mutex> lk(m_mutex);
    if (!m_running.load(std::memory_order_relaxed) || !m_shm || !m_ctx) {
        return;
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    bgraInput->GetDesc(&srcDesc);
    if (srcDesc.Width == 0 || srcDesc.Height == 0) {
        return;
    }

    std::string pipeErr;
    if (!EnsureScalePipeline(srcDesc.Width, srcDesc.Height, srcDesc.Format, pipeErr)) {
        return;
    }

    ID3D11VideoProcessorInputView* inView = GetOrCreateInputView(bgraInput);

    Microsoft::WRL::ComPtr<ID3D11Multithread> mt;
    if (m_ctx->GetDevice()) {
        (void)m_ctx->GetDevice()->QueryInterface(IID_PPV_ARGS(&mt));
    }

    const int writeIdx = m_stagingIdx;
    const int readIdx = 1 - m_stagingIdx;

    auto passLock = m_ctx->LockContext();
    if (mt) mt->Enter();

    // Read previously flushed staging surface first before dispatching the new GPU scale/copy.
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (m_stagingHasData[readIdx]) {
        const HRESULT mapHr = m_ctx->GetContext()->Map(
            m_staging[readIdx].Get(),
            0,
            D3D11_MAP_READ,
            D3D11_MAP_FLAG_DO_NOT_WAIT,
            &mapped);
        if (SUCCEEDED(mapHr) && mapped.pData) {
            const LONG nextShmSlot = (m_shm->writeSlot + 1) % static_cast<LONG>(kVCamSlots);
            ConvertBgraRowsToYuy2(
                static_cast<const uint8_t*>(mapped.pData),
                mapped.RowPitch,
                m_shm->slots[nextShmSlot],
                kVCamWidth,
                kVCamHeight);
            m_ctx->GetContext()->Unmap(m_staging[readIdx].Get(), 0);
            ::MemoryBarrier();
            ::InterlockedExchange(&m_shm->writeSlot, nextShmSlot);
            ::InterlockedIncrement64(&m_shm->frameSeq);
            ::InterlockedExchange64(&m_shm->heartbeatTickMs, static_cast<LONG64>(::GetTickCount64()));
            m_framesSent.fetch_add(1, std::memory_order_relaxed);
            m_stagingHasData[readIdx] = false;
        }
    }

    bool gpuCopyQueued = false;
    if (inView) {
        // Aspect-preserving letterbox into 1280x720 output rectangle
        const double srcAspect = static_cast<double>(srcDesc.Width) / static_cast<double>(srcDesc.Height);
        const double dstAspect = static_cast<double>(kVCamWidth) / static_cast<double>(kVCamHeight);
        RECT dstRect{ 0, 0, static_cast<LONG>(kVCamWidth), static_cast<LONG>(kVCamHeight) };
        if (srcAspect > dstAspect) {
            const LONG fitH = std::max<LONG>(2L, static_cast<LONG>(static_cast<double>(kVCamWidth) / srcAspect));
            const LONG top = (static_cast<LONG>(kVCamHeight) - fitH) / 2;
            dstRect = { 0, top, static_cast<LONG>(kVCamWidth), top + fitH };
        } else if (srcAspect < dstAspect) {
            const LONG fitW = std::max<LONG>(2L, static_cast<LONG>(static_cast<double>(kVCamHeight) * srcAspect));
            const LONG left = (static_cast<LONG>(kVCamWidth) - fitW) / 2;
            dstRect = { left, 0, left + fitW, static_cast<LONG>(kVCamHeight) };
        }

        const RECT srcRect{ 0, 0, static_cast<LONG>(srcDesc.Width), static_cast<LONG>(srcDesc.Height) };
        const RECT fullDstRect{ 0, 0, static_cast<LONG>(kVCamWidth), static_cast<LONG>(kVCamHeight) };
        const D3D11_VIDEO_COLOR bgCol{ { 0.05f, 0.055f, 0.075f, 1.0f } };
        m_videoContext->VideoProcessorSetOutputBackgroundColor(m_vp.Get(), FALSE, &bgCol);
        m_videoContext->VideoProcessorSetOutputTargetRect(m_vp.Get(), TRUE, &fullDstRect);
        m_videoContext->VideoProcessorSetStreamFrameFormat(m_vp.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        m_videoContext->VideoProcessorSetStreamSourceRect(m_vp.Get(), 0, TRUE, &srcRect);
        m_videoContext->VideoProcessorSetStreamDestRect(m_vp.Get(), 0, TRUE, &dstRect);

        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = inView;
        if (SUCCEEDED(m_videoContext->VideoProcessorBlt(m_vp.Get(), m_outVpView.Get(), 0, 1, &stream))) {
            m_ctx->GetContext()->CopyResource(m_staging[writeIdx].Get(), m_outBgraTex.Get());
            gpuCopyQueued = true;
        }
    }

    if (!gpuCopyQueued &&
        srcDesc.Width == kVCamWidth &&
        srcDesc.Height == kVCamHeight &&
        srcDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        m_ctx->GetContext()->CopyResource(m_staging[writeIdx].Get(), bgraInput);
        gpuCopyQueued = true;
    }

    if (gpuCopyQueued) {
        m_stagingHasData[writeIdx] = true;
        // Submit GPU packet now so the ping-pong staging surface retires well before the next 30 FPS tick.
        m_ctx->GetContext()->Flush();
    }

    if (mt) mt->Leave();

    m_stagingIdx = readIdx;
}

} // namespace obslite
