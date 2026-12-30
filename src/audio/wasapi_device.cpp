#include "audio/wasapi_device.h"

#include <windows.h>
#include <initguid.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#if defined(__has_include)
#if __has_include(<audioclientactivationparams.h>)
#include <audioclientactivationparams.h>
#define OBSLITE_HAS_PROCESS_LOOPBACK 1
#endif
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace obslite {

namespace {

struct CoTaskMemWStr {
    LPWSTR ptr = nullptr;

    ~CoTaskMemWStr() {
        if (ptr != nullptr) {
            ::CoTaskMemFree(ptr);
        }
    }

    CoTaskMemWStr() = default;
    CoTaskMemWStr(const CoTaskMemWStr&) = delete;
    CoTaskMemWStr& operator=(const CoTaskMemWStr&) = delete;
};

std::string FormatHrError(const char* prefix, HRESULT hr) {
    char buf[192]{};
    std::snprintf(buf, sizeof(buf), "%s (HRESULT=0x%08lX)", prefix, static_cast<unsigned long>(hr));
    return std::string(buf);
}

std::wstring QueryDeviceFriendlyName(IMMDevice* device, const std::wstring& fallbackId) {
    if (device == nullptr) {
        return fallbackId;
    }

    ComPtr<IPropertyStore> props;
    if (FAILED(device->OpenPropertyStore(STGM_READ, props.GetAddressOf())) || !props) {
        return fallbackId;
    }

    PROPVARIANT varName;
    ::PropVariantInit(&varName);
    std::wstring result = fallbackId;
    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &varName))) {
        if (varName.vt == VT_LPWSTR && varName.pwszVal != nullptr && varName.pwszVal[0] != L'\0') {
            result.assign(varName.pwszVal);
        }
    }
    ::PropVariantClear(&varName);
    return result;
}

std::wstring QueryDeviceId(IMMDevice* device) {
    if (device == nullptr) {
        return {};
    }
    CoTaskMemWStr idStr;
    if (SUCCEEDED(device->GetId(&idStr.ptr)) && idStr.ptr != nullptr) {
        return std::wstring(idStr.ptr);
    }
    return {};
}

bool IsInvalidatedHr(HRESULT hr) {
    return hr == AUDCLNT_E_DEVICE_INVALIDATED ||
           hr == AUDCLNT_E_RESOURCES_INVALIDATED ||
           hr == AUDCLNT_E_SERVICE_NOT_RUNNING;
}

void FillCanonicalFormat(WAVEFORMATEXTENSIBLE& wfex) {
    std::memset(&wfex, 0, sizeof(wfex));
    wfex.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wfex.Format.nChannels = static_cast<WORD>(kAudioChannels);
    wfex.Format.nSamplesPerSec = kAudioSampleRate;
    wfex.Format.wBitsPerSample = 32;
    wfex.Format.nBlockAlign = static_cast<WORD>((wfex.Format.nChannels * wfex.Format.wBitsPerSample) / 8);
    wfex.Format.nAvgBytesPerSec = wfex.Format.nSamplesPerSec * wfex.Format.nBlockAlign;
    wfex.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wfex.Samples.wValidBitsPerSample = 32;
    wfex.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wfex.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
}

} // namespace

struct WasapiCaptureStream::StartupSync {
    HANDLE readyEvent = nullptr;
    bool ok = false;
    std::string error;
    std::wstring resolvedId;
    std::wstring resolvedName;
};

ScopedComApartment::ScopedComApartment(bool multithreaded) {
    m_hr = static_cast<long>(::CoInitializeEx(
        nullptr, multithreaded ? COINIT_MULTITHREADED : COINIT_APARTMENTTHREADED));
}

ScopedComApartment::~ScopedComApartment() {
    if (m_hr == S_OK || m_hr == S_FALSE) {
        ::CoUninitialize();
    }
}

bool ScopedComApartment::IsUsable() const {
    const HRESULT hr = static_cast<HRESULT>(m_hr);
    return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
}

ScopedMmcssThread::ScopedMmcssThread(const wchar_t* taskName) {
    if (taskName != nullptr) {
        DWORD taskIndex = 0;
        m_handle = ::AvSetMmThreadCharacteristicsW(taskName, &taskIndex);
    }
}

ScopedMmcssThread::~ScopedMmcssThread() {
    if (m_handle != nullptr) {
        ::AvRevertMmThreadCharacteristics(static_cast<HANDLE>(m_handle));
        m_handle = nullptr;
    }
}

std::vector<AudioDeviceInfo> EnumerateAudioDevices(bool captureDevices) {
    std::vector<AudioDeviceInfo> devices;

    ScopedComApartment comInit(true);
    if (!comInit.IsUsable()) {
        return devices;
    }

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = ::CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(enumerator.GetAddressOf()));
    if (FAILED(hr) || !enumerator) {
        return devices;
    }

    const EDataFlow flow = captureDevices ? eCapture : eRender;

    std::wstring defaultId;
    {
        ComPtr<IMMDevice> defaultDev;
        HRESULT defHr = enumerator->GetDefaultAudioEndpoint(flow, eConsole, defaultDev.GetAddressOf());
        if (FAILED(defHr) && captureDevices) {
            defHr = enumerator->GetDefaultAudioEndpoint(flow, eCommunications, defaultDev.GetAddressOf());
        }
        if (SUCCEEDED(defHr) && defaultDev) {
            defaultId = QueryDeviceId(defaultDev.Get());
        }
    }

    ComPtr<IMMDeviceCollection> collection;
    hr = enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, collection.GetAddressOf());
    if (FAILED(hr) || !collection) {
        return devices;
    }

    UINT count = 0;
    if (FAILED(collection->GetCount(&count))) {
        return devices;
    }

    devices.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(collection->Item(i, dev.GetAddressOf())) || !dev) {
            continue;
        }
        AudioDeviceInfo info;
        info.id = QueryDeviceId(dev.Get());
        if (info.id.empty()) {
            continue;
        }
        info.name = QueryDeviceFriendlyName(dev.Get(), info.id);
        info.isDefault = (!defaultId.empty() && info.id == defaultId);
        devices.push_back(std::move(info));
    }

    return devices;
}

