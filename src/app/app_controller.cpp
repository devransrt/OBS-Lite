#include "app/app_controller.h"

#include "capture/dxgi_capture.h"
#include "capture/wgc_capture.h"
#include "platform/config_store.h"

#include <avrt.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <vector>

namespace obslite {

namespace {

int64_t QueryQpcNow() {
    LARGE_INTEGER li{};
    ::QueryPerformanceCounter(&li);
    return li.QuadPart;
}

int64_t QueryQpcFrequency() {
    LARGE_INTEGER li{};
    ::QueryPerformanceFrequency(&li);
    return (li.QuadPart > 0) ? li.QuadPart : 10000000LL;
}

int64_t TicksTo100Ns(int64_t ticks, int64_t freq) {
    if (ticks <= 0 || freq <= 0) {
        return 0;
    }
    const int64_t wholeSec = ticks / freq;
    const int64_t remTicks = ticks % freq;
    return wholeSec * 10000000LL + (remTicks * 10000000LL) / freq;
}

std::wstring BuildTimestampedRecordingPath(const std::wstring& dir) {
    std::wstring baseDir = dir.empty() ? GetDefaultOutputDirectory() : dir;
    std::error_code ec;
    std::filesystem::create_directories(baseDir, ec);

    std::time_t now = std::time(nullptr);
    std::tm localTm{};
    ::localtime_s(&localTm, &now);

    wchar_t fileName[64]{};
    std::swprintf(
        fileName,
        sizeof(fileName) / sizeof(fileName[0]),
        L"Kayit_%04d-%02d-%02d_%02d-%02d-%02d.mp4",
        localTm.tm_year + 1900,
        localTm.tm_mon + 1,
        localTm.tm_mday,
        localTm.tm_hour,
        localTm.tm_min,
        localTm.tm_sec);

    std::filesystem::path fullPath = std::filesystem::path(baseDir) / fileName;
    if (std::filesystem::exists(fullPath, ec)) {
        for (int idx = 1; idx < 100; ++idx) {
            wchar_t altName[80]{};
            std::swprintf(
                altName,
                sizeof(altName) / sizeof(altName[0]),
                L"Kayit_%04d-%02d-%02d_%02d-%02d-%02d_%d.mp4",
                localTm.tm_year + 1900,
                localTm.tm_mon + 1,
                localTm.tm_mday,
                localTm.tm_hour,
                localTm.tm_min,
                localTm.tm_sec,
                idx);
            std::filesystem::path altPath = std::filesystem::path(baseDir) / altName;
            if (!std::filesystem::exists(altPath, ec)) {
                return altPath.wstring();
            }
        }
    }
    return fullPath.wstring();
}

std::wstring BuildTimestampedScreenshotPath(const std::wstring& dir) {
    std::wstring baseDir = dir.empty() ? GetDefaultOutputDirectory() : dir;
    std::error_code ec;
    std::filesystem::create_directories(baseDir, ec);

    std::time_t now = std::time(nullptr);
    std::tm localTm{};
    ::localtime_s(&localTm, &now);

    wchar_t fileName[64]{};
    std::swprintf(
        fileName,
        sizeof(fileName) / sizeof(fileName[0]),
        L"EkranGoruntusu_%04d-%02d-%02d_%02d-%02d-%02d.png",
        localTm.tm_year + 1900,
        localTm.tm_mon + 1,
        localTm.tm_mday,
        localTm.tm_hour,
        localTm.tm_min,
        localTm.tm_sec);

    std::filesystem::path fullPath = std::filesystem::path(baseDir) / fileName;
    if (std::filesystem::exists(fullPath, ec)) {
        for (int idx = 1; idx < 100; ++idx) {
            wchar_t altName[80]{};
            std::swprintf(
                altName,
                sizeof(altName) / sizeof(altName[0]),
                L"EkranGoruntusu_%04d-%02d-%02d_%02d-%02d-%02d_%d.png",
                localTm.tm_year + 1900,
                localTm.tm_mon + 1,
                localTm.tm_mday,
                localTm.tm_hour,
                localTm.tm_min,
                localTm.tm_sec,
                idx);
            std::filesystem::path altPath = std::filesystem::path(baseDir) / altName;
            if (!std::filesystem::exists(altPath, ec)) {
                return altPath.wstring();
            }
        }
    }
    return fullPath.wstring();
}

std::string FormatChapterTimestamp(double sec) {
    if (sec < 0.0) sec = 0.0;
    const int totalTenths = static_cast<int>(std::llround(sec * 10.0));
    const int tenths = totalTenths % 10;
    const int totalSec = totalTenths / 10;
    const int hrs = totalSec / 3600;
    const int mins = (totalSec % 3600) / 60;
    const int secs = totalSec % 60;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%d", hrs, mins, secs, tenths);
    return buf;
}

bool SaveBgraTextureToPng(
    D3D11Context* d3dCtx,
    ID3D11Texture2D* srcTex,
    const std::wstring& outPngPath) {
    if (!d3dCtx || !d3dCtx->GetDevice() || !d3dCtx->GetContext() || !srcTex || outPngPath.empty()) {
        return false;
    }
    ID3D11Device* dev = d3dCtx->GetDevice();
    ID3D11DeviceContext* ctx = d3dCtx->GetContext();

    D3D11_TEXTURE2D_DESC srcDesc{};
    srcTex->GetDesc(&srcDesc);
    if (srcDesc.Width == 0 || srcDesc.Height == 0) {
        return false;
    }

    D3D11_TEXTURE2D_DESC stgDesc{};
    stgDesc.Width = srcDesc.Width;
    stgDesc.Height = srcDesc.Height;
    stgDesc.MipLevels = 1;
    stgDesc.ArraySize = 1;
    stgDesc.Format = srcDesc.Format;
    stgDesc.SampleDesc = {1, 0};
    stgDesc.Usage = D3D11_USAGE_STAGING;
    stgDesc.BindFlags = 0;
    stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev->CreateTexture2D(&stgDesc, nullptr, &staging)) || !staging) {
        return false;
    }

    const uint32_t w = srcDesc.Width;
    const uint32_t h = srcDesc.Height;
    const bool isRgba = (srcDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                         srcDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);

    std::vector<uint8_t> packed(static_cast<size_t>(w) * h * 4u);
    {
        auto passLock = d3dCtx->LockContext();
        ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, srcTex, 0, nullptr);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) {
            return false;
        }

        const auto* srcBytes = static_cast<const uint8_t*>(mapped.pData);
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* srcRow = srcBytes + static_cast<size_t>(y) * mapped.RowPitch;
            uint8_t* dstRow = packed.data() + static_cast<size_t>(y) * w * 4u;
            if (isRgba) {
                for (uint32_t x = 0; x < w; ++x) {
                    dstRow[x * 4 + 0] = srcRow[x * 4 + 2];
                    dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
                    dstRow[x * 4 + 2] = srcRow[x * 4 + 0];
                    dstRow[x * 4 + 3] = 255;
                }
            } else {
                std::memcpy(dstRow, srcRow, static_cast<size_t>(w) * 4u);
                for (uint32_t x = 0; x < w; ++x) {
                    dstRow[x * 4 + 3] = 255;
                }
            }
        }
        ctx->Unmap(staging.Get(), 0);
    }

    const HRESULT hrCom = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didCom = (hrCom == S_OK || hrCom == S_FALSE);
    bool ok = false;
    {
        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        Microsoft::WRL::ComPtr<IWICStream> stream;
        Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
        Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frameEnc;
        if (SUCCEEDED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
            factory &&
            SUCCEEDED(factory->CreateStream(&stream)) && stream &&
            SUCCEEDED(stream->InitializeFromFilename(outPngPath.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) && encoder &&
            SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frameEnc, nullptr)) && frameEnc &&
            SUCCEEDED(frameEnc->Initialize(nullptr)) &&
            SUCCEEDED(frameEnc->SetSize(w, h))) {
            WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGR;
            if (SUCCEEDED(frameEnc->SetPixelFormat(&pf)) &&
                SUCCEEDED(frameEnc->WritePixels(h, w * 4u, static_cast<UINT>(packed.size()), packed.data())) &&
                SUCCEEDED(frameEnc->Commit()) &&
                SUCCEEDED(encoder->Commit())) {
                ok = true;
            }
        }
    }
    if (didCom) {
        ::CoUninitialize();
    }
    return ok;
}

float QueryDpiScaleForWindow(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    if (hwnd) {
        if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
            auto fn = reinterpret_cast<GetDpiForWindowFn>(::GetProcAddress(user32, "GetDpiForWindow"));
            if (fn) {
                const UINT dpi = fn(hwnd);
                if (dpi >= 72 && dpi <= 384) {
                    return static_cast<float>(dpi) / 96.0f;
                }
            }
        }
    }
    return 1.0f;
}

class ScopedStaCom {
public:
    ScopedStaCom() {
        m_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        m_uninit = (m_hr == S_OK || m_hr == S_FALSE);
    }
    ~ScopedStaCom() {
        if (m_uninit) {
            ::CoUninitialize();
        }
    }
    ScopedStaCom(const ScopedStaCom&) = delete;
    ScopedStaCom& operator=(const ScopedStaCom&) = delete;

private:
    HRESULT m_hr = E_FAIL;
    bool m_uninit = false;
};

struct InFlightCounterGuard {
    std::atomic<int>& counter;
    explicit InFlightCounterGuard(std::atomic<int>& c) : counter(c) {
        counter.fetch_add(1, std::memory_order_acq_rel);
    }
    ~InFlightCounterGuard() {
        counter.fetch_sub(1, std::memory_order_acq_rel);
    }
    InFlightCounterGuard(const InFlightCounterGuard&) = delete;
    InFlightCounterGuard& operator=(const InFlightCounterGuard&) = delete;
};

} // namespace

AppController::~AppController() {
    StopRecording();
    WaitForPendingFinalize();
    m_appRunning.store(false, std::memory_order_release);
    m_videoQueueCv.notify_all();
    if (m_captureThread.joinable()) {
        m_captureThread.join();
    }
    if (m_encodeThread.joinable()) {
        m_encodeThread.join();
    }
    m_vcam.Stop();
    m_soundCues.Shutdown();
    m_audio.Stop();
    m_osd.Shutdown();
    m_hotkeysTray.Shutdown();
    m_sceneOverlays.Shutdown();
    m_gpuScaler.Shutdown();
    m_shell.Destroy();
    m_d3d.Shutdown();
}

void AppController::RefreshDevices() {
    m_devices.monitors = DxgiCapture::EnumMonitors();
    m_devices.windows = WgcCapture::EnumCapturableWindows(reinterpret_cast<uintptr_t>(m_shell.GetHwnd()));
    m_devices.playbackDevices = m_audio.EnumPlaybackDevices();
    m_devices.captureDevices = m_audio.EnumCaptureDevices();
    m_devices.webcams = SceneOverlayManager::EnumWebcams();

    if (!m_devices.monitors.empty()) {
        if (m_cfg.monitorIndex < 0 || m_cfg.monitorIndex >= static_cast<int>(m_devices.monitors.size())) {
            m_cfg.monitorIndex = 0;
        }
    } else {
        m_cfg.monitorIndex = 0;
    }

    if (m_cfg.targetHwnd == 0 && !m_devices.windows.empty()) {
        bool matched = false;
        if (!m_cfg.targetWindowTitle.empty()) {
            for (const auto& w : m_devices.windows) {
                if (w.title == m_cfg.targetWindowTitle) {
                    m_cfg.targetHwnd = w.hwnd;
                    matched = true;
                    break;
                }
            }
        }
        if (!matched) {
            for (const auto& w : m_devices.windows) {
                if (w.processName.find(L"javaw") != std::wstring::npos ||
                    w.title.find(L"Minecraft") != std::wstring::npos) {
                    m_cfg.targetHwnd = w.hwnd;
                    m_cfg.targetWindowTitle = w.title;
                    matched = true;
                    break;
                }
            }
        }
        if (!matched) {
            m_cfg.targetHwnd = m_devices.windows.front().hwnd;
            m_cfg.targetWindowTitle = m_devices.windows.front().title;
        }
    }
}

bool AppController::StartAudioEngine(std::string& outError) {
    auto audioCb = [this](const int16_t* mixedPcm, const int16_t* micPcm, uint32_t frameCount, int64_t qpcTimestamp) {
        if (m_recordState.load(std::memory_order_acquire) != RecordState::Recording) {
            return;
        }

        InFlightCounterGuard guard(m_inFlightAudioCalls);
        if (m_recordState.load(std::memory_order_acquire) != RecordState::Recording) {
            return;
        }

        const int spd = (std::clamp)(m_speedMultiplier.load(std::memory_order_acquire), 1, 4);
        if (spd == 1) {
            {
                std::lock_guard<std::mutex> aLock(m_audioSpeedMutex);
                if (m_audioSpeedChunksHeld > 0 || m_audioSpeedLastRate != 1) {
                    m_audioSpeedChunksHeld = 0;
                    m_audioSpeedLastRate = 1;
                    m_audioSpeedMixedAccum.clear();
                    m_audioSpeedMicAccum.clear();
                }
            }
            const int64_t ts100ns = MapRealQpcToOutput100ns(qpcTimestamp);
            if (mixedPcm && frameCount > 0) {
                m_encoder.SubmitAudioPcm(mixedPcm, frameCount, ts100ns);
            }
            if (micPcm && frameCount > 0 && m_workerCfgSnapshot.multiTrackAudio) {
                m_encoder.SubmitAudioMicPcm(micPcm, frameCount, ts100ns);
            }
        } else {
            std::vector<int16_t> emitMixed;
            std::vector<int16_t> emitMic;
            int64_t firstQpc = qpcTimestamp;
            bool shouldEmit = false;
            {
                std::lock_guard<std::mutex> aLock(m_audioSpeedMutex);
                if (m_audioSpeedLastRate != spd) {
                    m_audioSpeedChunksHeld = 0;
                    m_audioSpeedLastRate = spd;
                    m_audioSpeedMixedAccum.clear();
                    m_audioSpeedMicAccum.clear();
                }
                if (m_audioSpeedChunksHeld == 0) {
                    m_audioSpeedFirstQpc = qpcTimestamp;
                    m_audioSpeedMixedAccum.clear();
                    m_audioSpeedMicAccum.clear();
                }
                const uint32_t uSpd = static_cast<uint32_t>(spd);
                if (mixedPcm && frameCount >= uSpd) {
                    for (uint32_t f = 0; f + uSpd <= frameCount; f += uSpd) {
                        int32_t sumL = 0;
                        int32_t sumR = 0;
                        for (uint32_t k = 0; k < uSpd; ++k) {
                            sumL += mixedPcm[(f + k) * 2 + 0];
                            sumR += mixedPcm[(f + k) * 2 + 1];
                        }
                        m_audioSpeedMixedAccum.push_back(static_cast<int16_t>(sumL / spd));
                        m_audioSpeedMixedAccum.push_back(static_cast<int16_t>(sumR / spd));
                    }
                }
                if (micPcm && frameCount >= uSpd && m_workerCfgSnapshot.multiTrackAudio) {
                    for (uint32_t f = 0; f + uSpd <= frameCount; f += uSpd) {
                        int32_t sumL = 0;
                        int32_t sumR = 0;
                        for (uint32_t k = 0; k < uSpd; ++k) {
                            sumL += micPcm[(f + k) * 2 + 0];
                            sumR += micPcm[(f + k) * 2 + 1];
                        }
                        m_audioSpeedMicAccum.push_back(static_cast<int16_t>(sumL / spd));
                        m_audioSpeedMicAccum.push_back(static_cast<int16_t>(sumR / spd));
                    }
                }
                ++m_audioSpeedChunksHeld;
                if (m_audioSpeedChunksHeld >= spd) {
                    firstQpc = m_audioSpeedFirstQpc;
                    emitMixed.swap(m_audioSpeedMixedAccum);
                    emitMic.swap(m_audioSpeedMicAccum);
                    m_audioSpeedChunksHeld = 0;
                    shouldEmit = true;
                }
            }
            if (shouldEmit) {
                const int64_t ts100ns = MapRealQpcToOutput100ns(firstQpc);
                if (!emitMixed.empty()) {
                    m_encoder.SubmitAudioPcm(emitMixed.data(), static_cast<uint32_t>(emitMixed.size() / 2u), ts100ns);
                }
                if (!emitMic.empty()) {
                    m_encoder.SubmitAudioMicPcm(emitMic.data(), static_cast<uint32_t>(emitMic.size() / 2u), ts100ns);
                }
            }
        }
    };

    return m_audio.Start(m_cfg, audioCb, outError);
}