// ============================================================================
// SpscRingBuffer
// ============================================================================

SpscRingBuffer::SpscRingBuffer()
    : m_buffer(kCapacityFrames * kAudioChannels, 0.0f) {
}

void SpscRingBuffer::Clear() {
    m_writeFrame.store(0, std::memory_order_relaxed);
    m_readFrame.store(0, std::memory_order_relaxed);
}

size_t SpscRingBuffer::PushFrames(const float* interleavedStereo, size_t frameCount) {
    if (interleavedStereo == nullptr || frameCount == 0) {
        return 0;
    }

    const uint64_t w = m_writeFrame.load(std::memory_order_relaxed);
    const uint64_t r = m_readFrame.load(std::memory_order_acquire);
    const size_t used = static_cast<size_t>(w - r);
    const size_t freeFrames = (used < kCapacityFrames) ? (kCapacityFrames - used) : 0;
    const size_t toWrite = std::min(frameCount, freeFrames);

    if (toWrite > 0) {
        const size_t startIdx = static_cast<size_t>(w & kMask);
        const size_t firstPart = std::min(toWrite, kCapacityFrames - startIdx);
        const size_t secondPart = toWrite - firstPart;

        std::memcpy(
            &m_buffer[startIdx * kAudioChannels],
            interleavedStereo,
            firstPart * kAudioChannels * sizeof(float));

        if (secondPart > 0) {
            std::memcpy(
                &m_buffer[0],
                interleavedStereo + firstPart * kAudioChannels,
                secondPart * kAudioChannels * sizeof(float));
        }

        m_writeFrame.store(w + toWrite, std::memory_order_release);
    }

    return toWrite;
}

size_t SpscRingBuffer::PushSilence(size_t frameCount) {
    if (frameCount == 0) {
        return 0;
    }

    const uint64_t w = m_writeFrame.load(std::memory_order_relaxed);
    const uint64_t r = m_readFrame.load(std::memory_order_acquire);
    const size_t used = static_cast<size_t>(w - r);
    const size_t freeFrames = (used < kCapacityFrames) ? (kCapacityFrames - used) : 0;
    const size_t toWrite = std::min(frameCount, freeFrames);

    if (toWrite > 0) {
        const size_t startIdx = static_cast<size_t>(w & kMask);
        const size_t firstPart = std::min(toWrite, kCapacityFrames - startIdx);
        const size_t secondPart = toWrite - firstPart;

        std::memset(
            &m_buffer[startIdx * kAudioChannels],
            0,
            firstPart * kAudioChannels * sizeof(float));

        if (secondPart > 0) {
            std::memset(
                &m_buffer[0],
                0,
                secondPart * kAudioChannels * sizeof(float));
        }

        m_writeFrame.store(w + toWrite, std::memory_order_release);
    }

    return toWrite;
}

size_t SpscRingBuffer::ReadFrames(float* outInterleavedStereo, size_t maxFrames) {
    if (outInterleavedStereo == nullptr || maxFrames == 0) {
        return 0;
    }

    const uint64_t r = m_readFrame.load(std::memory_order_relaxed);
    const uint64_t w = m_writeFrame.load(std::memory_order_acquire);
    const size_t avail = static_cast<size_t>(w - r);
    const size_t toRead = std::min(maxFrames, avail);

    if (toRead > 0) {
        const size_t startIdx = static_cast<size_t>(r & kMask);
        const size_t firstPart = std::min(toRead, kCapacityFrames - startIdx);
        const size_t secondPart = toRead - firstPart;

        std::memcpy(
            outInterleavedStereo,
            &m_buffer[startIdx * kAudioChannels],
            firstPart * kAudioChannels * sizeof(float));

        if (secondPart > 0) {
            std::memcpy(
                outInterleavedStereo + firstPart * kAudioChannels,
                &m_buffer[0],
                secondPart * kAudioChannels * sizeof(float));
        }

        m_readFrame.store(r + toRead, std::memory_order_release);
    }

    return toRead;
}

size_t SpscRingBuffer::SkipFrames(size_t maxFrames) {
    if (maxFrames == 0) {
        return 0;
    }

    const uint64_t r = m_readFrame.load(std::memory_order_relaxed);
    const uint64_t w = m_writeFrame.load(std::memory_order_acquire);
    const size_t avail = static_cast<size_t>(w - r);
    const size_t toSkip = std::min(maxFrames, avail);

    if (toSkip > 0) {
        m_readFrame.store(r + toSkip, std::memory_order_release);
    }

    return toSkip;
}

size_t SpscRingBuffer::AvailableFrames() const {
    const uint64_t w = m_writeFrame.load(std::memory_order_acquire);
    const uint64_t r = m_readFrame.load(std::memory_order_acquire);
    return (w >= r) ? static_cast<size_t>(w - r) : 0;
}

// ============================================================================
// WasapiCaptureStream
// ============================================================================

WasapiCaptureStream::~WasapiCaptureStream() {
    Stop();
}

bool WasapiCaptureStream::Start(const std::wstring& deviceId, bool loopback, std::string& outError) {
    Stop();

    m_ringBuffer.Clear();
    m_disconnected.store(false, std::memory_order_relaxed);
    m_selfExcluded.store(false, std::memory_order_relaxed);
    m_capturedFrames.store(0, std::memory_order_relaxed);
    m_activeDeviceId.clear();
    m_activeDeviceName.clear();

    HANDLE stopEv = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEv == nullptr) {
        outError = "Failed to create WASAPI capture stop event.";
        return false;
    }
    m_stopEvent = stopEv;

    StartupSync sync;
    sync.readyEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (sync.readyEvent == nullptr) {
        ::CloseHandle(stopEv);
        m_stopEvent = nullptr;
        outError = "Failed to create WASAPI capture startup event.";
        return false;
    }

    m_running.store(true, std::memory_order_release);
    m_thread = std::thread(&WasapiCaptureStream::CaptureThreadProc, this, deviceId, loopback, &sync);

    ::WaitForSingleObject(sync.readyEvent, INFINITE);
    ::CloseHandle(sync.readyEvent);
    sync.readyEvent = nullptr;

    if (!sync.ok) {
        outError = sync.error;
        Stop();
        return false;
    }

    m_activeDeviceId = std::move(sync.resolvedId);
    m_activeDeviceName = std::move(sync.resolvedName);
    return true;
}

void WasapiCaptureStream::Stop() {
    if (m_stopEvent != nullptr) {
        ::SetEvent(static_cast<HANDLE>(m_stopEvent));
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_stopEvent != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_stopEvent));
        m_stopEvent = nullptr;
    }
    m_running.store(false, std::memory_order_release);
}

size_t WasapiCaptureStream::ReadFrames(float* outInterleavedStereo, size_t maxFrames) {
    return m_ringBuffer.ReadFrames(outInterleavedStereo, maxFrames);
}

size_t WasapiCaptureStream::SkipFrames(size_t maxFrames) {
    return m_ringBuffer.SkipFrames(maxFrames);
}

size_t WasapiCaptureStream::AvailableFrames() const {
    return m_ringBuffer.AvailableFrames();
}

bool WasapiCaptureStream::IsRunning() const {
    return m_running.load(std::memory_order_acquire);
}

bool WasapiCaptureStream::IsDisconnected() const {
    return m_disconnected.load(std::memory_order_acquire);
}

bool WasapiCaptureStream::IsSelfExcluded() const {
    return m_selfExcluded.load(std::memory_order_acquire);
}

uint64_t WasapiCaptureStream::GetCapturedFrames() const {
    return m_capturedFrames.load(std::memory_order_relaxed);
}

std::wstring WasapiCaptureStream::GetActiveDeviceId() const {
    return m_activeDeviceId;
}

std::wstring WasapiCaptureStream::GetActiveDeviceName() const {
    return m_activeDeviceName;
}