bool AppController::RebuildCaptureBackendLocked(
    const AppConfig& snapshot,
    std::unique_ptr<ICaptureBackend>& backend,
    std::string& outError) {
    if (backend) {
        backend->Shutdown();
        backend.reset();
    }
    m_gpuScaler.Shutdown();

    if (snapshot.captureMode == CaptureMode::WindowWGC) {
        backend = std::make_unique<WgcCapture>(&m_d3d);
    } else {
        backend = std::make_unique<DxgiCapture>(&m_d3d);
    }

    if (!backend->Initialize(snapshot, outError)) {
        {
            std::lock_guard<std::mutex> lk(m_statusMutex);
            m_activeCaptureName = backend->GetName();
            m_lastError = outError;
        }
        backend.reset();
        return false;
    }

    uint32_t inW = backend->GetWidth();
    uint32_t inH = backend->GetHeight();
    if (inW == 0) inW = snapshot.outputWidth;
    if (inH == 0) inH = snapshot.outputHeight;

    std::string scalerErr;
    if (!m_gpuScaler.Initialize(&m_d3d, inW, inH, snapshot.outputWidth, snapshot.outputHeight, scalerErr)) {
        outError = scalerErr;
        backend->Shutdown();
        backend.reset();
        {
            std::lock_guard<std::mutex> lk(m_statusMutex);
            m_lastError = outError;
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lk(m_statusMutex);
        m_activeCaptureName = backend->GetName();
        m_lastError.clear();
    }
    return true;
}

void AppController::VideoEncodeWorkerLoop() {
    while (m_appRunning.load(std::memory_order_acquire)) {
        QueuedVideoFrame item{};
        {
            std::unique_lock<std::mutex> lk(m_videoQueueMutex);
            m_videoQueueCv.wait(lk, [this]() {
                return !m_videoQueue.empty() || !m_appRunning.load(std::memory_order_acquire);
            });
            if (!m_appRunning.load(std::memory_order_acquire) && m_videoQueue.empty()) {
                break;
            }
            item = std::move(m_videoQueue.front());
            m_videoQueue.pop_front();
            m_encodingActive = true;
        }

        if (item.nv12) {
            ID3D11Texture2D* rawTex = item.nv12.Get();
            const bool submitted = m_encoder.SubmitVideoFrame(rawTex, item.timestamp100ns);
            item.nv12.Reset();
            if (item.holdsPoolRef) {
                m_gpuScaler.ReleaseSlotRef(rawTex);
            }
            if (submitted) {
                m_encodedFrames.fetch_add(1, std::memory_order_relaxed);
            } else {
                m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
            }
        }

        {
            std::lock_guard<std::mutex> lk(m_videoQueueMutex);
            m_encodingActive = false;
            if (m_videoQueue.empty()) {
                m_encodeIdleCv.notify_all();
            }
        }
    }

    std::lock_guard<std::mutex> lk(m_videoQueueMutex);
    m_encodingActive = false;
    m_encodeIdleCv.notify_all();
}

void AppController::CaptureWorkerLoop() {
    DWORD mmcssIdx = 0;
    HANDLE mmcssHandle = ::AvSetMmThreadCharacteristicsW(L"Capture", &mmcssIdx);

    HANDLE frameTimer = ::CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!frameTimer) {
        frameTimer = ::CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    std::unique_ptr<ICaptureBackend> backend;
    AppConfig activeSnapshot{};
    {
        std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
        activeSnapshot = m_workerCfgSnapshot;
    }

    uint32_t targetFps = (std::max)(1u, activeSnapshot.fps);
    int64_t nextFrameQpc = QueryQpcNow();
    uint64_t fpsWindowFrames = 0;
    int64_t fpsWindowStartQpc = QueryQpcNow();
    int64_t lastRetryQpc = 0;
    uint64_t speedFrameCounter = 0;
    int prevCaptureSpeed = 1;
    bool forceProcessDueToSkip = false;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> blackBgraTex;

    while (m_appRunning.load(std::memory_order_acquire)) {
        const RecordState recState = m_recordState.load(std::memory_order_acquire);
        const bool isRecording = (recState == RecordState::Recording);
        const bool isPaused = (recState == RecordState::Paused);
        const bool previewDesired = m_previewRenderDesired.load(std::memory_order_acquire);
        const bool shotNow = m_screenshotRequested.load(std::memory_order_acquire);

        if (m_captureReconfigRequested.exchange(false, std::memory_order_acq_rel)) {
            {
                std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
                activeSnapshot = m_workerCfgSnapshot;
            }
            targetFps = (std::max)(1u, activeSnapshot.fps);
            std::string err;
            RebuildCaptureBackendLocked(activeSnapshot, backend, err);
            nextFrameQpc = QueryQpcNow();
            fpsWindowStartQpc = nextFrameQpc;
            fpsWindowFrames = 0;
            lastRetryQpc = nextFrameQpc;
            forceProcessDueToSkip = false;
        }

        if (m_cursorSettingDirty.exchange(false, std::memory_order_acq_rel) && backend) {
            std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
            activeSnapshot.captureCursor = m_workerCfgSnapshot.captureCursor;
            backend->SetCaptureCursor(activeSnapshot.captureCursor);
        }

        const bool vcamActive = m_vcam.IsRunning();

        if (!isRecording && !isPaused && !previewDesired && !vcamActive && !shotNow) {
            m_actualFps.store(0.0, std::memory_order_relaxed);
            ::Sleep(60);
            nextFrameQpc = QueryQpcNow();
            continue;
        }

        if (isPaused && !vcamActive && !shotNow) {
            m_actualFps.store(0.0, std::memory_order_relaxed);
            ::Sleep(25);
            nextFrameQpc = QueryQpcNow();
            continue;
        }

        if (!backend) {
            const int64_t now = QueryQpcNow();
            if (TicksTo100Ns(now - lastRetryQpc, m_qpcFreq) >= 10000000LL) {
                lastRetryQpc = now;
                std::string err;
                RebuildCaptureBackendLocked(activeSnapshot, backend, err);
            }
            ::Sleep(50);
            nextFrameQpc = QueryQpcNow();
            continue;
        }

        // Frame pacing: target configured FPS while recording, capped at 30 FPS for idle preview / Virtual Camera.
        const uint32_t loopFps = isRecording ? targetFps : (std::min)(targetFps, 30u);
        const int64_t periodTicks = (std::max)(1LL, m_qpcFreq / static_cast<int64_t>(loopFps));
        const int64_t nowQpc = QueryQpcNow();

        if (nowQpc < nextFrameQpc) {
            const int64_t wait100ns = TicksTo100Ns(nextFrameQpc - nowQpc, m_qpcFreq);
            if (frameTimer && wait100ns > 15000) {
                LARGE_INTEGER dueTime{};
                dueTime.QuadPart = -wait100ns;
                if (::SetWaitableTimer(frameTimer, &dueTime, 0, nullptr, nullptr, FALSE)) {
                    ::WaitForSingleObject(frameTimer, 50);
                }
            } else {
                const DWORD sleepMs = static_cast<DWORD>(wait100ns / 10000LL);
                if (sleepMs > 1) {
                    ::Sleep(sleepMs - 1);
                }
            }
        }

        if (!m_appRunning.load(std::memory_order_acquire)) {
            break;
        }

        nextFrameQpc += periodTicks;
        const int64_t afterWaitQpc = QueryQpcNow();
        if (afterWaitQpc - nextFrameQpc > periodTicks * 3) {
            nextFrameQpc = afterWaitQpc + periodTicks;
        }

        CapturedFrame frame{};
        const uint32_t timeoutMs = (isRecording || vcamActive || shotNow) ? 1u : 8u;
        if (!backend->AcquireNextFrame(timeoutMs, frame)) {
            m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
            std::string err;
            RebuildCaptureBackendLocked(activeSnapshot, backend, err);
            continue;
        }

        if (frame.texture) {
            const bool blackout = m_privacyBlackout.load(std::memory_order_acquire);
            bool sourceUnchanged = frame.unchanged;
            ID3D11Texture2D* sourceTex = frame.texture;
            ID3D11Texture2D* displayTex = frame.texture;
            if (blackout) {
                if (!blackBgraTex && m_d3d.GetDevice()) {
                    constexpr uint32_t kBlk = 64;
                    std::vector<uint32_t> blkPx(static_cast<size_t>(kBlk) * kBlk, 0xFF000000u);
                    D3D11_TEXTURE2D_DESC td{};
                    td.Width = kBlk;
                    td.Height = kBlk;
                    td.MipLevels = 1;
                    td.ArraySize = 1;
                    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    td.SampleDesc = {1, 0};
                    td.Usage = D3D11_USAGE_IMMUTABLE;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    D3D11_SUBRESOURCE_DATA srd{ blkPx.data(), kBlk * 4u, 0 };
                    m_d3d.GetDevice()->CreateTexture2D(&td, &srd, &blackBgraTex);
                }
                if (blackBgraTex) {
                    displayTex = blackBgraTex.Get();
                    sourceUnchanged = false;
                }
            } else {
                sourceTex = m_sceneOverlays.CompositeIfNeeded(frame.texture, frame.unchanged, sourceUnchanged);
                displayTex = sourceTex;
            }

            if (shotNow && m_screenshotRequested.exchange(false, std::memory_order_acq_rel)) {
                const std::wstring writableDir = ResolveWritableOutputDirectory(
                    activeSnapshot.outputDirectory, nullptr, nullptr);
                const std::wstring shotPath = BuildTimestampedScreenshotPath(writableDir);
                if (SaveBgraTextureToPng(&m_d3d, displayTex, shotPath)) {
                    if (activeSnapshot.playHotkeySounds) {
                        m_soundCues.PlayShutter();
                    }
                    ShowMacroToast(L"Ekran görüntüsü kaydedildi", "Ekran görüntüsü kaydedildi");
                } else {
                    ShowMacroToast(L"Ekran görüntüsü alınamadı", "Ekran görüntüsü alınamadı");
                }
            }

            if (previewDesired) {
                m_gpuScaler.UpdatePreview(displayTex, sourceUnchanged);
            }
            if (vcamActive) {
                m_vcam.SubmitFrame(displayTex);
            }

            if (isRecording) {
                const int spd = (std::clamp)(m_speedMultiplier.load(std::memory_order_acquire), 1, 4);
                if (spd != prevCaptureSpeed) {
                    speedFrameCounter = 0;
                    prevCaptureSpeed = spd;
                }
                const bool skipForSpeed = (spd > 1) && ((speedFrameCounter++ % static_cast<uint64_t>(spd)) != 0);
                if (skipForSpeed) {
                    if (!sourceUnchanged) {
                        forceProcessDueToSkip = true;
                    }
                    backend->ReleaseFrame();
                } else {
                    bool queueFull = false;
                    {
                        std::lock_guard<std::mutex> qLock(m_videoQueueMutex);
                        queueFull = (m_videoQueue.size() >= kMaxVideoQueueSize);
                    }
                    if (queueFull) {
                        if (!sourceUnchanged) {
                            forceProcessDueToSkip = true;
                        }
                        backend->ReleaseFrame();
                        m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        ID3D11Texture2D* nv12Tex = nullptr;
                        const int64_t scaleStartQpc = QueryQpcNow();
                        bool scaledOk = false;
                        if (blackout) {
                            nv12Tex = EnsureBlackNv12Texture(activeSnapshot.outputWidth, activeSnapshot.outputHeight);
                            scaledOk = (nv12Tex != nullptr);
                            forceProcessDueToSkip = false;
                        } else {
                            const bool effectiveUnchanged = sourceUnchanged && !forceProcessDueToSkip;
                            forceProcessDueToSkip = false;
                            scaledOk = m_gpuScaler.ProcessFrame(sourceTex, &nv12Tex, effectiveUnchanged);
                        }
                        const int64_t scaleEndQpc = QueryQpcNow();
                        backend->ReleaseFrame();

                        if (scaledOk && !blackout && !sourceUnchanged && scaleEndQpc > scaleStartQpc) {
                            const double scaleMs =
                                static_cast<double>(TicksTo100Ns(scaleEndQpc - scaleStartQpc, m_qpcFreq)) / 10000.0;
                            const double prevAvg = m_avgGpuScaleMs.load(std::memory_order_relaxed);
                            const double nextAvg = (prevAvg <= 0.0001) ? scaleMs : (prevAvg * 0.85 + scaleMs * 0.15);
                            m_avgGpuScaleMs.store(nextAvg, std::memory_order_relaxed);
                        }

                        if (scaledOk && nv12Tex && m_recordState.load(std::memory_order_acquire) == RecordState::Recording) {
                            // Use the monotonic paced grid timestamp to eliminate cursor micro-judder
                            // caused by variable DXGI AcquireNextFrame wait duration.
                            int64_t frameQpc = nextFrameQpc - periodTicks;
                            if (std::llabs(afterWaitQpc - frameQpc) > periodTicks * 2) {
                                frameQpc = afterWaitQpc;
                            }
                            const int64_t ts100ns = MapRealQpcToOutput100ns(frameQpc);

                            bool queued = false;
                            {
                                std::lock_guard<std::mutex> qLock(m_videoQueueMutex);
                                if (m_videoQueue.size() < kMaxVideoQueueSize) {
                                    const bool poolRef = !blackout;
                                    if (poolRef) {
                                        m_gpuScaler.AcquireSlotRef(nv12Tex);
                                    }
                                    m_videoQueue.push_back(QueuedVideoFrame{ nv12Tex, ts100ns, poolRef });
                                    queued = true;
                                }
                            }
                            if (queued) {
                                m_videoQueueCv.notify_one();
                                ++fpsWindowFrames;
                            } else {
                                m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
                            }
                        } else {
                            m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                }
            } else {
                backend->ReleaseFrame();
                ++fpsWindowFrames;
            }
        } else {
            backend->ReleaseFrame();
        }

        const int64_t windowTicks = QueryQpcNow() - fpsWindowStartQpc;
        const int64_t window100ns = TicksTo100Ns(windowTicks, m_qpcFreq);
        if (window100ns >= 5000000LL) {
            const double secs = static_cast<double>(window100ns) / 10000000.0;
            m_actualFps.store(static_cast<double>(fpsWindowFrames) / secs, std::memory_order_relaxed);
            fpsWindowFrames = 0;
            fpsWindowStartQpc = QueryQpcNow();
        }
    }

    m_blackNv12Tex.Reset();
    m_blackNv12W = 0;
    m_blackNv12H = 0;
    if (backend) {
        backend->Shutdown();
        backend.reset();
    }
    if (frameTimer) {
        ::CloseHandle(frameTimer);
    }
    if (mmcssHandle) {
        ::AvRevertMmThreadCharacteristics(mmcssHandle);
    }
}

void AppController::StartRecording() {
    if (m_recordState.load(std::memory_order_acquire) == RecordState::Stopping) {
        WaitForPendingFinalize();
    }
    if (m_recordState.load(std::memory_order_acquire) != RecordState::Idle) {
        return;
    }
    WaitForPendingFinalize();

    bool usedFallback = false;
    uint32_t prefErr = 0;
    const std::wstring writableDir = ResolveWritableOutputDirectory(
        m_cfg.outputDirectory, &usedFallback, &prefErr);
    if (usedFallback && !writableDir.empty()) {
        m_cfg.outputDirectory = writableDir;
        SaveConfig(m_cfg);
    }

    m_audio.SetStandby(false);
    m_audio.SetMicMonitorEnabled(false);
    m_recordState.store(RecordState::Starting, std::memory_order_release);

    const std::wstring outPath = BuildTimestampedRecordingPath(writableDir);
    m_activeOutputFile = outPath;

    {
        std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
        m_workerCfgSnapshot = m_cfg;
    }

    const bool enableAudio = (m_cfg.captureDesktopAudio || m_cfg.captureMicAudio);
    std::string err;
    m_encoder.SetD3DContext(m_d3d.GetDevice(), m_d3d.GetContext(), m_d3d.GetMFDeviceManager());
    if (!m_encoder.Start(outPath, m_cfg, enableAudio, err)) {
        m_recordState.store(RecordState::Idle, std::memory_order_release);
        {
            std::lock_guard<std::mutex> sLock(m_statusMutex);
            m_lastError = err;
        }
        m_hotkeysTray.SetRecordingState(RecordState::Idle);
        return;
    }

    {
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        m_activeEncoderName = m_encoder.GetActiveEncoderName();
        m_lastError.clear();
    }

    m_encodedFrames.store(0, std::memory_order_relaxed);
    m_droppedFrames.store(0, std::memory_order_relaxed);
    m_avgGpuScaleMs.store(0.0, std::memory_order_relaxed);
    m_recPausedAccumQpc.store(0, std::memory_order_relaxed);
    m_recPauseEnteredQpc.store(0, std::memory_order_relaxed);
    m_speedMultiplier.store(1, std::memory_order_release);
    {
        std::lock_guard<std::mutex> tlLock(m_timelineMutex);
        m_tlLastRealQpc = 0;
        m_tlAccumOut100ns = 0;
        m_tlSpeed = 1;
    }
    {
        std::lock_guard<std::mutex> aLock(m_audioSpeedMutex);
        m_audioSpeedMixedAccum.clear();
        m_audioSpeedMicAccum.clear();
        m_audioSpeedMixedAccum.reserve(4800u * 2u);
        m_audioSpeedMicAccum.reserve(4800u * 2u);
        m_audioSpeedChunksHeld = 0;
        m_audioSpeedLastRate = 1;
        m_audioSpeedFirstQpc = 0;
    }
    {
        std::lock_guard<std::mutex> cLock(m_cutMutex);
        m_cutIntervals.clear();
        m_totalTrimmed100ns = 0;
        m_bookmarkSec.clear();
    }
    m_recStartQpc.store(QueryQpcNow(), std::memory_order_release);

    m_recordState.store(RecordState::Recording, std::memory_order_release);
    m_hotkeysTray.SetRecordingState(RecordState::Recording);
    if (m_cfg.playHotkeySounds) {
        m_soundCues.PlayStart();
    }
    if (m_shell.GetHwnd()) {
        ::SetTimer(m_shell.GetHwnd(), kOsdTimerId, 250, nullptr);
    }
    UpdateOsdOverlay();

    if (m_cfg.minimizeToTrayOnRecord) {
        m_shell.HideToTray();
    }
}

void AppController::WaitForPendingFinalize() {
    if (m_finalizeThread.joinable()) {
        m_finalizeThread.join();
    }
}

void AppController::StopRecording() {
    const RecordState prev = m_recordState.load(std::memory_order_acquire);
    if (prev != RecordState::Recording && prev != RecordState::Paused) {
        return;
    }

    if (m_finalizeThread.joinable()) {
        m_finalizeThread.join();
    }

    m_recordState.store(RecordState::Stopping, std::memory_order_release);
    m_hotkeysTray.SetRecordingState(RecordState::Stopping);
    m_videoQueueCv.notify_all();

    if (m_cfg.playHotkeySounds) {
        m_soundCues.PlayStop();
    }

    const std::wstring outFile = m_activeOutputFile;
    std::vector<CutInterval100ns> cuts;
    std::vector<double> bookmarks;
    {
        std::lock_guard<std::mutex> cLock(m_cutMutex);
        cuts = m_cutIntervals;
        bookmarks = m_bookmarkSec;
        m_cutIntervals.clear();
        m_totalTrimmed100ns = 0;
        m_bookmarkSec.clear();
    }

    ShowMacroToast(L"Kaydediliyor...", "Kaydediliyor...");
    m_finalizeThread = std::thread(
        &AppController::FinalizeRecordingWorker,
        this,
        outFile,
        std::move(cuts),
        std::move(bookmarks));
}

void AppController::FinalizeRecordingWorker(
    std::wstring outFile,
    std::vector<CutInterval100ns> cuts,
    std::vector<double> bookmarks) {
    const HRESULT comHr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // Wait for any in-flight audio PCM callback to return cleanly.
    while (m_inFlightAudioCalls.load(std::memory_order_acquire) > 0) {
        ::Sleep(1);
    }

    // Drain queued video frames cleanly so trailing frames aren't truncated.
    {
        std::unique_lock<std::mutex> qLock(m_videoQueueMutex);
        m_encodeIdleCv.wait_for(qLock, std::chrono::milliseconds(1500), [this]() {
            return m_videoQueue.empty() && !m_encodingActive;
        });
        for (auto& pending : m_videoQueue) {
            if (pending.holdsPoolRef && pending.nv12) {
                m_gpuScaler.ReleaseSlotRef(pending.nv12.Get());
            }
        }
        m_videoQueue.clear();
    }

    std::string err;
    const bool ok = m_encoder.StopAndFinalize(err);

    if (ok && !cuts.empty() && !outFile.empty()) {
        const std::wstring tmpPath = outFile + L".trimmed.mp4";
        std::string spliceErr;
        if (SpliceTrimmedMp4(outFile, tmpPath, cuts, spliceErr)) {
            if (!::MoveFileExW(
                    tmpPath.c_str(),
                    outFile.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
                std::error_code ec;
                std::filesystem::remove(tmpPath, ec);
            }
        } else {
            std::error_code ec;
            std::filesystem::remove(tmpPath, ec);
            err = "Kırpma uyarısı (ham kayıt korundu): " + spliceErr;
        }
    }

    if (ok && !bookmarks.empty() && !outFile.empty()) {
        std::filesystem::path mp4P(outFile);
        std::filesystem::path txtPath = mp4P.parent_path() / (mp4P.stem().wstring() + L"_isaretler.txt");
        std::ofstream ofs(txtPath, std::ios::binary | std::ios::trunc);
        if (ofs.is_open()) {
            ofs << "# OBS-Lite Önemli An İşaretleri\n";
            for (size_t idx = 0; idx < bookmarks.size(); ++idx) {
                const int64_t raw100ns = static_cast<int64_t>(bookmarks[idx] * 10000000.0);
                int64_t cutBefore100ns = 0;
                for (const auto& c : cuts) {
                    if (c.start100ns < raw100ns) {
                        cutBefore100ns += (std::min)(c.end100ns, raw100ns) - c.start100ns;
                    }
                }
                const double adjSec = static_cast<double>((std::max)(0LL, raw100ns - cutBefore100ns)) / 10000000.0;
                ofs << FormatChapterTimestamp(adjSec) << " - İşaret #" << (idx + 1) << "\n";
            }
        }
    }

    m_speedMultiplier.store(1, std::memory_order_release);
    {
        std::lock_guard<std::mutex> aLock(m_audioSpeedMutex);
        m_audioSpeedMixedAccum.clear();
        m_audioSpeedMicAccum.clear();
        m_audioSpeedChunksHeld = 0;
        m_audioSpeedLastRate = 1;
    }

    {
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        if (ok) {
            m_lastOutputFile = outFile;
            m_lastError = err;
        } else {
            m_lastError = err;
        }
    }

    m_recordState.store(RecordState::Idle, std::memory_order_release);
    m_hotkeysTray.SetRecordingState(RecordState::Idle);
    if (ok) {
        ShowMacroToast(L"Kayıt kaydedildi", "Kayıt kaydedildi");
    } else if (m_shell.GetHwnd()) {
        ::PostMessageW(m_shell.GetHwnd(), kMsgRefreshOsd, 0, 0);
    }

    if (SUCCEEDED(comHr)) {
        ::CoUninitialize();
    }
}

void AppController::ToggleRecord() {
    const RecordState st = m_recordState.load(std::memory_order_acquire);
    if (st == RecordState::Idle) {
        StartRecording();
    } else if (st == RecordState::Recording || st == RecordState::Paused) {
        StopRecording();
    }
}

void AppController::TogglePause() {
    const RecordState st = m_recordState.load(std::memory_order_acquire);
    if (st == RecordState::Recording) {
        m_recPauseEnteredQpc.store(QueryQpcNow(), std::memory_order_release);
        m_recordState.store(RecordState::Paused, std::memory_order_release);
        {
            std::lock_guard<std::mutex> aLock(m_audioSpeedMutex);
            m_audioSpeedMixedAccum.clear();
            m_audioSpeedMicAccum.clear();
            m_audioSpeedChunksHeld = 0;
        }
        {
            std::unique_lock<std::mutex> qLock(m_videoQueueMutex);
            m_encodeIdleCv.wait_for(qLock, std::chrono::milliseconds(150), [this]() {
                return m_videoQueue.empty() && !m_encodingActive;
            });
        }
        m_encoder.SetPaused(true);
        m_hotkeysTray.SetRecordingState(RecordState::Paused);
        UpdateOsdOverlay();
        if (m_cfg.playHotkeySounds) {
            m_soundCues.PlayPause();
        }
    } else if (st == RecordState::Paused) {
        const int64_t pausedTicks = (std::max)(0LL, QueryQpcNow() - m_recPauseEnteredQpc.load(std::memory_order_acquire));
        m_recPausedAccumQpc.fetch_add(pausedTicks, std::memory_order_acq_rel);
        m_encoder.SetPaused(false);
        m_recordState.store(RecordState::Recording, std::memory_order_release);
        m_hotkeysTray.SetRecordingState(RecordState::Recording);
        UpdateOsdOverlay();
        if (m_cfg.playHotkeySounds) {
            m_soundCues.PlayPause();
        }
    }
}

void AppController::ToggleMicMute() {
    m_cfg.micMuted = !m_cfg.micMuted;
    m_audio.UpdateLevels(m_cfg.desktopVolume, m_cfg.desktopMuted, m_cfg.micVolume, m_cfg.micMuted);
    UpdateOsdOverlay();
    if (m_cfg.playHotkeySounds) {
        m_soundCues.PlayMicMute(m_cfg.micMuted);
    }
    SaveConfig(m_cfg);
}

int64_t AppController::MapRealQpcToOutput100ns(int64_t realQpc) const {
    const int64_t startQpc = m_recStartQpc.load(std::memory_order_acquire);
    const int64_t pausedQpc = m_recPausedAccumQpc.load(std::memory_order_acquire);
    const int64_t effQpc = (std::max)(0LL, realQpc - startQpc - pausedQpc);
    std::lock_guard<std::mutex> tlLock(m_timelineMutex);
    const int spd = (std::max)(1, m_tlSpeed);
    if (effQpc <= m_tlLastRealQpc) {
        const int64_t backOut = TicksTo100Ns(m_tlLastRealQpc - effQpc, m_qpcFreq) / spd;
        return (std::max)(0LL, m_tlAccumOut100ns - backOut);
    }
    return m_tlAccumOut100ns + TicksTo100Ns(effQpc - m_tlLastRealQpc, m_qpcFreq) / spd;
}

ID3D11Texture2D* AppController::EnsureBlackNv12Texture(uint32_t width, uint32_t height) {
    const uint32_t alignedW = width & ~1u;
    const uint32_t alignedH = height & ~1u;
    if (alignedW < 2 || alignedH < 2 || !m_d3d.GetDevice() || !m_d3d.GetContext()) {
        return nullptr;
    }
    if (m_blackNv12Tex && m_blackNv12W == alignedW && m_blackNv12H == alignedH) {
        return m_blackNv12Tex.Get();
    }

    D3D11_TEXTURE2D_DESC nvDesc{};
    nvDesc.Width = alignedW;
    nvDesc.Height = alignedH;
    nvDesc.MipLevels = 1;
    nvDesc.ArraySize = 1;
    nvDesc.Format = DXGI_FORMAT_NV12;
    nvDesc.SampleDesc = {1, 0};
    nvDesc.Usage = D3D11_USAGE_DEFAULT;
    nvDesc.BindFlags = D3D11_BIND_RENDER_TARGET;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> defaultTex;
    if (FAILED(m_d3d.GetDevice()->CreateTexture2D(&nvDesc, nullptr, &defaultTex)) || !defaultTex) {
        return nullptr;
    }

    D3D11_TEXTURE2D_DESC stgDesc = nvDesc;
    stgDesc.Usage = D3D11_USAGE_STAGING;
    stgDesc.BindFlags = 0;
    stgDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> stgTex;
    if (FAILED(m_d3d.GetDevice()->CreateTexture2D(&stgDesc, nullptr, &stgTex)) || !stgTex) {
        return nullptr;
    }

    {
        auto ctxLock = m_d3d.LockContext();
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(m_d3d.GetContext()->Map(stgTex.Get(), 0, D3D11_MAP_WRITE, 0, &mapped)) || !mapped.pData) {
            return nullptr;
        }

        auto* base = static_cast<uint8_t*>(mapped.pData);
        for (uint32_t y = 0; y < alignedH; ++y) {
            std::memset(base + static_cast<size_t>(y) * mapped.RowPitch, 0x10, alignedW);
        }
        auto* uvBase = base + static_cast<size_t>(alignedH) * mapped.RowPitch;
        for (uint32_t y = 0; y < alignedH / 2u; ++y) {
            std::memset(uvBase + static_cast<size_t>(y) * mapped.RowPitch, 0x80, alignedW);
        }
        m_d3d.GetContext()->Unmap(stgTex.Get(), 0);
        m_d3d.GetContext()->CopyResource(defaultTex.Get(), stgTex.Get());
    }

    m_blackNv12Tex = defaultTex;
    m_blackNv12W = alignedW;
    m_blackNv12H = alignedH;
    return m_blackNv12Tex.Get();
}

void AppController::ShowMacroToast(const std::wstring& wideMsg, const std::string& utf8Msg) {
    {
        std::lock_guard<std::mutex> tLock(m_toastMutex);
        m_toastWide = wideMsg;
        m_toastUtf8 = utf8Msg;
        m_toastExpireTickMs = ::GetTickCount64() + 2600ULL;
    }
    HWND hwnd = m_shell.GetHwnd();
    if (hwnd) {
        if (::GetWindowThreadProcessId(hwnd, nullptr) == ::GetCurrentThreadId()) {
            ::SetTimer(hwnd, kOsdTimerId, 250, nullptr);
            UpdateOsdOverlay();
            return;
        }
        ::PostMessageW(hwnd, kMsgRefreshOsd, 1, 0);
        return;
    }
    UpdateOsdOverlay();
}

void AppController::ToggleSpeedMultiplier(int targetSpeed) {
    const RecordState st = m_recordState.load(std::memory_order_acquire);
    if (st != RecordState::Recording && st != RecordState::Paused) {
        if (m_cfg.playHotkeySounds) {
            m_soundCues.PlayNotRecording();
        }
        ShowMacroToast(L"Önce kaydı başlatın (F9)", "Önce kaydı başlatın (F9)");
        return;
    }
    const int clampedTarget = (targetSpeed == 4) ? 4 : 2;
    const int cur = m_speedMultiplier.load(std::memory_order_acquire);
    const int next = (cur == clampedTarget) ? 1 : clampedTarget;

    const int64_t nowQpc = QueryQpcNow();
    const int64_t startQpc = m_recStartQpc.load(std::memory_order_acquire);
    const int64_t pausedQpc = m_recPausedAccumQpc.load(std::memory_order_acquire);
    const int64_t pausedNow = (st == RecordState::Paused)
        ? (std::max)(0LL, nowQpc - m_recPauseEnteredQpc.load(std::memory_order_acquire))
        : 0LL;
    const int64_t effNow = (std::max)(0LL, nowQpc - startQpc - pausedQpc - pausedNow);
    {
        std::lock_guard<std::mutex> tlLock(m_timelineMutex);
        const int64_t deltaTicks = (std::max)(0LL, effNow - m_tlLastRealQpc);
        m_tlAccumOut100ns += TicksTo100Ns(deltaTicks, m_qpcFreq) / (std::max)(1, m_tlSpeed);
        m_tlLastRealQpc = effNow;
        m_tlSpeed = next;
    }
    m_speedMultiplier.store(next, std::memory_order_release);

    if (m_cfg.playHotkeySounds) {
        if (next > 1) {
            m_soundCues.PlaySpeedOn(next);
        } else {
            m_soundCues.PlayMacroOff();
        }
    }

    if (next == 4) {
        ShowMacroToast(L"4x Hızlandırma: AÇIK", "4x Hızlandırma: AÇIK");
    } else if (next == 2) {
        ShowMacroToast(L"2x Hızlandırma: AÇIK", "2x Hızlandırma: AÇIK");
    } else {
        ShowMacroToast(L"Normal Hız (1x)", "Normal Hız (1x)");
    }
}

void AppController::TrimLastSeconds(int seconds) {
    if (m_recordState.load(std::memory_order_acquire) != RecordState::Recording) {
        if (m_cfg.playHotkeySounds) {
            m_soundCues.PlayNotRecording();
        }
        ShowMacroToast(L"Önce kaydı başlatın (F9)", "Önce kaydı başlatın (F9)");
        return;
    }
    const int clampedSec = (std::clamp)(seconds, 1, 60);
    const int64_t nowOut = MapRealQpcToOutput100ns(QueryQpcNow());
    const int64_t reqDur = static_cast<int64_t>(clampedSec) * 10000000LL;
    int64_t remaining = reqDur;
    double totalTrimSec = 0.0;

    {
        std::lock_guard<std::mutex> cLock(m_cutMutex);
        auto mergeCuts = [](std::vector<CutInterval100ns>& intervals) {
            std::sort(intervals.begin(), intervals.end(), [](const CutInterval100ns& a, const CutInterval100ns& b) {
                return (a.start100ns != b.start100ns) ? (a.start100ns < b.start100ns) : (a.end100ns < b.end100ns);
            });
            std::vector<CutInterval100ns> merged;
            for (const auto& iv : intervals) {
                if (iv.end100ns <= iv.start100ns) {
                    continue;
                }
                if (merged.empty() || iv.start100ns > merged.back().end100ns) {
                    merged.push_back(iv);
                } else {
                    merged.back().end100ns = (std::max)(merged.back().end100ns, iv.end100ns);
                }
            }
            intervals.swap(merged);
        };

        mergeCuts(m_cutIntervals);

        // Walk backward over kept spans to avoid re-cutting previously trimmed segments.
        int64_t cursor = nowOut;
        int idx = static_cast<int>(m_cutIntervals.size()) - 1;
        while (idx >= 0 && m_cutIntervals[idx].start100ns >= cursor) {
            --idx;
        }
        std::vector<CutInterval100ns> newCuts;
        while (remaining > 0 && cursor > 0) {
            if (idx >= 0 && m_cutIntervals[idx].end100ns > cursor) {
                cursor = m_cutIntervals[idx].start100ns;
                --idx;
                continue;
            }
            const int64_t keptFloor = (idx >= 0) ? m_cutIntervals[idx].end100ns : 0LL;
            const int64_t keptSpan = cursor - keptFloor;
            if (keptSpan <= 0) {
                if (idx >= 0) {
                    cursor = m_cutIntervals[idx].start100ns;
                    --idx;
                } else {
                    break;
                }
                continue;
            }
            const int64_t take = (std::min)(remaining, keptSpan);
            newCuts.push_back(CutInterval100ns{ cursor - take, cursor });
            remaining -= take;
            cursor -= take;
        }

        for (const auto& nc : newCuts) {
            m_cutIntervals.push_back(nc);
        }
        mergeCuts(m_cutIntervals);

        int64_t totalCut = 0;
        for (const auto& c : m_cutIntervals) {
            totalCut += (c.end100ns - c.start100ns);
        }
        m_totalTrimmed100ns = totalCut;
        totalTrimSec = static_cast<double>(totalCut) / 10000000.0;
    }

    const double actualCutSec = static_cast<double>(reqDur - remaining) / 10000000.0;
    if (actualCutSec < 0.05) {
        ShowMacroToast(L"Kırpılacak kayıt yok", "Kırpılacak kayıt yok");
        return;
    }

    m_encoder.RequestKeyFrame();
    if (m_cfg.playHotkeySounds) {
        m_soundCues.PlayTrim();
    }

    wchar_t wMsg[96]{};
    std::swprintf(
        wMsg,
        sizeof(wMsg) / sizeof(wMsg[0]),
        L"Son %.1f sn kırpıldı (Toplam: %.1f sn)",
        actualCutSec,
        totalTrimSec);
    ShowMacroToast(wMsg, ObsTheme::WideToUtf8(wMsg));
}

void AppController::RequestInstantScreenshot() {
    m_screenshotRequested.store(true, std::memory_order_release);
}

void AppController::AddChapterBookmark() {
    const RecordState st = m_recordState.load(std::memory_order_acquire);
    if (st != RecordState::Recording && st != RecordState::Paused) {
        if (m_cfg.playHotkeySounds) {
            m_soundCues.PlayNotRecording();
        }
        ShowMacroToast(L"Önce kaydı başlatın (F9)", "Önce kaydı başlatın (F9)");
        return;
    }
    const int64_t refQpc = (st == RecordState::Paused)
        ? m_recPauseEnteredQpc.load(std::memory_order_acquire)
        : QueryQpcNow();
    const int64_t rawOut = MapRealQpcToOutput100ns(refQpc);
    size_t count = 0;
    int64_t totalCut = 0;
    {
        std::lock_guard<std::mutex> cLock(m_cutMutex);
        m_bookmarkSec.push_back(static_cast<double>(rawOut) / 10000000.0);
        count = m_bookmarkSec.size();
        totalCut = m_totalTrimmed100ns;
    }

    const double dispSec = static_cast<double>((std::max)(0LL, rawOut - totalCut)) / 10000000.0;
    if (m_cfg.playHotkeySounds) {
        m_soundCues.PlayMacroOn();
    }
    const std::string stamp = FormatChapterTimestamp(dispSec);
    const std::string utf8Msg = "İşaret #" + std::to_string(count) + " (" + stamp + ")";
    ShowMacroToast(Utf8ToWide(utf8Msg), utf8Msg);
}

void AppController::SplitRecordingNow() {
    const RecordState st = m_recordState.load(std::memory_order_acquire);
    if (st != RecordState::Recording && st != RecordState::Paused) {
        if (m_cfg.playHotkeySounds) {
            m_soundCues.PlayNotRecording();
        }
        ShowMacroToast(L"Önce kaydı başlatın (F9)", "Önce kaydı başlatın (F9)");
        return;
    }
    StopRecording();
    WaitForPendingFinalize();
    StartRecording();
    if (m_recordState.load(std::memory_order_acquire) == RecordState::Recording) {
        ShowMacroToast(L"Kayıt bölündü -> yeni dosya", "Kayıt bölündü -> yeni dosya");
    }
}

void AppController::ToggleStudioVoiceHotkey() {
    m_cfg.studioVoiceEnabled = !m_cfg.studioVoiceEnabled;
    SyncAudioDsp();
    SaveConfig(m_cfg);
    if (m_cfg.playHotkeySounds) {
        if (m_cfg.studioVoiceEnabled) {
            m_soundCues.PlayMacroOn();
        } else {
            m_soundCues.PlayMacroOff();
        }
    }
    if (m_cfg.studioVoiceEnabled) {
        ShowMacroToast(L"Stüdyo Ses Modu: AÇIK", "Stüdyo Ses Modu: AÇIK");
    } else {
        ShowMacroToast(L"Stüdyo Ses Modu: KAPALI", "Stüdyo Ses Modu: KAPALI");
    }
}

void AppController::TogglePrivacyBlackout() {
    const bool next = !m_privacyBlackout.load(std::memory_order_acquire);
    m_privacyBlackout.store(next, std::memory_order_release);
    if (m_cfg.playHotkeySounds) {
        if (next) {
            m_soundCues.PlayMacroOn();
        } else {
            m_soundCues.PlayMacroOff();
        }
    }
    if (next) {
        ShowMacroToast(L"Gizlilik Ekranı: AÇIK", "Gizlilik Ekranı: AÇIK");
    } else {
        ShowMacroToast(L"Gizlilik Ekranı: KAPALI", "Gizlilik Ekranı: KAPALI");
    }
}

void AppController::AddImageOverlayDialog() {
    std::wstring chosenPath;
    if (!BrowseForImageFile(m_shell.GetHwnd(), chosenPath) || chosenPath.empty()) {
        return;
    }

    uint32_t imgW = 1920;
    uint32_t imgH = 1080;
    SceneOverlayManager::ProbeImageDimensions(chosenPath, imgW, imgH);

    SceneOverlayConfig ov;
    ov.id = (std::max)(1u, m_cfg.nextOverlayId++);
    ov.type = OverlaySourceType::Image;
    std::filesystem::path p(chosenPath);
    ov.name = p.filename().wstring();
    if (ov.name.empty()) {
        ov.name = L"Görsel Katmanı";
    }
    ov.pathOrSymLink = chosenPath;

    const float canvasAspect = (m_cfg.outputHeight > 0 && m_cfg.outputWidth > 0)
        ? (static_cast<float>(m_cfg.outputWidth) / static_cast<float>(m_cfg.outputHeight))
        : (16.0f / 9.0f);
    ov.aspect = (imgH > 0 && imgW > 0)
        ? (static_cast<float>(imgW) / static_cast<float>(imgH))
        : (16.0f / 9.0f);
    ov.normW = 0.28f;
    ov.normH = std::clamp(ov.normW * canvasAspect / (std::max)(0.1f, ov.aspect), 0.06f, 0.85f);
    ov.normX = std::clamp(0.96f - ov.normW, 0.02f, 0.98f - ov.normW);
    ov.normY = std::clamp(0.94f - ov.normH, 0.02f, 0.98f - ov.normH);
    ov.opacity = 1.0f;
    ov.visible = true;
    ov.locked = false;
    ov.mirrorX = false;

    m_cfg.overlays.push_back(std::move(ov));
    m_sceneOverlays.SyncOverlays(m_cfg.overlays);
    SaveConfig(m_cfg);
}

void AppController::ToggleVirtualCam() {
    if (m_vcam.IsRunning()) {
        m_vcam.Stop();
        m_cfg.virtualCamEnabled = false;
        {
            std::lock_guard<std::mutex> sLock(m_statusMutex);
            m_lastError.clear();
        }
        SaveConfig(m_cfg);
        return;
    }

    std::string err;
    if (m_vcam.Start(&m_d3d, err)) {
        m_cfg.virtualCamEnabled = true;
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        m_lastError.clear();
    } else {
        m_cfg.virtualCamEnabled = false;
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        m_lastError = err;
    }
    SaveConfig(m_cfg);
}

void AppController::RegisterVirtualCam(bool systemWideUac) {
    std::string err;
    if (!VirtualCamSender::RegisterVirtualCamera(systemWideUac, err)) {
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        m_lastError = err;
    } else {
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        m_lastError.clear();
    }
}

void AppController::UnregisterVirtualCam() {
    if (m_vcam.IsRunning()) {
        m_vcam.Stop();
        m_cfg.virtualCamEnabled = false;
        SaveConfig(m_cfg);
    }
    std::string err;
    if (!VirtualCamSender::UnregisterVirtualCamera(err)) {
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        m_lastError = err;
    } else {
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        m_lastError.clear();
    }
}

VirtualDevicesUiState AppController::BuildVirtualDevicesState() const {
    VirtualDevicesUiState vdev;
    vdev.vcamRegStatus = static_cast<int>(VirtualCamSender::QueryRegistrationStatus());
    vdev.vcamActive = m_vcam.IsRunning();
    vdev.vcamFramesSent = m_vcam.GetFramesSent();
    return vdev;
}

void AppController::OpenRecordingsFolder() {
    std::wstring dir = m_cfg.outputDirectory.empty() ? GetDefaultOutputDirectory() : m_cfg.outputDirectory;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    ::ShellExecuteW(m_shell.GetHwnd(), L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void AppController::PlayLastRecording() {
    std::wstring lastFile;
    {
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        lastFile = m_lastOutputFile;
    }
    if (!lastFile.empty()) {
        ::ShellExecuteW(m_shell.GetHwnd(), L"open", lastFile.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void AppController::UpdateOsdOverlay(const TelemetrySnapshot* optionalSnap) {
    const RecordState st = optionalSnap ? optionalSnap->state : m_recordState.load(std::memory_order_acquire);
    std::wstring toastW;
    {
        std::lock_guard<std::mutex> tLock(m_toastMutex);
        if (!m_toastWide.empty() && ::GetTickCount64() < m_toastExpireTickMs) {
            toastW = m_toastWide;
        } else {
            m_toastWide.clear();
            m_toastUtf8.clear();
        }
    }

    double elapsed = optionalSnap ? optionalSnap->elapsedSec : 0.0;
    if (!optionalSnap && (st == RecordState::Recording || st == RecordState::Paused)) {
        const int64_t endTick = (st == RecordState::Paused)
            ? m_recPauseEnteredQpc.load(std::memory_order_acquire)
            : QueryQpcNow();
        const int64_t out100ns = MapRealQpcToOutput100ns(endTick);
        int64_t trimmed100ns = 0;
        {
            std::lock_guard<std::mutex> cLock(m_cutMutex);
            trimmed100ns = m_totalTrimmed100ns;
        }
        elapsed = static_cast<double>((std::max)(0LL, out100ns - trimmed100ns)) / 10000000.0;
    }

    if (st == RecordState::Idle && toastW.empty() && m_shell.GetHwnd()) {
        ::KillTimer(m_shell.GetHwnd(), kOsdTimerId);
    }

    m_osd.Update(
        m_cfg.showRecordingOverlay,
        st,
        elapsed,
        m_cfg.micMuted,
        m_cfg.overlayCorner,
        m_cfg.monitorIndex,
        m_speedMultiplier.load(std::memory_order_acquire),
        m_privacyBlackout.load(std::memory_order_acquire),
        toastW);
}

void AppController::SyncAudioDsp() {
    m_audio.UpdateMicBoost(m_cfg.micGainBoostDb);
    m_audio.UpdateDspSettings(
        m_cfg.micNoiseGateEnabled,
        m_cfg.micGateOpenDb,
        m_cfg.micGateCloseDb,
        m_cfg.desktopDuckingEnabled,
        m_cfg.desktopDuckAmountDb);
    m_audio.UpdateStudioVoiceSettings(
        m_cfg.studioVoiceEnabled,
        m_cfg.micSpectralDenoise,
        m_cfg.micDenoiseStrength,
        m_cfg.micHighPass80Hz,
        m_cfg.micStudioEq,
        m_cfg.micCompressor);
}

void AppController::ApplyActiveTheme() {
    ObsTheme::ApplyThemeColors(m_cfg.theme);
    m_shell.SetDarkTitleBar(m_cfg.theme == AppTheme::Dark);
}

void AppController::HandleTrayCommand(TrayCommand cmd) {
    switch (cmd) {
        case TrayCommand::ToggleShowWindow:
            if (m_shell.IsVisible() && !m_shell.IsMinimized()) {
                m_shell.HideToTray();
            } else {
                m_shell.ShowAndFocus();
            }
            break;
        case TrayCommand::ToggleRecord:
            ToggleRecord();
            break;
        case TrayCommand::TogglePause:
            TogglePause();
            break;
        case TrayCommand::ToggleMicMute:
            ToggleMicMute();
            break;
        case TrayCommand::ToggleSpeed2x:
            ToggleSpeedMultiplier(2);
            break;
        case TrayCommand::ToggleSpeed4x:
            ToggleSpeedMultiplier(4);
            break;
        case TrayCommand::TrimLastSeconds:
            TrimLastSeconds(static_cast<int>(m_cfg.hotkeyTrimSeconds));
            break;
        case TrayCommand::TrimLast10Seconds:
            TrimLastSeconds(10);
            break;
        case TrayCommand::TakeScreenshot:
            RequestInstantScreenshot();
            break;
        case TrayCommand::AddBookmark:
            AddChapterBookmark();
            break;
        case TrayCommand::SplitRecording:
            SplitRecordingNow();
            break;
        case TrayCommand::ToggleStudioVoice:
            ToggleStudioVoiceHotkey();
            break;
        case TrayCommand::TogglePrivacyBlackout:
            TogglePrivacyBlackout();
            break;
        case TrayCommand::OpenOutputFolder:
            OpenRecordingsFolder();
            break;
        case TrayCommand::ExitApp:
            m_quitRequested.store(true, std::memory_order_release);
            ::PostQuitMessage(0);
            break;
    }
}

TelemetrySnapshot AppController::BuildTelemetrySnapshot() {
    TelemetrySnapshot snap;
    snap.state = m_recordState.load(std::memory_order_acquire);
    snap.encodedFrames = m_encodedFrames.load(std::memory_order_relaxed);
    snap.droppedFrames = m_droppedFrames.load(std::memory_order_relaxed);
    snap.actualFps = m_actualFps.load(std::memory_order_relaxed);
    snap.avgGpuScaleMs = m_avgGpuScaleMs.load(std::memory_order_relaxed);

    int64_t trimmed100ns = 0;
    uint32_t bookmarkCnt = 0;
    {
        std::lock_guard<std::mutex> cLock(m_cutMutex);
        trimmed100ns = m_totalTrimmed100ns;
        bookmarkCnt = static_cast<uint32_t>(m_bookmarkSec.size());
    }
    snap.recordingSpeedMultiplier = m_speedMultiplier.load(std::memory_order_acquire);
    snap.totalTrimmedSec = static_cast<double>(trimmed100ns) / 10000000.0;
    snap.bookmarkCount = bookmarkCnt;
    snap.privacyBlackoutActive = m_privacyBlackout.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> tLock(m_toastMutex);
        if (!m_toastUtf8.empty() && ::GetTickCount64() < m_toastExpireTickMs) {
            snap.lastMacroToast = m_toastUtf8;
        }
    }

    if (snap.state == RecordState::Recording || snap.state == RecordState::Paused) {
        const int64_t endTick = (snap.state == RecordState::Paused)
            ? m_recPauseEnteredQpc.load(std::memory_order_acquire)
            : QueryQpcNow();
        const int64_t out100ns = MapRealQpcToOutput100ns(endTick);
        snap.elapsedSec = static_cast<double>((std::max)(0LL, out100ns - trimmed100ns)) / 10000000.0;
        snap.currentRecordingBytes = ProcessTelemetry::QueryFileSizeBytes(m_activeOutputFile);
    }

    const std::wstring outDir = m_cfg.outputDirectory.empty() ? GetDefaultOutputDirectory() : m_cfg.outputDirectory;
    snap.diskFreeGB = m_procTelemetry.QueryDiskFreeGB(outDir);
    snap.micGateOpen = m_audio.IsMicGateOpen();
    snap.activeDuckGainDb = m_audio.GetActiveDuckDb();
    snap.studioVoiceActive = m_cfg.studioVoiceEnabled;
    snap.studioDenoiseGainDb = m_audio.GetStudioDenoiseReductionDb();
    snap.micMonitorActive = m_audio.IsMicMonitorEnabled();
    snap.virtualCamActive = m_vcam.IsRunning();

    m_procTelemetry.Sample(snap.processCpuPercent, snap.processRamMB);

    std::lock_guard<std::mutex> sLock(m_statusMutex);
    snap.activeEncoderName = m_activeEncoderName;
    snap.activeCaptureName = m_activeCaptureName;
    snap.lastError = m_lastError;
    snap.lastOutputFile = m_lastOutputFile;
    return snap;
}

void AppController::RenderMainUiFrame(
    const TelemetrySnapshot& telemetry,
    void* previewSrv,
    uint32_t previewW,
    uint32_t previewH) {
    m_hotkeysTray.SetSuspended(m_mainWindow.IsListeningHotkey());
    const MeterSnapshot desktopMeter = m_audio.GetDesktopMeter().Load();
    const MeterSnapshot micMeter = m_audio.GetMicMeter().Load();

    MainWindowCallbacks cb;
    cb.onStartStopRecord = [this]() { ToggleRecord(); };
    cb.onPauseResumeRecord = [this]() { TogglePause(); };
    cb.onOpenRecordingsFolder = [this]() { OpenRecordingsFolder(); };
    cb.onPlayLastRecording = [this]() { PlayLastRecording(); };
    cb.onExitRequested = [this]() {
        m_quitRequested.store(true, std::memory_order_release);
        ::PostQuitMessage(0);
    };
    cb.onApplyPreset = [this](QualityPreset preset) {
        if (m_recordState.load(std::memory_order_acquire) != RecordState::Idle) {
            return;
        }
        ApplyQualityPreset(m_cfg, preset);
        {
            std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
            m_workerCfgSnapshot = m_cfg;
        }
        {
            std::lock_guard<std::mutex> sLock(m_statusMutex);
            m_activeEncoderName = MFEncoder::ProbeHardwareEncoderName(m_cfg.codec);
        }
        m_captureReconfigRequested.store(true, std::memory_order_release);
        SaveConfig(m_cfg);
    };
    cb.onCaptureSettingsChanged = [this]() {
        const bool sameTopology =
            (m_workerCfgSnapshot.captureMode == m_cfg.captureMode &&
             m_workerCfgSnapshot.monitorIndex == m_cfg.monitorIndex &&
             m_workerCfgSnapshot.targetHwnd == m_cfg.targetHwnd &&
             m_workerCfgSnapshot.targetWindowTitle == m_cfg.targetWindowTitle &&
             m_workerCfgSnapshot.outputWidth == m_cfg.outputWidth &&
             m_workerCfgSnapshot.outputHeight == m_cfg.outputHeight &&
             m_workerCfgSnapshot.fps == m_cfg.fps);
        {
            std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
            m_workerCfgSnapshot = m_cfg;
        }
        if (sameTopology) {
            m_cursorSettingDirty.store(true, std::memory_order_release);
        } else if (m_recordState.load(std::memory_order_acquire) == RecordState::Idle) {
            m_captureReconfigRequested.store(true, std::memory_order_release);
        }
        m_gpuScaler.SetPreviewMaxWidth(PreviewQualityMaxWidth(m_cfg.previewQuality));
        UpdateOsdOverlay();
        SaveConfig(m_cfg);
    };
    cb.onAudioLevelsChanged = [this]() {
        m_audio.UpdateLevels(m_cfg.desktopVolume, m_cfg.desktopMuted, m_cfg.micVolume, m_cfg.micMuted);
        UpdateOsdOverlay();
        SaveConfig(m_cfg);
    };
    cb.onAudioDspChanged = [this]() {
        SyncAudioDsp();
        SaveConfig(m_cfg);
    };
    cb.onLayoutChanged = [this]() {
        SaveConfig(m_cfg);
    };
    cb.onThemeChanged = [this]() {
        ApplyActiveTheme();
        SaveConfig(m_cfg);
    };
    cb.onOnboardingCompleted = [this]() {
        ApplyActiveTheme();
        SyncAudioDsp();
        m_hotkeysTray.UpdateHotkeys(m_cfg);
        m_gpuScaler.SetPreviewMaxWidth(PreviewQualityMaxWidth(m_cfg.previewQuality));
        {
            std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
            m_workerCfgSnapshot = m_cfg;
        }
        if (m_recordState.load(std::memory_order_acquire) == RecordState::Idle) {
            {
                std::lock_guard<std::mutex> sLock(m_statusMutex);
                m_activeEncoderName = MFEncoder::ProbeHardwareEncoderName(m_cfg.codec);
            }
            m_captureReconfigRequested.store(true, std::memory_order_release);
        }
        UpdateOsdOverlay();
        SaveConfig(m_cfg);
    };
    cb.onRefreshDevices = [this]() {
        RefreshDevices();
    };
    cb.onApplySettings = [this](const AppConfig& updatedCfg) {
        const AppConfig oldCfg = m_cfg;
        m_cfg = updatedCfg;
        if (oldCfg.theme != m_cfg.theme) {
            ApplyActiveTheme();
        }
        m_audio.UpdateLevels(m_cfg.desktopVolume, m_cfg.desktopMuted, m_cfg.micVolume, m_cfg.micMuted);
        SyncAudioDsp();

        m_hotkeysTray.UpdateHotkeys(m_cfg);
        m_gpuScaler.SetPreviewMaxWidth(PreviewQualityMaxWidth(m_cfg.previewQuality));
        m_sceneOverlays.SyncOverlays(m_cfg.overlays);

        const bool audioDeviceChanged =
            (oldCfg.desktopDeviceId != m_cfg.desktopDeviceId ||
             oldCfg.micDeviceId != m_cfg.micDeviceId ||
             oldCfg.captureDesktopAudio != m_cfg.captureDesktopAudio ||
             oldCfg.captureMicAudio != m_cfg.captureMicAudio);
        if (audioDeviceChanged) {
            std::string audioErr;
            if (!m_audio.RestartDevices(m_cfg, audioErr)) {
                std::lock_guard<std::mutex> sLock(m_statusMutex);
                m_lastError = audioErr;
            }
        }

        const bool captureChanged =
            (oldCfg.captureMode != m_cfg.captureMode ||
             oldCfg.monitorIndex != m_cfg.monitorIndex ||
             oldCfg.targetHwnd != m_cfg.targetHwnd ||
             oldCfg.targetWindowTitle != m_cfg.targetWindowTitle ||
             oldCfg.outputWidth != m_cfg.outputWidth ||
             oldCfg.outputHeight != m_cfg.outputHeight ||
             oldCfg.fps != m_cfg.fps);
        {
            std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
            m_workerCfgSnapshot = m_cfg;
        }
        if (captureChanged && m_recordState.load(std::memory_order_acquire) == RecordState::Idle) {
            m_captureReconfigRequested.store(true, std::memory_order_release);
        } else if (oldCfg.captureCursor != m_cfg.captureCursor) {
            m_cursorSettingDirty.store(true, std::memory_order_release);
        }

        if (m_recordState.load(std::memory_order_acquire) == RecordState::Idle) {
            std::lock_guard<std::mutex> sLock(m_statusMutex);
            m_activeEncoderName = MFEncoder::ProbeHardwareEncoderName(m_cfg.codec);
        }

        UpdateOsdOverlay();
        SaveConfig(m_cfg);
    };
    cb.onBrowseOutputFolder = [this]() {
        std::wstring chosen = m_cfg.outputDirectory;
        if (BrowseForFolder(m_shell.GetHwnd(), chosen, L"Kayıt Klasörü Seç")) {
            m_cfg.outputDirectory = chosen;
            m_mainWindow.NotifyOutputFolderBrowsed(chosen);
            SaveConfig(m_cfg);
        }
    };
    cb.onToggleVirtualCam = [this]() { ToggleVirtualCam(); };
    cb.onRegisterVirtualCam = [this](bool systemWideUac) { RegisterVirtualCam(systemWideUac); };
    cb.onUnregisterVirtualCam = [this]() { UnregisterVirtualCam(); };
    cb.onOverlaysChanged = [this]() {
        m_sceneOverlays.SyncOverlays(m_cfg.overlays);
        SaveConfig(m_cfg);
    };
    cb.onAddImageOverlay = [this]() {
        AddImageOverlayDialog();
    };
    cb.onSetMicMonitor = [this](bool enabled, std::string& outError) -> bool {
        if (enabled && m_recordState.load(std::memory_order_acquire) != RecordState::Idle) {
            outError = "Kayit sirasinda ses testi acilamaz.";
            return false;
        }
        return m_audio.SetMicMonitorEnabled(enabled, &outError);
    };
    cb.onPreviewAudioSettings = [this](const AppConfig& draftCfg) {
        (void)m_audio.ApplyLiveAudioConfig(draftCfg);
    };
    cb.onRevertAudioPreview = [this]() {
        (void)m_audio.ApplyLiveAudioConfig(m_cfg);
    };

    m_mainWindow.Render(
        m_cfg,
        telemetry,
        m_devices,
        BuildVirtualDevicesState(),
        desktopMeter,
        micMeter,
        previewSrv,
        previewW,
        previewH,
        m_fonts,
        cb);
}

int AppController::RunGui(HINSTANCE hInst) {
    ScopedStaCom staCom;
    m_qpcFreq = QueryQpcFrequency();

    LoadConfig(m_cfg);
    m_activeEncoderName = MFEncoder::ProbeHardwareEncoderName(m_cfg.codec);

    std::string err;
    if (!m_d3d.Initialize(err)) {
        const std::wstring wErr = Utf8ToWide("Direct3D 11 baslatilamadi: " + err);
        ::MessageBoxW(nullptr, wErr.c_str(), L"OBS-Lite Hata", MB_OK | MB_ICONERROR);
        return 1;
    }

    // Override low (-1) GPU priority so VideoProcessor/QSV never starves behind fullscreen 3D games on UHD 620.
    if (IDXGIDevice* dxgiDev = m_d3d.GetDXGIDevice()) {
        if (FAILED(dxgiDev->SetGPUThreadPriority(1))) {
            (void)dxgiDev->SetGPUThreadPriority(0);
        }
    }

    m_encoder.SetD3DContext(m_d3d.GetDevice(), m_d3d.GetContext(), m_d3d.GetMFDeviceManager());

    auto initTheme = [this]() {
        const float dpiScale = QueryDpiScaleForWindow(m_shell.GetHwnd());
        ObsTheme::LoadFontsAndApplyStyle(m_fonts, dpiScale, m_cfg.theme);
    };

    if (!m_shell.Create(hInst, m_d3d.GetDevice(), m_d3d.GetContext(), 1200, 760, false, initTheme, err)) {
        const std::wstring wErr = Utf8ToWide("Pencere olusturulamadi: " + err);
        ::MessageBoxW(nullptr, wErr.c_str(), L"OBS-Lite Hata", MB_OK | MB_ICONERROR);
        return 1;
    }

    m_shell.SetContextLockCallback([this]() { return m_d3d.LockContext(); });
    m_shell.SetDarkTitleBar(m_cfg.theme == AppTheme::Dark);
    RefreshDevices();
    m_gpuScaler.SetPreviewMaxWidth(PreviewQualityMaxWidth(m_cfg.previewQuality));
    {
        std::string ovErr;
        m_sceneOverlays.Initialize(&m_d3d, ovErr);
        m_sceneOverlays.SyncOverlays(m_cfg.overlays);
    }
    if (!m_cfg.onboardingCompleted) {
        std::string primaryMonDesc = "Birincil Ekran";
        if (!m_devices.monitors.empty()) {
            const auto& m = m_devices.monitors[0];
            char monBuf[96]{};
            std::snprintf(monBuf, sizeof(monBuf), "%ux%u", m.width, m.height);
            primaryMonDesc = monBuf;
        }
        m_mainWindow.OpenWelcome(m_cfg, m_activeEncoderName, primaryMonDesc);
    }
    m_osd.Initialize(hInst);

    {
        std::lock_guard<std::mutex> lk(m_cfgSyncMutex);
        m_workerCfgSnapshot = m_cfg;
    }

    m_hotkeysTray.Initialize(m_shell.GetHwnd(), m_shell.GetAppIcon(), m_cfg, [this](TrayCommand cmd) {
        HandleTrayCommand(cmd);
    });
    m_soundCues.SetCueNotifyCallback([this](float f1Hz, float f2Hz, uint32_t durationMs) {
        m_audio.NotifyPrivateCuePlaying(f1Hz, f2Hz, durationMs);
    });

    m_shell.SetCallbacks(
        [this]() -> bool {
            StopRecording();
            WaitForPendingFinalize();
            return true;
        },
        [this](UINT msg, WPARAM wParam, LPARAM lParam) -> bool {
            if (msg == WM_TIMER && wParam == kOsdTimerId) {
                UpdateOsdOverlay();
                return true;
            }
            if (msg == kMsgRefreshOsd) {
                if (wParam != 0 && m_shell.GetHwnd()) {
                    ::SetTimer(m_shell.GetHwnd(), kOsdTimerId, 250, nullptr);
                }
                UpdateOsdOverlay();
                return true;
            }
            return m_hotkeysTray.HandleMessage(msg, wParam, lParam);
        });

    std::string audioErr;
    if (!StartAudioEngine(audioErr)) {
        std::lock_guard<std::mutex> sLock(m_statusMutex);
        m_lastError = audioErr;
    }
    SyncAudioDsp();

    m_appRunning.store(true, std::memory_order_release);
    m_captureReconfigRequested.store(true, std::memory_order_release);
    m_encodeThread = std::thread(&AppController::VideoEncodeWorkerLoop, this);
    m_captureThread = std::thread(&AppController::CaptureWorkerLoop, this);

    bool quit = false;
    while (!quit && !m_quitRequested.load(std::memory_order_acquire)) {
        const RecordState st = m_recordState.load(std::memory_order_acquire);
        const bool isRecording = (st == RecordState::Recording);
        const bool isPaused = (st == RecordState::Paused);
        const bool winActive = m_shell.IsVisible() && !m_shell.IsMinimized();
        const bool previewDesired =
            winActive && m_cfg.previewEnabled && !((isRecording || isPaused) && m_cfg.autoPausePreviewOnRecord);
        m_previewRenderDesired.store(previewDesired, std::memory_order_release);

        // True 0% CPU standby when window is hidden/minimized and not recording or driving Virtual Camera.
        const bool keepCaptureForVcam = m_vcam.IsRunning();
        m_audio.SetStandby(!winActive && st == RecordState::Idle);

        const bool lowPowerWait = !winActive || !previewDesired;
        const uint32_t maxWaitMs = !winActive
            ? (keepCaptureForVcam ? 500u : INFINITE)
            : (previewDesired ? 15u : 33u);

        if (!m_shell.PumpMessages(quit, lowPowerWait, maxWaitMs) || quit || m_quitRequested.load(std::memory_order_acquire)) {
            break;
        }

        if (!winActive) {
            continue;
        }

        const TelemetrySnapshot telemetry = BuildTelemetrySnapshot();

        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> pinnedPreviewSrv;
        uint32_t previewW = 0;
        uint32_t previewH = 0;
        if (previewDesired) {
            pinnedPreviewSrv = m_gpuScaler.GetPreviewSrvRef();
            previewW = m_gpuScaler.GetPreviewWidth();
            previewH = m_gpuScaler.GetPreviewHeight();
        }

        m_shell.BeginImGuiFrame();
        RenderMainUiFrame(telemetry, pinnedPreviewSrv.Get(), previewW, previewH);
        m_shell.RenderAndPresent(
            previewDesired,
            isRecording || isPaused,
            ObsTheme::BgWindow.x,
            ObsTheme::BgWindow.y,
            ObsTheme::BgWindow.z);
    }

    StopRecording();
    WaitForPendingFinalize();
    m_audio.SetStandby(false);
    m_appRunning.store(false, std::memory_order_release);
    m_videoQueueCv.notify_all();
    if (m_captureThread.joinable()) {
        m_captureThread.join();
    }
    if (m_encodeThread.joinable()) {
        m_encodeThread.join();
    }
    m_vcam.Stop();

    SaveConfig(m_cfg);
    if (m_shell.GetHwnd()) {
        ::KillTimer(m_shell.GetHwnd(), kOsdTimerId);
    }
    m_soundCues.Shutdown();
    m_audio.Stop();
    m_osd.Shutdown();
    m_hotkeysTray.Shutdown();
    m_sceneOverlays.Shutdown();
    m_gpuScaler.Shutdown();
    m_shell.Destroy();
    m_d3d.Shutdown();
    return 0;
}

int AppController::RunScreenshotMode(
    HINSTANCE hInst,
    const std::wstring& outPngPath,
    ScreenshotPreset preset,
    float dpiScale) {
    ScopedStaCom staCom;
    LoadConfig(m_cfg);
    m_cfg.theme = (preset == ScreenshotPreset::MainLight) ? AppTheme::Light : AppTheme::Dark;

    dpiScale = std::clamp(dpiScale, 0.75f, 2.5f);
    const uint32_t kShotW = (std::min)(1800u, static_cast<uint32_t>(std::lround(1200.0f * dpiScale)));
    const uint32_t kShotH = (std::min)(1020u, static_cast<uint32_t>(std::lround(760.0f * dpiScale)));

    std::string err;
    if (!m_d3d.Initialize(err)) {
        return 1;
    }

    auto initTheme = [this, dpiScale]() {
        ObsTheme::LoadFontsAndApplyStyle(m_fonts, dpiScale, m_cfg.theme);
    };

    if (!m_shell.Create(hInst, m_d3d.GetDevice(), m_d3d.GetContext(), kShotW, kShotH, true, initTheme, err)) {
        return 1;
    }
    m_shell.SetDarkTitleBar(m_cfg.theme == AppTheme::Dark);

    RefreshDevices();

    TelemetrySnapshot snap;
    snap.state = RecordState::Idle;
    snap.elapsedSec = 0.0;
    snap.actualFps = 60.00;
    snap.processCpuPercent = 0.8f;
    snap.processRamMB = 24.0f;
    snap.avgGpuScaleMs = 0.42;
    snap.diskFreeGB = 128.4;
    snap.micGateOpen = true;
    snap.activeDuckGainDb = 0.0f;
    snap.studioVoiceActive = true;
    snap.studioDenoiseGainDb = -14.2f;
    snap.activeEncoderName = MFEncoder::ProbeHardwareEncoderName(m_cfg.codec);
    snap.activeCaptureName = "DXGI DDA";

    VirtualDevicesUiState vdev;
    vdev.vcamRegStatus = static_cast<int>(VirtualCamSender::QueryRegistrationStatus());

    switch (preset) {
        case ScreenshotPreset::SettingsStudioAudio:
            m_cfg.studioVoiceEnabled = true;
            m_cfg.micSpectralDenoise = true;
            m_cfg.micDenoiseStrength = 0.80f;
            m_mainWindow.OpenSettings(m_cfg, SettingsCategory::Audio);
            break;
        case ScreenshotPreset::SettingsVideo4k:
            m_cfg.outputWidth = 3840;
            m_cfg.outputHeight = 2160;
            m_cfg.fps = 60;
            m_mainWindow.OpenSettings(m_cfg, SettingsCategory::Video);
            break;
        case ScreenshotPreset::SettingsVirtualDevices:
            m_cfg.studioVoiceEnabled = true;
            if (vdev.vcamRegStatus == 0) {
                vdev.vcamRegStatus = 1;
            }
            vdev.vcamActive = true;
            vdev.vcamFramesSent = 420;
            snap.virtualCamActive = true;
            m_mainWindow.OpenSettings(m_cfg, SettingsCategory::VirtualDevices);
            break;
        case ScreenshotPreset::StatsWindow:
            m_cfg.studioVoiceEnabled = true;
            snap.state = RecordState::Recording;
            snap.elapsedSec = 142.0;
            snap.encodedFrames = 8520;
            snap.droppedFrames = 0;
            snap.currentRecordingBytes = 152ULL * 1024ULL * 1024ULL;
            m_mainWindow.SetStatsWindowOpen(true);
            break;
        case ScreenshotPreset::WelcomeModal: {
            m_cfg.studioVoiceEnabled = true;
            m_cfg.liveMacrosEnabled = false;
            std::string monDesc = "1920x1080";
            if (!m_devices.monitors.empty()) {
                char mb[64]{};
                std::snprintf(mb, sizeof(mb), "%ux%u", m_devices.monitors[0].width, m_devices.monitors[0].height);
                monDesc = mb;
            }
            m_mainWindow.OpenWelcome(m_cfg, snap.activeEncoderName, monDesc);
            break;
        }
        case ScreenshotPreset::SettingsHotkeys:
            m_cfg.liveMacrosEnabled = false;
            m_mainWindow.OpenSettings(m_cfg, SettingsCategory::Hotkeys);
            break;
        case ScreenshotPreset::MainLight:
        case ScreenshotPreset::Main:
        default:
            m_cfg.studioVoiceEnabled = true;
            break;
    }

    MeterSnapshot demoDesk{ -16.5f, -18.2f, -21.4f, -23.0f };
    MeterSnapshot demoMic{ -11.8f, -12.1f, -17.5f, -17.9f };

    Microsoft::WRL::ComPtr<ID3D11Texture2D> demoTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> demoSrv;
    {
        constexpr uint32_t w = 640;
        constexpr uint32_t h = 360;
        std::vector<uint32_t> pixels(static_cast<size_t>(w) * h);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t r = 24, g = 34, b = 46;
                if (y > h * 58 / 100) {
                    const uint32_t bx = (x / 24 + y / 24) & 1u;
                    r = bx ? 38 : 34;
                    g = bx ? 58 : 50;
                    b = bx ? 36 : 32;
                } else {
                    const float t = static_cast<float>(y) / static_cast<float>(h * 58 / 100);
                    r = static_cast<uint8_t>(26 + t * 24);
                    g = static_cast<uint8_t>(38 + t * 30);
                    b = static_cast<uint8_t>(58 + t * 34);
                }
                pixels[static_cast<size_t>(y) * w + x] = (0xFFu << 24) | (static_cast<uint32_t>(r) << 16) |
                    (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
            }
        }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc = {1, 0};
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA srd{};
        srd.pSysMem = pixels.data();
        srd.SysMemPitch = w * 4;
        if (SUCCEEDED(m_d3d.GetDevice()->CreateTexture2D(&td, &srd, &demoTex)) && demoTex) {
            m_d3d.GetDevice()->CreateShaderResourceView(demoTex.Get(), nullptr, &demoSrv);
        }
    }

    void* activePreviewSrv = demoSrv.Get();
    uint32_t activePreviewW = 640;
    uint32_t activePreviewH = 360;
    {
        DxgiCapture liveProbe(&m_d3d);
        std::string capErr;
        if (liveProbe.Initialize(m_cfg, capErr)) {
            CapturedFrame cf{};
            if (liveProbe.AcquireNextFrame(50, cf) && cf.texture) {
                if (m_gpuScaler.Initialize(&m_d3d, cf.width, cf.height, m_cfg.outputWidth, m_cfg.outputHeight, capErr) &&
                    m_gpuScaler.UpdatePreview(cf.texture) &&
                    m_gpuScaler.GetPreviewSrv()) {
                    activePreviewSrv = m_gpuScaler.GetPreviewSrv();
                    activePreviewW = m_gpuScaler.GetPreviewWidth();
                    activePreviewH = m_gpuScaler.GetPreviewHeight();
                }
                liveProbe.ReleaseFrame();
            }
            liveProbe.Shutdown();
        }
    }

    MainWindowCallbacks noopCb;
    bool rendered = m_shell.RenderOffscreenToPng(
        kShotW,
        kShotH,
        outPngPath,
        [&]() {
            m_mainWindow.Render(
                m_cfg,
                snap,
                m_devices,
                vdev,
                demoDesk,
                demoMic,
                activePreviewSrv,
                activePreviewW,
                activePreviewH,
                m_fonts,
                noopCb);
        },
        err);

    m_gpuScaler.Shutdown();
    m_shell.Destroy();
    m_d3d.Shutdown();
    return rendered ? 0 : 1;
}

} // namespace obslite