void WasapiCaptureStream::CaptureThreadProc(const std::wstring& deviceId, bool loopback, StartupSync* sync) {
    // Signal readyEvent cleanly on any early failure path.
    auto failInit = [&](const std::string& msg) {
        sync->ok = false;
        sync->error = msg;
        m_running.store(false, std::memory_order_release);
        ::SetEvent(sync->readyEvent);
    };

    ScopedComApartment comInit(true);
    if (!comInit.IsUsable()) {
        failInit(FormatHrError("CoInitializeEx(COINIT_MULTITHREADED) failed on audio capture thread",
                               static_cast<HRESULT>(comInit.GetHResult())));
        return;
    }

    ScopedMmcssThread mmcssGuard(L"Pro Audio");

    ComPtr<IAudioClient> audioClient;
    bool usingProcessLoopback = false;
    HANDLE processPacketEvent = nullptr;
    struct PacketEventGuard {
        HANDLE* handlePtr = nullptr;
        ~PacketEventGuard() {
            if (handlePtr && *handlePtr) {
                ::CloseHandle(*handlePtr);
                *handlePtr = nullptr;
            }
        }
    } packetEventGuard{&processPacketEvent};

#ifdef OBSLITE_HAS_PROCESS_LOOPBACK
    auto isWindows11OrGreater = []() -> bool {
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return false;
        auto fn = reinterpret_cast<RtlGetVersionFn>(::GetProcAddress(ntdll, "RtlGetVersion"));
        if (!fn) return false;
        OSVERSIONINFOW osvi{};
        osvi.dwOSVersionInfoSize = sizeof(osvi);
        if (fn(&osvi) != 0) return false;
        return osvi.dwMajorVersion > 10 || (osvi.dwMajorVersion == 10 && osvi.dwBuildNumber >= 22000);
    };

    if (loopback && deviceId.empty() && isWindows11OrGreater()) {
        struct ProcessLoopbackHandler final : public IActivateAudioInterfaceCompletionHandler {
            std::atomic<LONG> refCount{1};
            HANDLE doneEvent = nullptr;
            HRESULT activateHr = E_FAIL;
            ComPtr<IAudioClient> client;

            ProcessLoopbackHandler() : doneEvent(::CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
            ~ProcessLoopbackHandler() {
                if (doneEvent) ::CloseHandle(doneEvent);
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refCount.fetch_add(1) + 1); }
            ULONG STDMETHODCALLTYPE Release() override {
                const LONG next = refCount.fetch_sub(1) - 1;
                if (next == 0) delete this;
                return static_cast<ULONG>(next);
            }
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
                if (!ppv) return E_POINTER;
                if (riid == __uuidof(IUnknown) || riid == __uuidof(IActivateAudioInterfaceCompletionHandler)) {
                    *ppv = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
                    AddRef();
                    return S_OK;
                }
                if (riid == __uuidof(IAgileObject)) {
                    *ppv = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
                    AddRef();
                    return S_OK;
                }
                *ppv = nullptr;
                return E_NOINTERFACE;
            }
            HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* op) override {
                if (op) {
                    ComPtr<IUnknown> unk;
                    HRESULT hrGet = op->GetActivateResult(&activateHr, &unk);
                    if (SUCCEEDED(hrGet) && SUCCEEDED(activateHr) && unk) {
                        (void)unk.As(&client);
                    }
                }
                if (doneEvent) ::SetEvent(doneEvent);
                return S_OK;
            }
        };

        using ActivateAudioInterfaceAsyncFn = HRESULT(WINAPI*)(
            LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*, IActivateAudioInterfaceAsyncOperation**);
        HMODULE mmdevMod = ::GetModuleHandleW(L"Mmdevapi.dll");
        if (!mmdevMod) mmdevMod = ::LoadLibraryW(L"Mmdevapi.dll");
        auto pActivate = mmdevMod
            ? reinterpret_cast<ActivateAudioInterfaceAsyncFn>(::GetProcAddress(mmdevMod, "ActivateAudioInterfaceAsync"))
            : nullptr;

        if (pActivate) {
            AUDIOCLIENT_ACTIVATION_PARAMS actParams{};
            actParams.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
            actParams.ProcessLoopbackParams.TargetProcessId = ::GetCurrentProcessId();
            actParams.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;

            PROPVARIANT activateParams{};
            activateParams.vt = VT_BLOB;
            activateParams.blob.cbSize = sizeof(actParams);
            activateParams.blob.pBlobData = reinterpret_cast<BYTE*>(&actParams);

            ComPtr<ProcessLoopbackHandler> handler;
            handler.Attach(new ProcessLoopbackHandler());
            if (handler && handler->doneEvent) {
                ComPtr<IActivateAudioInterfaceAsyncOperation> asyncOp;
                HRESULT hrAsync = pActivate(
                    VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                    __uuidof(IAudioClient),
                    &activateParams,
                    handler.Get(),
                    &asyncOp);
                if (SUCCEEDED(hrAsync) &&
                    ::WaitForSingleObject(handler->doneEvent, 1500) == WAIT_OBJECT_0 &&
                    SUCCEEDED(handler->activateHr) &&
                    handler->client) {
                    WAVEFORMATEXTENSIBLE wfex{};
                    FillCanonicalFormat(wfex);
                    const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK |
                                        AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                    processPacketEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
                    if (processPacketEvent &&
                        SUCCEEDED(handler->client->Initialize(
                            AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &wfex.Format, nullptr)) &&
                        SUCCEEDED(handler->client->SetEventHandle(processPacketEvent))) {
                        audioClient = handler->client;
                        usingProcessLoopback = true;
                        m_selfExcluded.store(true, std::memory_order_release);
                    } else if (processPacketEvent) {
                        ::CloseHandle(processPacketEvent);
                        processPacketEvent = nullptr;
                    }
                }
            }
        }
    }
#endif

    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    HRESULT hr = S_OK;

    if (!usingProcessLoopback) {
        hr = ::CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(enumerator.GetAddressOf()));
        if (FAILED(hr) || !enumerator) {
            failInit(FormatHrError("Failed to create IMMDeviceEnumerator", hr));
            return;
        }

        if (!deviceId.empty()) {
            hr = enumerator->GetDevice(deviceId.c_str(), device.GetAddressOf());
            if (FAILED(hr) || !device) {
                failInit(FormatHrError("Failed to open selected audio endpoint", hr));
                return;
            }
        } else {
            const EDataFlow flow = loopback ? eRender : eCapture;
            hr = enumerator->GetDefaultAudioEndpoint(flow, eConsole, device.GetAddressOf());
            if ((FAILED(hr) || !device) && !loopback) {
                hr = enumerator->GetDefaultAudioEndpoint(flow, eCommunications, device.GetAddressOf());
            }
            if (FAILED(hr) || !device) {
                failInit(FormatHrError(
                    loopback ? "No active default playback endpoint found for loopback"
                             : "No active default capture endpoint found for microphone",
                    hr));
                return;
            }
        }

        sync->resolvedId = QueryDeviceId(device.Get());
        sync->resolvedName = QueryDeviceFriendlyName(device.Get(), sync->resolvedId);

        hr = device->Activate(
            __uuidof(IAudioClient),
            CLSCTX_ALL,
            nullptr,
            reinterpret_cast<void**>(audioClient.GetAddressOf()));
        if (FAILED(hr) || !audioClient) {
            failInit(FormatHrError("IMMDevice::Activate(IAudioClient) failed", hr));
            return;
        }

        WAVEFORMATEXTENSIBLE wfex{};
        FillCanonicalFormat(wfex);

        DWORD streamFlags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        if (loopback) {
            streamFlags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
        }

        // 100 ms internal shared-mode buffer prevents packet drops during brief OS DPC spikes;
        // capture thread drains every ~5 ms so actual added latency stays negligible.
        constexpr REFERENCE_TIME kBufferDuration100Ns = 100 * 10000;

        hr = audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            streamFlags,
            kBufferDuration100Ns,
            0,
            &wfex.Format,
            nullptr);

        if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT || hr == E_INVALIDARG) {
            // Defensive fallback to plain WAVE_FORMAT_IEEE_FLOAT header if driver/APO rejects EXTENSIBLE.
            WAVEFORMATEX wfx{};
            wfx.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
            wfx.nChannels = static_cast<WORD>(kAudioChannels);
            wfx.nSamplesPerSec = kAudioSampleRate;
            wfx.wBitsPerSample = 32;
            wfx.nBlockAlign = static_cast<WORD>((wfx.nChannels * wfx.wBitsPerSample) / 8);
            wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
            wfx.cbSize = 0;

            hr = audioClient->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                streamFlags,
                kBufferDuration100Ns,
                0,
                &wfx,
                nullptr);
        }

        if (FAILED(hr)) {
            failInit(FormatHrError(
                loopback ? "IAudioClient::Initialize failed for desktop loopback (48kHz stereo float32)"
                         : "IAudioClient::Initialize failed for microphone capture (48kHz stereo float32)",
                hr));
            return;
        }
    } else {
        sync->resolvedId = L"VAD\\Process_Loopback";
        sync->resolvedName = L"Uygulama Harici Masauestu (Process Loopback)";
    }

    ComPtr<IAudioCaptureClient> captureClient;
    hr = audioClient->GetService(
        __uuidof(IAudioCaptureClient),
        reinterpret_cast<void**>(captureClient.GetAddressOf()));
    if (FAILED(hr) || !captureClient) {
        failInit(FormatHrError("IAudioClient::GetService(IAudioCaptureClient) failed", hr));
        return;
    }

    hr = audioClient->Start();
    if (FAILED(hr)) {
        failInit(FormatHrError("IAudioClient::Start failed", hr));
        return;
    }

    sync->ok = true;
    ::SetEvent(sync->readyEvent);

    // High-resolution 5 ms wait timer so capture drains promptly without changing global timeBeginPeriod.
    HANDLE pollTimer = ::CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    struct TimerGuard {
        HANDLE timer = nullptr;
        ~TimerGuard() {
            if (timer != nullptr) {
                ::CloseHandle(timer);
            }
        }
    } timerGuard{pollTimer};

    const HANDLE stopEvent = static_cast<HANDLE>(m_stopEvent);

    for (;;) {
        if (::WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
            break;
        }

        UINT32 packetFrames = 0;
        hr = captureClient->GetNextPacketSize(&packetFrames);
        if (FAILED(hr)) {
            if (IsInvalidatedHr(hr)) {
                m_disconnected.store(true, std::memory_order_release);
            }
            break;
        }

        bool deviceLost = false;
        while (SUCCEEDED(hr) && packetFrames > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;

            hr = captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
            if (FAILED(hr)) {
                if (IsInvalidatedHr(hr)) {
                    deviceLost = true;
                }
                break;
            }

            if (numFrames > 0) {
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
                    m_ringBuffer.PushSilence(numFrames);
                } else {
                    m_ringBuffer.PushFrames(reinterpret_cast<const float*>(data), numFrames);
                }
                m_capturedFrames.fetch_add(numFrames, std::memory_order_relaxed);
            }

            hr = captureClient->ReleaseBuffer(numFrames);
            if (FAILED(hr)) {
                if (IsInvalidatedHr(hr)) {
                    deviceLost = true;
                }
                break;
            }

            hr = captureClient->GetNextPacketSize(&packetFrames);
            if (FAILED(hr)) {
                if (IsInvalidatedHr(hr)) {
                    deviceLost = true;
                }
                break;
            }
        }

        if (deviceLost || FAILED(hr)) {
            if (IsInvalidatedHr(hr)) {
                m_disconnected.store(true, std::memory_order_release);
            }
            break;
        }

        // Wait ~5 ms (or event callback when using Process Loopback, or wake immediately on stopEvent).
        // When desktop loopback is silent, GetNextPacketSize() returns 0; the mixer loop handles padding silence.
        if (usingProcessLoopback && processPacketEvent != nullptr) {
            HANDLE handles[2] = { stopEvent, processPacketEvent };
            if (::WaitForMultipleObjects(2, handles, FALSE, 50) == WAIT_OBJECT_0) {
                break;
            }
        } else if (pollTimer != nullptr) {
            LARGE_INTEGER dueTime{};
            dueTime.QuadPart = -50000LL; // 5 ms in 100 ns units
            ::SetWaitableTimer(pollTimer, &dueTime, 0, nullptr, nullptr, FALSE);
            HANDLE handles[2] = { stopEvent, pollTimer };
            if (::WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0) {
                break;
            }
        } else {
            if (::WaitForSingleObject(stopEvent, 5) == WAIT_OBJECT_0) {
                break;
            }
        }
    }

    audioClient->Stop();
    captureClient.Reset();
    audioClient.Reset();
    device.Reset();
    enumerator.Reset();

    m_running.store(false, std::memory_order_release);
}

// ============================================================================
// WasapiRenderStream (Low-Latency Mic Self-Monitor Playback)
// ============================================================================

struct WasapiRenderStream::StartupSync {
    HANDLE readyEvent = nullptr;
    bool ok = false;
    std::string error;
    std::wstring resolvedId;
    std::wstring resolvedName;
};

WasapiRenderStream::~WasapiRenderStream() {
    Stop();
}

bool WasapiRenderStream::Start(const std::wstring& deviceId, std::string& outError) {
    Stop();

    m_ringBuffer.Clear();
    m_disconnected.store(false, std::memory_order_relaxed);
    m_renderedFrames.store(0, std::memory_order_relaxed);
    m_activeDeviceId.clear();
    m_activeDeviceName.clear();

    HANDLE stopEv = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEv == nullptr) {
        outError = "Failed to create WASAPI render stop event.";
        return false;
    }
    m_stopEvent = stopEv;

    StartupSync sync;
    sync.readyEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (sync.readyEvent == nullptr) {
        ::CloseHandle(stopEv);
        m_stopEvent = nullptr;
        outError = "Failed to create WASAPI render startup event.";
        return false;
    }

    m_running.store(true, std::memory_order_release);
    m_thread = std::thread(&WasapiRenderStream::RenderThreadProc, this, deviceId, &sync);

    ::WaitForSingleObject(sync.readyEvent, INFINITE);
    ::CloseHandle(sync.readyEvent);
    sync.readyEvent = nullptr;

    if (!sync.ok) {
        outError = sync.error;
        Stop();
        return false;
    }

    m_activeDeviceId = std::move(sync.resolvedId);
    m_activeDeviceName = std::move(sync.resolvedName);
    return true;
}

void WasapiRenderStream::Stop() {
    if (m_stopEvent != nullptr) {
        ::SetEvent(static_cast<HANDLE>(m_stopEvent));
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_stopEvent != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_stopEvent));
        m_stopEvent = nullptr;
    }
    m_running.store(false, std::memory_order_release);
}

size_t WasapiRenderStream::PushFrames(const float* interleavedStereo, size_t frameCount) {
    return m_ringBuffer.PushFrames(interleavedStereo, frameCount);
}

size_t WasapiRenderStream::AvailableFrames() const {
    return m_ringBuffer.AvailableFrames();
}

bool WasapiRenderStream::IsRunning() const {
    return m_running.load(std::memory_order_acquire);
}

bool WasapiRenderStream::IsDisconnected() const {
    return m_disconnected.load(std::memory_order_acquire);
}

uint64_t WasapiRenderStream::GetRenderedFrames() const {
    return m_renderedFrames.load(std::memory_order_relaxed);
}

std::wstring WasapiRenderStream::GetActiveDeviceId() const {
    return m_activeDeviceId;
}

std::wstring WasapiRenderStream::GetActiveDeviceName() const {
    return m_activeDeviceName;
}

void WasapiRenderStream::RenderThreadProc(const std::wstring& deviceId, StartupSync* sync) {
    auto failInit = [&](const std::string& msg) {
        sync->ok = false;
        sync->error = msg;
        m_running.store(false, std::memory_order_release);
        ::SetEvent(sync->readyEvent);
    };

    ScopedComApartment comInit(true);
    if (!comInit.IsUsable()) {
        failInit(FormatHrError("CoInitializeEx(COINIT_MULTITHREADED) failed on audio render thread",
                               static_cast<HRESULT>(comInit.GetHResult())));
        return;
    }

    ScopedMmcssThread mmcssGuard(L"Pro Audio");

    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = ::CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(enumerator.GetAddressOf()));
    if (FAILED(hr) || !enumerator) {
        failInit(FormatHrError("Failed to create IMMDeviceEnumerator for mic monitor", hr));
        return;
    }

    ComPtr<IMMDevice> device;
    if (!deviceId.empty()) {
        hr = enumerator->GetDevice(deviceId.c_str(), device.GetAddressOf());
    }
    if (!device) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf());
        if (FAILED(hr) || !device) {
            hr = enumerator->GetDefaultAudioEndpoint(eRender, eCommunications, device.GetAddressOf());
        }
    }
    if (FAILED(hr) || !device) {
        failInit(FormatHrError("Aktif ses cikis aygiti bulunamadi", hr));
        return;
    }

    sync->resolvedId = QueryDeviceId(device.Get());
    sync->resolvedName = QueryDeviceFriendlyName(device.Get(), sync->resolvedId);

    ComPtr<IAudioClient> audioClient;
    hr = device->Activate(
        __uuidof(IAudioClient),
        CLSCTX_ALL,
        nullptr,
        reinterpret_cast<void**>(audioClient.GetAddressOf()));
    if (FAILED(hr) || !audioClient) {
        failInit(FormatHrError("IMMDevice::Activate(IAudioClient) failed for mic monitor", hr));
        return;
    }

    WAVEFORMATEXTENSIBLE wfex{};
    FillCanonicalFormat(wfex);

    WAVEFORMATEX wfxPlain{};
    wfxPlain.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wfxPlain.nChannels = static_cast<WORD>(kAudioChannels);
    wfxPlain.nSamplesPerSec = kAudioSampleRate;
    wfxPlain.wBitsPerSample = 32;
    wfxPlain.nBlockAlign = static_cast<WORD>((wfxPlain.nChannels * wfxPlain.wBitsPerSample) / 8);
    wfxPlain.nAvgBytesPerSec = wfxPlain.nSamplesPerSec * wfxPlain.nBlockAlign;
    wfxPlain.cbSize = 0;

    // Request a low-latency 25 ms shared-mode buffer; try event-driven first, then fallback to timer polling.
    constexpr REFERENCE_TIME kLowLatencyBuffer100Ns = 25 * 10000;
    const DWORD baseFlags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    HANDLE renderEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    struct EventGuard {
        HANDLE* ptr = nullptr;
        ~EventGuard() {
            if (ptr && *ptr) {
                ::CloseHandle(*ptr);
                *ptr = nullptr;
            }
        }
    } renderEventGuard{&renderEvent};

    bool useEventCallback = false;
    auto tryInit = [&](DWORD flags, REFERENCE_TIME bufDur, const WAVEFORMATEX* fmt) -> HRESULT {
        return audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufDur, 0, fmt, nullptr);
    };

    if (renderEvent != nullptr) {
        hr = tryInit(baseFlags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, &wfex.Format);
        if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT || hr == E_INVALIDARG) {
            hr = tryInit(baseFlags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, &wfxPlain);
        }
        if (SUCCEEDED(hr) && SUCCEEDED(audioClient->SetEventHandle(renderEvent))) {
            useEventCallback = true;
        } else {
            // Re-activate fresh IAudioClient before falling back to polling mode (IAudioClient cannot be re-initialized).
            audioClient.Reset();
            hr = device->Activate(
                __uuidof(IAudioClient),
                CLSCTX_ALL,
                nullptr,
                reinterpret_cast<void**>(audioClient.GetAddressOf()));
            if (FAILED(hr) || !audioClient) {
                failInit(FormatHrError("IMMDevice::Activate(IAudioClient) fallback failed", hr));
                return;
            }
        }
    }

    if (!useEventCallback) {
        hr = tryInit(baseFlags, kLowLatencyBuffer100Ns, &wfex.Format);
        if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT || hr == E_INVALIDARG) {
            hr = tryInit(baseFlags, kLowLatencyBuffer100Ns, &wfxPlain);
        }
        if (FAILED(hr)) {
            failInit(FormatHrError("IAudioClient::Initialize failed for mic monitor render", hr));
            return;
        }
    }

    UINT32 bufferFrames = 0;
    hr = audioClient->GetBufferSize(&bufferFrames);
    if (FAILED(hr) || bufferFrames == 0) {
        failInit(FormatHrError("IAudioClient::GetBufferSize failed for mic monitor", hr));
        return;
    }

    ComPtr<IAudioRenderClient> renderClient;
    hr = audioClient->GetService(
        __uuidof(IAudioRenderClient),
        reinterpret_cast<void**>(renderClient.GetAddressOf()));
    if (FAILED(hr) || !renderClient) {
        failInit(FormatHrError("IAudioClient::GetService(IAudioRenderClient) failed", hr));
        return;
    }

    // Pre-fill initial silence (~10 ms or half buffer) before starting playback to prevent startup click.
    {
        const UINT32 prefillFrames = (std::min<UINT32>)(bufferFrames, static_cast<UINT32>(kAudioFramesPer10Ms));
        BYTE* preData = nullptr;
        if (prefillFrames > 0 && SUCCEEDED(renderClient->GetBuffer(prefillFrames, &preData))) {
            (void)renderClient->ReleaseBuffer(prefillFrames, AUDCLNT_BUFFERFLAGS_SILENT);
        }
    }

    hr = audioClient->Start();
    if (FAILED(hr)) {
        failInit(FormatHrError("IAudioClient::Start failed for mic monitor", hr));
        return;
    }

    sync->ok = true;
    ::SetEvent(sync->readyEvent);

    HANDLE pollTimer = nullptr;
    if (!useEventCallback) {
        pollTimer = ::CreateWaitableTimerExW(
            nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    struct TimerGuard {
        HANDLE timer = nullptr;
        ~TimerGuard() {
            if (timer != nullptr) {
                ::CloseHandle(timer);
            }
        }
    } timerGuard{pollTimer};

    // Bounded latency controls:
    // - Ring buffer clamps excess backlog > 40 ms back down to 20 ms.
    // - WASAPI render padding is kept between ~10 ms (starvation floor) and ~30 ms (latency cap).
    constexpr size_t kMaxRingBacklogFrames = 1920;   // 40 ms @ 48 kHz
    constexpr size_t kTargetRingKeepFrames = 960;    // 20 ms @ 48 kHz
    constexpr size_t kPrimeThresholdFrames = 480;    // 10 ms @ 48 kHz
    constexpr UINT32 kMinWasapiSafePadding = 480;    // 10 ms @ 48 kHz
    constexpr UINT32 kMaxWasapiPaddingFrames = 1440; // 30 ms @ 48 kHz
    constexpr size_t kFadeOutFrames = 96;            // 2 ms smooth underrun fade-out
    constexpr size_t kFadeInFrames = 48;             // 1 ms smooth resume fade-in

    const UINT32 effectiveTargetPadding = (std::min<UINT32>)(bufferFrames, kMaxWasapiPaddingFrames);
    const UINT32 safeFloorPadding = (std::min<UINT32>)(bufferFrames / 2u, kMinWasapiSafePadding);

    bool primed = false;
    bool wasUnderrun = true;
    float lastL = 0.0f;
    float lastR = 0.0f;

    const HANDLE stopEvent = static_cast<HANDLE>(m_stopEvent);

    for (;;) {
        if (::WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
            break;
        }

        UINT32 paddingFrames = 0;
        hr = audioClient->GetCurrentPadding(&paddingFrames);
        if (FAILED(hr)) {
            if (IsInvalidatedHr(hr)) {
                m_disconnected.store(true, std::memory_order_release);
            }
            break;
        }

        const UINT32 freeFrames = (bufferFrames > paddingFrames) ? (bufferFrames - paddingFrames) : 0;
        const UINT32 desiredWrite = (effectiveTargetPadding > paddingFrames)
            ? (effectiveTargetPadding - paddingFrames)
            : 0;
        UINT32 framesToWrite = (std::min<UINT32>)(freeFrames, desiredWrite);

        if (framesToWrite > 0) {
            size_t ringAvail = m_ringBuffer.AvailableFrames();
            if (ringAvail > kMaxRingBacklogFrames) {
                m_ringBuffer.SkipFrames(ringAvail - kTargetRingKeepFrames);
                ringAvail = m_ringBuffer.AvailableFrames();
            }

            if (!primed && ringAvail >= kPrimeThresholdFrames) {
                primed = true;
            }

            // If WASAPI still has comfortable padding ahead of playback cursor, write only available
            // ring frames to avoid false underruns between 10 ms mixer ticks.
            if (primed && ringAvail < framesToWrite && paddingFrames >= safeFloorPadding) {
                framesToWrite = static_cast<UINT32>(ringAvail);
            } else if (!primed && paddingFrames >= safeFloorPadding) {
                framesToWrite = 0;
            }
        }

        if (framesToWrite > 0) {
            BYTE* outBytes = nullptr;
            hr = renderClient->GetBuffer(framesToWrite, &outBytes);
            if (FAILED(hr)) {
                if (IsInvalidatedHr(hr)) {
                    m_disconnected.store(true, std::memory_order_release);
                }
                break;
            }

            if (!primed || outBytes == nullptr) {
                hr = renderClient->ReleaseBuffer(framesToWrite, AUDCLNT_BUFFERFLAGS_SILENT);
                lastL = 0.0f;
                lastR = 0.0f;
                wasUnderrun = true;
            } else {
                auto* outFloat = reinterpret_cast<float*>(outBytes);
                const size_t got = m_ringBuffer.ReadFrames(outFloat, framesToWrite);

                if (wasUnderrun && got > 0) {
                    const size_t fadeIn = (std::min<size_t>)(got, kFadeInFrames);
                    const float invFadeIn = 1.0f / static_cast<float>(fadeIn);
                    for (size_t i = 0; i < fadeIn; ++i) {
                        const float g = static_cast<float>(i + 1) * invFadeIn;
                        outFloat[i * 2 + 0] *= g;
                        outFloat[i * 2 + 1] *= g;
                    }
                    wasUnderrun = false;
                }

                if (got > 0) {
                    lastL = outFloat[(got - 1) * 2 + 0];
                    lastR = outFloat[(got - 1) * 2 + 1];
                }

                if (got < framesToWrite) {
                    const size_t rem = framesToWrite - got;
                    const size_t fadeOut = (std::min<size_t>)(rem, kFadeOutFrames);
                    if (fadeOut > 0 && (lastL != 0.0f || lastR != 0.0f)) {
                        const float invFadeOut = 1.0f / static_cast<float>(fadeOut);
                        for (size_t i = 0; i < fadeOut; ++i) {
                            const float g = 1.0f - (static_cast<float>(i + 1) * invFadeOut);
                            outFloat[(got + i) * 2 + 0] = lastL * g;
                            outFloat[(got + i) * 2 + 1] = lastR * g;
                        }
                    } else if (fadeOut > 0) {
                        std::memset(outFloat + got * kAudioChannels, 0, fadeOut * kAudioChannels * sizeof(float));
                    }
                    if (rem > fadeOut) {
                        std::memset(
                            outFloat + (got + fadeOut) * kAudioChannels,
                            0,
                            (rem - fadeOut) * kAudioChannels * sizeof(float));
                    }
                    lastL = 0.0f;
                    lastR = 0.0f;
                    wasUnderrun = true;
                    primed = false;
                }

                hr = renderClient->ReleaseBuffer(framesToWrite, 0);
            }

            if (FAILED(hr)) {
                if (IsInvalidatedHr(hr)) {
                    m_disconnected.store(true, std::memory_order_release);
                }
                break;
            }
            m_renderedFrames.fetch_add(framesToWrite, std::memory_order_relaxed);
        }

        if (useEventCallback && renderEvent != nullptr) {
            HANDLE handles[2] = { stopEvent, renderEvent };
            if (::WaitForMultipleObjects(2, handles, FALSE, 15) == WAIT_OBJECT_0) {
                break;
            }
        } else if (pollTimer != nullptr) {
            LARGE_INTEGER dueTime{};
            dueTime.QuadPart = -50000LL; // 5 ms high-resolution timer
            ::SetWaitableTimer(pollTimer, &dueTime, 0, nullptr, nullptr, FALSE);
            HANDLE handles[2] = { stopEvent, pollTimer };
            if (::WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0) {
                break;
            }
        } else {
            if (::WaitForSingleObject(stopEvent, 5) == WAIT_OBJECT_0) {
                break;
            }
        }
    }

    audioClient->Stop();
    renderClient.Reset();
    audioClient.Reset();
    device.Reset();
    enumerator.Reset();

    m_running.store(false, std::memory_order_release);
}

} // namespace obslite
