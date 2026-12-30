#include <windows.h>
#include <dshow.h>
#include <dvdmedia.h>
#include <ks.h>
#include <ksmedia.h>
#include <olectl.h>
#include <uuids.h>

#include "../src/virtual/vcam_shared_mem.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "winmm.lib")

namespace {

HINSTANCE g_hModule = nullptr;
std::atomic<LONG> g_dllRefCount{0};

constexpr const wchar_t* kClsidStr = L"{E5A4C912-7B38-4D62-9F0E-6A4B8C2D1E55}";
constexpr const wchar_t* kVideoInputCatStr = L"{860BB310-5D01-11D0-BD3B-00A0C911CE86}";
constexpr LONGLONG kFrameDuration100ns = 10000000LL / obslite::kVCamFps; // 333333 (30 fps)

void FreeMediaTypeFields(AM_MEDIA_TYPE& mt) {
    if (mt.cbFormat != 0 && mt.pbFormat != nullptr) {
        ::CoTaskMemFree(mt.pbFormat);
        mt.cbFormat = 0;
        mt.pbFormat = nullptr;
    }
    if (mt.pUnk != nullptr) {
        mt.pUnk->Release();
        mt.pUnk = nullptr;
    }
}

void DeleteMediaTypeHeap(AM_MEDIA_TYPE* pmt) {
    if (!pmt) {
        return;
    }
    FreeMediaTypeFields(*pmt);
    ::CoTaskMemFree(pmt);
}

AM_MEDIA_TYPE* AllocCopyMediaType(const AM_MEDIA_TYPE& src) {
    auto* dst = static_cast<AM_MEDIA_TYPE*>(::CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
    if (!dst) {
        return nullptr;
    }
    *dst = src;
    dst->pUnk = nullptr;
    dst->pbFormat = nullptr;
    if (src.cbFormat > 0 && src.pbFormat != nullptr) {
        dst->pbFormat = static_cast<BYTE*>(::CoTaskMemAlloc(src.cbFormat));
        if (!dst->pbFormat) {
            ::CoTaskMemFree(dst);
            return nullptr;
        }
        std::memcpy(dst->pbFormat, src.pbFormat, src.cbFormat);
    }
    if (src.pUnk != nullptr) {
        dst->pUnk = src.pUnk;
        dst->pUnk->AddRef();
    }
    return dst;
}

HRESULT CopyMediaTypeFields(AM_MEDIA_TYPE& dst, const AM_MEDIA_TYPE& src) {
    AM_MEDIA_TYPE tmp = src;
    tmp.pUnk = nullptr;
    tmp.pbFormat = nullptr;
    if (src.cbFormat > 0 && src.pbFormat != nullptr) {
        tmp.pbFormat = static_cast<BYTE*>(::CoTaskMemAlloc(src.cbFormat));
        if (!tmp.pbFormat) {
            return E_OUTOFMEMORY;
        }
        std::memcpy(tmp.pbFormat, src.pbFormat, src.cbFormat);
    }
    if (src.pUnk != nullptr) {
        tmp.pUnk = src.pUnk;
        tmp.pUnk->AddRef();
    }
    FreeMediaTypeFields(dst);
    dst = tmp;
    return S_OK;
}

bool BuildStandardMediaType(int index, AM_MEDIA_TYPE& outMt) {
    std::memset(&outMt, 0, sizeof(outMt));
    if (index != 0 && index != 1) {
        return false;
    }

    auto* vih = static_cast<VIDEOINFOHEADER*>(::CoTaskMemAlloc(sizeof(VIDEOINFOHEADER)));
    if (!vih) {
        return false;
    }
    std::memset(vih, 0, sizeof(VIDEOINFOHEADER));

    const bool isYuy2 = (index == 0);
    const LONG w = static_cast<LONG>(obslite::kVCamWidth);
    const LONG h = static_cast<LONG>(obslite::kVCamHeight);
    const DWORD sampleBytes = isYuy2
        ? static_cast<DWORD>(w * h * 2)
        : static_cast<DWORD>(w * h * 3);

    vih->AvgTimePerFrame = kFrameDuration100ns;
    vih->dwBitRate = sampleBytes * 8u * obslite::kVCamFps;
    vih->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    vih->bmiHeader.biWidth = w;
    vih->bmiHeader.biHeight = h; // Positive height = standard bottom-up DIB for RGB24 & standard YUY2
    vih->bmiHeader.biPlanes = 1;
    vih->bmiHeader.biBitCount = isYuy2 ? 16 : 24;
    vih->bmiHeader.biCompression = isYuy2 ? MAKEFOURCC('Y', 'U', 'Y', '2') : BI_RGB;
    vih->bmiHeader.biSizeImage = sampleBytes;

    outMt.majortype = MEDIATYPE_Video;
    outMt.subtype = isYuy2 ? MEDIASUBTYPE_YUY2 : MEDIASUBTYPE_RGB24;
    outMt.bFixedSizeSamples = TRUE;
    outMt.bTemporalCompression = FALSE;
    outMt.lSampleSize = sampleBytes;
    outMt.formattype = FORMAT_VideoInfo;
    outMt.cbFormat = sizeof(VIDEOINFOHEADER);
    outMt.pbFormat = reinterpret_cast<BYTE*>(vih);
    return true;
}

bool ValidateRequestedMediaType(const AM_MEDIA_TYPE& mt) {
    if (mt.majortype != MEDIATYPE_Video || mt.formattype != FORMAT_VideoInfo) {
        return false;
    }
    if (mt.cbFormat < sizeof(VIDEOINFOHEADER) || mt.pbFormat == nullptr) {
        return false;
    }
    const bool isYuy2 = (mt.subtype == MEDIASUBTYPE_YUY2);
    const bool isRgb24 = (mt.subtype == MEDIASUBTYPE_RGB24);
    if (!isYuy2 && !isRgb24) {
        return false;
    }
    const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(mt.pbFormat);
    const LONG absH = std::abs(vih->bmiHeader.biHeight);
    if (vih->bmiHeader.biWidth != static_cast<LONG>(obslite::kVCamWidth) ||
        absH != static_cast<LONG>(obslite::kVCamHeight)) {
        return false;
    }
    if (isYuy2 && vih->bmiHeader.biBitCount != 16) {
        return false;
    }
    if (isRgb24 && vih->bmiHeader.biBitCount != 24) {
        return false;
    }
    return true;
}

inline uint8_t ClampByte(int v) {
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}

void ConvertYuy2ToRgb24(
    const uint8_t* yuy2,
    uint8_t* dstRgb24,
    uint32_t width,
    uint32_t height,
    bool bottomUp) {
    const size_t yuy2Stride = static_cast<size_t>(width) * 2u;
    const size_t rgbStride = static_cast<size_t>(width) * 3u;
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t dstY = bottomUp ? (height - 1u - y) : y;
        const uint8_t* srcRow = yuy2 + static_cast<size_t>(y) * yuy2Stride;
        uint8_t* dstRow = dstRgb24 + static_cast<size_t>(dstY) * rgbStride;
        for (uint32_t x = 0; x + 1 < width; x += 2) {
            const int y0 = static_cast<int>(srcRow[0]);
            const int u  = static_cast<int>(srcRow[1]) - 128;
            const int y1 = static_cast<int>(srcRow[2]);
            const int v  = static_cast<int>(srcRow[3]) - 128;
            srcRow += 4;

            const int c0 = y0 - 16;
            const int c1 = y1 - 16;
            const int rAdd = 409 * v;
            const int gAdd = -100 * u - 208 * v;
            const int bAdd = 516 * u;

            const int m0 = 298 * c0 + 128;
            dstRow[0] = ClampByte((m0 + bAdd) >> 8);
            dstRow[1] = ClampByte((m0 + gAdd) >> 8);
            dstRow[2] = ClampByte((m0 + rAdd) >> 8);

            const int m1 = 298 * c1 + 128;
            dstRow[3] = ClampByte((m1 + bAdd) >> 8);
            dstRow[4] = ClampByte((m1 + gAdd) >> 8);
            dstRow[5] = ClampByte((m1 + rAdd) >> 8);
            dstRow += 6;
        }
    }
}

void FillStandbyYuy2Frame(uint8_t* dst, uint32_t width, uint32_t height, uint64_t frameIdx) {
    // Matte OBS Yami dark slate background (#1D1F26 -> BT.601 Y=32, U=130, V=127) + crisp moving indicator bar
    const uint32_t barX = static_cast<uint32_t>((frameIdx * 12u) % (width - 120u));
    const uint32_t barY = height / 2u - 10u;
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = dst + static_cast<size_t>(y) * width * 2u;
        const bool inBand = (y >= barY && y < barY + 20u);
        for (uint32_t x = 0; x + 1 < width; x += 2) {
            const bool inBar = inBand && (x >= barX && x < barX + 120u);
            if (inBar) {
                // OBS Primary Blue (#284CB8)
                row[0] = 74;
                row[1] = 176;
                row[2] = 74;
                row[3] = 108;
            } else {
                // Matte dark canvas
                row[0] = 32;
                row[1] = 130;
                row[2] = 32;
                row[3] = 127;
            }
            row += 4;
        }
    }
}

class CObsLiteVCamFilter;

class CEnumPinsImpl final : public IEnumPins {
public:
    explicit CEnumPinsImpl(IPin* pin, ULONG pos = 0) : m_pin(pin), m_pos(pos) {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        if (m_pin) {
            m_pin->AddRef();
        }
    }
    ~CEnumPinsImpl() {
        if (m_pin) {
            m_pin->Release();
        }
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumPins) {
            *ppv = static_cast<IEnumPins*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(m_ref.fetch_add(1, std::memory_order_relaxed) + 1); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = static_cast<ULONG>(m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (r == 0) delete this;
        return r;
    }

    STDMETHODIMP Next(ULONG cPins, IPin** ppPins, ULONG* pcFetched) override {
        if (!ppPins) return E_POINTER;
        if (cPins != 1 && !pcFetched) return E_INVALIDARG;
        ULONG fetched = 0;
        if (cPins > 0 && m_pos == 0 && m_pin) {
            ppPins[0] = m_pin;
            m_pin->AddRef();
            m_pos = 1;
            fetched = 1;
        }
        if (pcFetched) *pcFetched = fetched;
        return (fetched == cPins) ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG cPins) override {
        if (cPins == 0) return S_OK;
        m_pos = 1;
        return S_FALSE;
    }
    STDMETHODIMP Reset() override {
        m_pos = 0;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumPins** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        *ppEnum = new CEnumPinsImpl(m_pin, m_pos);
        return S_OK;
    }

private:
    std::atomic<LONG> m_ref{1};
    IPin* m_pin = nullptr;
    ULONG m_pos = 0;
};

class CEnumMediaTypesImpl final : public IEnumMediaTypes {
public:
    explicit CEnumMediaTypesImpl(ULONG pos = 0) : m_pos(pos) {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
    }
    ~CEnumMediaTypesImpl() {
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumMediaTypes) {
            *ppv = static_cast<IEnumMediaTypes*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(m_ref.fetch_add(1, std::memory_order_relaxed) + 1); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = static_cast<ULONG>(m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (r == 0) delete this;
        return r;
    }

    STDMETHODIMP Next(ULONG cTypes, AM_MEDIA_TYPE** ppTypes, ULONG* pcFetched) override {
        if (!ppTypes) return E_POINTER;
        if (cTypes != 1 && !pcFetched) return E_INVALIDARG;
        ULONG fetched = 0;
        while (fetched < cTypes && m_pos < 2) {
            AM_MEDIA_TYPE tmp{};
            if (!BuildStandardMediaType(static_cast<int>(m_pos), tmp)) {
                break;
            }
            AM_MEDIA_TYPE* copy = AllocCopyMediaType(tmp);
            FreeMediaTypeFields(tmp);
            if (!copy) {
                for (ULONG i = 0; i < fetched; ++i) {
                    DeleteMediaTypeHeap(ppTypes[i]);
                }
                return E_OUTOFMEMORY;
            }
            ppTypes[fetched++] = copy;
            ++m_pos;
        }
        if (pcFetched) *pcFetched = fetched;
        return (fetched == cTypes) ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG cTypes) override {
        m_pos = std::min<ULONG>(2, m_pos + cTypes);
        return (m_pos < 2) ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        m_pos = 0;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumMediaTypes** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        *ppEnum = new CEnumMediaTypesImpl(m_pos);
        return S_OK;
    }

private:
    std::atomic<LONG> m_ref{1};
    ULONG m_pos = 0;
};

class CObsLiteVCamPin final : public IPin, public IAMStreamConfig, public IKsPropertySet {
public:
    explicit CObsLiteVCamPin(CObsLiteVCamFilter* parentFilter, CRITICAL_SECTION* cs)
        : m_filter(parentFilter), m_cs(cs) {
        BuildStandardMediaType(0, m_activeMt);
    }
    ~CObsLiteVCamPin() {
        StopStreaming();
        DisconnectInternal();
        FreeMediaTypeFields(m_activeMt);
    }

    void StartStreaming();
    void StopStreaming();
    void SetRunning(bool running);

    // IUnknown (delegated lifetime to owning filter per DirectShow spec)
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IPin
    STDMETHODIMP Connect(IPin* pReceivePin, const AM_MEDIA_TYPE* pmt) override;
    STDMETHODIMP ReceiveConnection(IPin* pConnector, const AM_MEDIA_TYPE* pmt) override {
        (void)pConnector;
        (void)pmt;
        return E_UNEXPECTED;
    }
    STDMETHODIMP Disconnect() override {
        ::EnterCriticalSection(m_cs);
        if (m_streamingActive) {
            ::LeaveCriticalSection(m_cs);
            return VFW_E_NOT_STOPPED;
        }
        DisconnectInternal();
        ::LeaveCriticalSection(m_cs);
        return S_OK;
    }
    STDMETHODIMP ConnectedTo(IPin** ppPin) override {
        if (!ppPin) return E_POINTER;
        ::EnterCriticalSection(m_cs);
        *ppPin = m_connectedPin;
        if (*ppPin) (*ppPin)->AddRef();
        ::LeaveCriticalSection(m_cs);
        return (*ppPin != nullptr) ? S_OK : VFW_E_NOT_CONNECTED;
    }
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE* pmt) override {
        if (!pmt) return E_POINTER;
        ::EnterCriticalSection(m_cs);
        if (!m_connectedPin) {
            ::LeaveCriticalSection(m_cs);
            return VFW_E_NOT_CONNECTED;
        }
        const HRESULT hr = CopyMediaTypeFields(*pmt, m_activeMt);
        ::LeaveCriticalSection(m_cs);
        return hr;
    }
    STDMETHODIMP QueryPinInfo(PIN_INFO* pInfo) override;
    STDMETHODIMP QueryDirection(PIN_DIRECTION* pPinDir) override {
        if (!pPinDir) return E_POINTER;
        *pPinDir = PINDIR_OUTPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR* Id) override {
        if (!Id) return E_POINTER;
        constexpr const wchar_t kName[] = L"Capture";
        *Id = static_cast<LPWSTR>(::CoTaskMemAlloc(sizeof(kName)));
        if (!*Id) return E_OUTOFMEMORY;
        std::memcpy(*Id, kName, sizeof(kName));
        return S_OK;
    }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE* pmt) override {
        if (!pmt) return E_POINTER;
        return ValidateRequestedMediaType(*pmt) ? S_OK : S_FALSE;
    }
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        *ppEnum = new CEnumMediaTypesImpl(0);
        return S_OK;
    }
    STDMETHODIMP QueryInternalConnections(IPin** apPin, ULONG* nPin) override {
        (void)apPin;
        (void)nPin;
        return E_NOTIMPL;
    }
    STDMETHODIMP EndOfStream() override { return E_UNEXPECTED; }
    STDMETHODIMP BeginFlush() override { return E_UNEXPECTED; }
    STDMETHODIMP EndFlush() override { return E_UNEXPECTED; }
    STDMETHODIMP NewSegment(REFERENCE_TIME tStart, REFERENCE_TIME tStop, double dRate) override {
        (void)tStart;
        (void)tStop;
        (void)dRate;
        return S_OK;
    }

    // IAMStreamConfig
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE* pmt) override {
        if (!pmt) return E_POINTER;
        ::EnterCriticalSection(m_cs);
        if (m_streamingActive) {
            ::LeaveCriticalSection(m_cs);
            return VFW_E_WRONG_STATE;
        }
        if (!ValidateRequestedMediaType(*pmt)) {
            ::LeaveCriticalSection(m_cs);
            return VFW_E_INVALIDMEDIATYPE;
        }
        const HRESULT hr = CopyMediaTypeFields(m_activeMt, *pmt);
        if (SUCCEEDED(hr) && m_connectedPin) {
            HRESULT reconHr = m_connectedPin->QueryAccept(&m_activeMt);
            if (reconHr != S_OK) {
                ::LeaveCriticalSection(m_cs);
                return VFW_E_INVALIDMEDIATYPE;
            }
        }
        ::LeaveCriticalSection(m_cs);
        return hr;
    }
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE** ppmt) override {
        if (!ppmt) return E_POINTER;
        ::EnterCriticalSection(m_cs);
        *ppmt = AllocCopyMediaType(m_activeMt);
        ::LeaveCriticalSection(m_cs);
        return (*ppmt != nullptr) ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetNumberOfCapabilities(int* piCount, int* piSize) override {
        if (!piCount || !piSize) return E_POINTER;
        *piCount = 2;
        *piSize = static_cast<int>(sizeof(VIDEO_STREAM_CONFIG_CAPS));
        return S_OK;
    }
    STDMETHODIMP GetStreamCaps(int iIndex, AM_MEDIA_TYPE** ppmt, BYTE* pSCC) override {
        if (!ppmt || !pSCC) return E_POINTER;
        if (iIndex < 0 || iIndex >= 2) return S_FALSE;
        AM_MEDIA_TYPE tmp{};
        if (!BuildStandardMediaType(iIndex, tmp)) {
            return E_OUTOFMEMORY;
        }
        *ppmt = AllocCopyMediaType(tmp);
        FreeMediaTypeFields(tmp);
        if (!*ppmt) return E_OUTOFMEMORY;

        auto* caps = reinterpret_cast<VIDEO_STREAM_CONFIG_CAPS*>(pSCC);
        std::memset(caps, 0, sizeof(VIDEO_STREAM_CONFIG_CAPS));
        caps->guid = FORMAT_VideoInfo;
        caps->VideoStandard = AnalogVideo_None;
        caps->InputSize.cx = static_cast<LONG>(obslite::kVCamWidth);
        caps->InputSize.cy = static_cast<LONG>(obslite::kVCamHeight);
        caps->MinCroppingSize = caps->InputSize;
        caps->MaxCroppingSize = caps->InputSize;
        caps->CropGranularityX = 1;
        caps->CropGranularityY = 1;
        caps->CropAlignX = 1;
        caps->CropAlignY = 1;
        caps->MinOutputSize = caps->InputSize;
        caps->MaxOutputSize = caps->InputSize;
        caps->OutputGranularityX = 1;
        caps->OutputGranularityY = 1;
        caps->StretchTapsX = 0;
        caps->StretchTapsY = 0;
        caps->ShrinkTapsX = 0;
        caps->ShrinkTapsY = 0;
        caps->MinFrameInterval = kFrameDuration100ns;
        caps->MaxFrameInterval = kFrameDuration100ns;
        const int bpp = (iIndex == 0) ? 16 : 24;
        const LONG bps = static_cast<LONG>(obslite::kVCamWidth * obslite::kVCamHeight * (bpp / 8) * obslite::kVCamFps * 8);
        caps->MinBitsPerSecond = bps;
        caps->MaxBitsPerSecond = bps;
        return S_OK;
    }

    // IKsPropertySet
    STDMETHODIMP Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) override {
        return E_NOTIMPL;
    }
    STDMETHODIMP Get(
        REFGUID guidPropSet,
        DWORD dwPropID,
        LPVOID pInstanceData,
        DWORD cbInstanceData,
        LPVOID pPropData,
        DWORD cbPropData,
        DWORD* pcbReturned) override {
        (void)pInstanceData;
        (void)cbInstanceData;
        if (guidPropSet != AMPROPSETID_Pin) {
            return E_PROP_SET_UNSUPPORTED;
        }
        if (dwPropID != AMPROPERTY_PIN_CATEGORY) {
            return E_PROP_ID_UNSUPPORTED;
        }
        if (pcbReturned) *pcbReturned = sizeof(GUID);
        if (!pPropData) return S_OK;
        if (cbPropData < sizeof(GUID)) return E_UNEXPECTED;
        std::memcpy(pPropData, &PIN_CATEGORY_CAPTURE, sizeof(GUID));
        return S_OK;
    }
    STDMETHODIMP QuerySupported(REFGUID guidPropSet, DWORD dwPropID, DWORD* pTypeSupport) override {
        if (guidPropSet != AMPROPSETID_Pin) {
            return E_PROP_SET_UNSUPPORTED;
        }
        if (dwPropID != AMPROPERTY_PIN_CATEGORY) {
            return E_PROP_ID_UNSUPPORTED;
        }
        if (pTypeSupport) *pTypeSupport = KSPROPERTY_SUPPORT_GET;
        return S_OK;
    }

private:
    void DisconnectInternal() {
        if (m_allocator) {
            m_allocator->Release();
            m_allocator = nullptr;
        }
        if (m_memInput) {
            m_memInput->Release();
            m_memInput = nullptr;
        }
        if (m_connectedPin) {
            m_connectedPin->Release();
            m_connectedPin = nullptr;
        }
    }

    HRESULT TryConnectWithType(IPin* pReceivePin, const AM_MEDIA_TYPE& candMt) {
        HRESULT hr = pReceivePin->ReceiveConnection(this, &candMt);
        if (FAILED(hr)) {
            return hr;
        }

        IMemInputPin* memInput = nullptr;
        hr = pReceivePin->QueryInterface(IID_IMemInputPin, reinterpret_cast<void**>(&memInput));
        if (FAILED(hr) || !memInput) {
            pReceivePin->Disconnect();
            return VFW_E_NO_TRANSPORT;
        }

        IMemAllocator* alloc = nullptr;
        if (FAILED(memInput->GetAllocator(&alloc)) || !alloc) {
            hr = ::CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator, reinterpret_cast<void**>(&alloc));
            if (FAILED(hr) || !alloc) {
                memInput->Release();
                pReceivePin->Disconnect();
                return E_OUTOFMEMORY;
            }
        }

        ALLOCATOR_PROPERTIES req{};
        (void)memInput->GetAllocatorRequirements(&req);
        if (req.cBuffers < 2) req.cBuffers = 2;
        if (req.cbBuffer < static_cast<LONG>(candMt.lSampleSize)) {
            req.cbBuffer = static_cast<LONG>(candMt.lSampleSize);
        }
        if (req.cbAlign <= 0) req.cbAlign = 1;

        ALLOCATOR_PROPERTIES actual{};
        hr = alloc->SetProperties(&req, &actual);
        if (FAILED(hr)) {
            alloc->Release();
            memInput->Release();
            pReceivePin->Disconnect();
            return hr;
        }

        hr = memInput->NotifyAllocator(alloc, FALSE);
        if (FAILED(hr)) {
            alloc->Release();
            memInput->Release();
            pReceivePin->Disconnect();
            return hr;
        }

        CopyMediaTypeFields(m_activeMt, candMt);
        m_connectedPin = pReceivePin;
        m_connectedPin->AddRef();
        m_memInput = memInput;
        m_allocator = alloc;
        return S_OK;
    }

    static DWORD WINAPI ThreadEntry(LPVOID param) {
        static_cast<CObsLiteVCamPin*>(param)->StreamLoop();
        return 0;
    }
    void StreamLoop();

    CObsLiteVCamFilter* m_filter = nullptr;
    CRITICAL_SECTION* m_cs = nullptr;

    IPin* m_connectedPin = nullptr;
    IMemInputPin* m_memInput = nullptr;
    IMemAllocator* m_allocator = nullptr;
    AM_MEDIA_TYPE m_activeMt{};

    HANDLE m_thread = nullptr;
    HANDLE m_stopEvent = nullptr;
    HANDLE m_runEvent = nullptr;
    bool m_streamingActive = false;
    std::atomic<bool> m_isRunning{false};
};

class CObsLiteVCamFilter final : public IBaseFilter, public IAMFilterMiscFlags {
public:
    CObsLiteVCamFilter() {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        ::InitializeCriticalSection(&m_cs);
        m_pin = new CObsLiteVCamPin(this, &m_cs);
    }
    ~CObsLiteVCamFilter() {
        if (m_pin) {
            m_pin->StopStreaming();
            delete m_pin;
            m_pin = nullptr;
        }
        if (m_clock) {
            m_clock->Release();
            m_clock = nullptr;
        }
        ::DeleteCriticalSection(&m_cs);
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IPersist || riid == IID_IMediaFilter || riid == IID_IBaseFilter) {
            *ppv = static_cast<IBaseFilter*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IAMFilterMiscFlags) {
            *ppv = static_cast<IAMFilterMiscFlags*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(m_ref.fetch_add(1, std::memory_order_relaxed) + 1); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = static_cast<ULONG>(m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (r == 0) delete this;
        return r;
    }

    // IPersist
    STDMETHODIMP GetClassID(CLSID* pClsID) override {
        if (!pClsID) return E_POINTER;
        *pClsID = obslite::CLSID_ObsLiteVirtualCam;
        return S_OK;
    }

    // IMediaFilter
    STDMETHODIMP Stop() override {
        m_pin->StopStreaming();
        ::EnterCriticalSection(&m_cs);
        m_state = State_Stopped;
        ::LeaveCriticalSection(&m_cs);
        return S_OK;
    }
    STDMETHODIMP Pause() override {
        ::EnterCriticalSection(&m_cs);
        const FILTER_STATE prev = m_state;
        m_state = State_Paused;
        ::LeaveCriticalSection(&m_cs);
        if (prev == State_Stopped) {
            m_pin->StartStreaming();
        }
        m_pin->SetRunning(false);
        return S_OK;
    }
    STDMETHODIMP Run(REFERENCE_TIME tStart) override {
        (void)tStart;
        ::EnterCriticalSection(&m_cs);
        const FILTER_STATE prev = m_state;
        m_state = State_Running;
        ::LeaveCriticalSection(&m_cs);
        if (prev == State_Stopped) {
            m_pin->StartStreaming();
        }
        m_pin->SetRunning(true);
        return S_OK;
    }
    STDMETHODIMP GetState(DWORD dwMilliSecsTimeout, FILTER_STATE* State) override {
        (void)dwMilliSecsTimeout;
        if (!State) return E_POINTER;
        ::EnterCriticalSection(&m_cs);
        *State = m_state;
        ::LeaveCriticalSection(&m_cs);
        return S_OK;
    }
    STDMETHODIMP SetSyncSource(IReferenceClock* pClock) override {
        ::EnterCriticalSection(&m_cs);
        if (m_clock) m_clock->Release();
        m_clock = pClock;
        if (m_clock) m_clock->AddRef();
        ::LeaveCriticalSection(&m_cs);
        return S_OK;
    }
    STDMETHODIMP GetSyncSource(IReferenceClock** pClock) override {
        if (!pClock) return E_POINTER;
        ::EnterCriticalSection(&m_cs);
        *pClock = m_clock;
        if (*pClock) (*pClock)->AddRef();
        ::LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    // IBaseFilter
    STDMETHODIMP EnumPins(IEnumPins** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        *ppEnum = new CEnumPinsImpl(m_pin, 0);
        return S_OK;
    }
    STDMETHODIMP FindPin(LPCWSTR Id, IPin** ppPin) override {
        if (!ppPin) return E_POINTER;
        if (Id && std::wcscmp(Id, L"Capture") == 0) {
            *ppPin = m_pin;
            m_pin->AddRef();
            return S_OK;
        }
        *ppPin = nullptr;
        return VFW_E_NOT_FOUND;
    }
    STDMETHODIMP QueryFilterInfo(FILTER_INFO* pInfo) override {
        if (!pInfo) return E_POINTER;
        ::EnterCriticalSection(&m_cs);
        std::wcsncpy(pInfo->achName, m_name, 127);
        pInfo->achName[127] = L'\0';
        pInfo->pGraph = m_graph;
        if (pInfo->pGraph) pInfo->pGraph->AddRef();
        ::LeaveCriticalSection(&m_cs);
        return S_OK;
    }
    STDMETHODIMP JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName) override {
        ::EnterCriticalSection(&m_cs);
        m_graph = pGraph; // Weak pointer per DirectShow ownership rules (Graph owns filter)
        if (pName) {
            std::wcsncpy(m_name, pName, 127);
            m_name[127] = L'\0';
        } else {
            std::wcsncpy(m_name, obslite::kVCamFriendlyName, 127);
            m_name[127] = L'\0';
        }
        ::LeaveCriticalSection(&m_cs);
        return S_OK;
    }
    STDMETHODIMP QueryVendorInfo(LPWSTR* pVendorInfo) override {
        (void)pVendorInfo;
        return E_NOTIMPL;
    }

    // IAMFilterMiscFlags
    STDMETHODIMP_(ULONG) GetMiscFlags() override {
        return AM_FILTER_MISC_FLAGS_IS_SOURCE;
    }

private:
    std::atomic<LONG> m_ref{1};
    CRITICAL_SECTION m_cs{};
    FILTER_STATE m_state = State_Stopped;
    IReferenceClock* m_clock = nullptr;
    IFilterGraph* m_graph = nullptr;
    wchar_t m_name[128]{ L"OBS-Lite Virtual Camera" };
    CObsLiteVCamPin* m_pin = nullptr;
};

STDMETHODIMP CObsLiteVCamPin::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IPin) {
        *ppv = static_cast<IPin*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IAMStreamConfig) {
        *ppv = static_cast<IAMStreamConfig*>(this);
        AddRef();
        return S_OK;
    }
    if (riid == IID_IKsPropertySet) {
        *ppv = static_cast<IKsPropertySet*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) CObsLiteVCamPin::AddRef() {
    return m_filter ? m_filter->AddRef() : 1;
}

STDMETHODIMP_(ULONG) CObsLiteVCamPin::Release() {
    return m_filter ? m_filter->Release() : 1;
}

STDMETHODIMP CObsLiteVCamPin::QueryPinInfo(PIN_INFO* pInfo) {
    if (!pInfo) return E_POINTER;
    pInfo->pFilter = static_cast<IBaseFilter*>(m_filter);
    if (pInfo->pFilter) pInfo->pFilter->AddRef();
    pInfo->dir = PINDIR_OUTPUT;
    std::wcscpy(pInfo->achName, L"Capture");
    return S_OK;
}

STDMETHODIMP CObsLiteVCamPin::Connect(IPin* pReceivePin, const AM_MEDIA_TYPE* pmt) {
    if (!pReceivePin) return E_POINTER;
    ::EnterCriticalSection(m_cs);
    if (m_connectedPin) {
        ::LeaveCriticalSection(m_cs);
        return VFW_E_ALREADY_CONNECTED;
    }
    if (m_streamingActive) {
        ::LeaveCriticalSection(m_cs);
        return VFW_E_NOT_STOPPED;
    }

    if (pmt != nullptr) {
        if (!ValidateRequestedMediaType(*pmt)) {
            ::LeaveCriticalSection(m_cs);
            return VFW_E_TYPE_NOT_ACCEPTED;
        }
        const HRESULT hr = TryConnectWithType(pReceivePin, *pmt);
        ::LeaveCriticalSection(m_cs);
        return hr;
    }

    // Try currently configured active media type first, then YUY2, then RGB24
    HRESULT hr = TryConnectWithType(pReceivePin, m_activeMt);
    if (FAILED(hr)) {
        for (int idx = 0; idx < 2; ++idx) {
            AM_MEDIA_TYPE cand{};
            if (BuildStandardMediaType(idx, cand)) {
                hr = TryConnectWithType(pReceivePin, cand);
                FreeMediaTypeFields(cand);
                if (SUCCEEDED(hr)) {
                    break;
                }
            }
        }
    }
    ::LeaveCriticalSection(m_cs);
    return FAILED(hr) ? VFW_E_NO_ACCEPTABLE_TYPES : S_OK;
}

void CObsLiteVCamPin::StartStreaming() {
    ::EnterCriticalSection(m_cs);
    if (m_streamingActive || !m_connectedPin || !m_allocator) {
        ::LeaveCriticalSection(m_cs);
        return;
    }

    HRESULT hr = m_allocator->Commit();
    if (FAILED(hr)) {
        ::LeaveCriticalSection(m_cs);
        return;
    }

    m_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_runEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_streamingActive = true;
    m_isRunning.store(false, std::memory_order_release);
    m_thread = ::CreateThread(nullptr, 0, &CObsLiteVCamPin::ThreadEntry, this, 0, nullptr);
    ::LeaveCriticalSection(m_cs);
}

void CObsLiteVCamPin::SetRunning(bool running) {
    m_isRunning.store(running, std::memory_order_release);
    if (running && m_runEvent) {
        ::SetEvent(m_runEvent);
    }
}

void CObsLiteVCamPin::StopStreaming() {
    HANDLE threadToWait = nullptr;
    ::EnterCriticalSection(m_cs);
    if (!m_streamingActive) {
        ::LeaveCriticalSection(m_cs);
        return;
    }
    m_streamingActive = false;
    m_isRunning.store(false, std::memory_order_release);
    if (m_stopEvent) ::SetEvent(m_stopEvent);
    if (m_runEvent) ::SetEvent(m_runEvent);
    if (m_allocator) (void)m_allocator->Decommit();
    threadToWait = m_thread;
    m_thread = nullptr;
    ::LeaveCriticalSection(m_cs);

    if (threadToWait) {
        ::WaitForSingleObject(threadToWait, 3000);
        ::CloseHandle(threadToWait);
    }

    ::EnterCriticalSection(m_cs);
    if (m_stopEvent) {
        ::CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
    if (m_runEvent) {
        ::CloseHandle(m_runEvent);
        m_runEvent = nullptr;
    }
    ::LeaveCriticalSection(m_cs);
}

void CObsLiteVCamPin::StreamLoop() {
    (void)::CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    AM_MEDIA_TYPE mt{};
    IMemAllocator* alloc = nullptr;
    IMemInputPin* memInput = nullptr;
    HANDLE stopEv = nullptr;
    HANDLE runEv = nullptr;

    ::EnterCriticalSection(m_cs);
    CopyMediaTypeFields(mt, m_activeMt);
    alloc = m_allocator;
    memInput = m_memInput;
    if (alloc) alloc->AddRef();
    if (memInput) memInput->AddRef();
    stopEv = m_stopEvent;
    runEv = m_runEvent;
    ::LeaveCriticalSection(m_cs);

    if (!alloc || !memInput || !stopEv) {
        if (alloc) alloc->Release();
        if (memInput) memInput->Release();
        FreeMediaTypeFields(mt);
        ::CoUninitialize();
        return;
    }

    const bool isYuy2 = (mt.subtype == MEDIASUBTYPE_YUY2);
    const auto* vih = reinterpret_cast<const VIDEOINFOHEADER*>(mt.pbFormat);
    const bool bottomUpRgb = (!isYuy2 && vih && vih->bmiHeader.biHeight > 0);
    const DWORD sampleBytes = isYuy2 ? obslite::kVCamYuy2Bytes : (obslite::kVCamWidth * obslite::kVCamHeight * 3u);

    std::vector<uint8_t> stagingYuy2(obslite::kVCamYuy2Bytes, 0u);
    FillStandbyYuy2Frame(stagingYuy2.data(), obslite::kVCamWidth, obslite::kVCamHeight, 0);

    HANDLE hMap = nullptr;
    const obslite::VCamSharedBuffer* shm = nullptr;

    LARGE_INTEGER qpcFreqLi{}, startQpcLi{};
    ::QueryPerformanceFrequency(&qpcFreqLi);
    ::QueryPerformanceCounter(&startQpcLi);
    const int64_t qpcFreq = (std::max<int64_t>)(1, qpcFreqLi.QuadPart);
    const int64_t anchorQpc = startQpcLi.QuadPart;

    uint64_t frameIdx = 0;
    bool sentPausedPoster = false;

    while (::WaitForSingleObject(stopEv, 0) != WAIT_OBJECT_0) {
        if (!m_isRunning.load(std::memory_order_acquire) && sentPausedPoster) {
            HANDLE waits[2] = { stopEv, runEv };
            ::WaitForMultipleObjects(2, waits, FALSE, 100);
            continue;
        }

        // Open shared buffer lazily whenever OBS-Lite starts streaming
        if (!shm) {
            hMap = ::OpenFileMappingW(FILE_MAP_READ, FALSE, obslite::kVCamSharedMemName);
            if (hMap) {
                shm = static_cast<const obslite::VCamSharedBuffer*>(
                    ::MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(obslite::VCamSharedBuffer)));
                if (!shm) {
                    ::CloseHandle(hMap);
                    hMap = nullptr;
                }
            }
        }

        bool copiedLive = false;
        if (shm && shm->magic == obslite::kVCamMagic && shm->version == obslite::kVCamVersion &&
            shm->active != 0 && shm->width == obslite::kVCamWidth && shm->height == obslite::kVCamHeight) {
            const LONG64 nowMs = static_cast<LONG64>(::GetTickCount64());
            const LONG64 beatMs = shm->heartbeatTickMs;
            if (nowMs >= beatMs ? (nowMs - beatMs < 2500) : true) {
                const LONG rawSlot = shm->writeSlot;
                const LONG slot = std::clamp<LONG>(rawSlot, 0, static_cast<LONG>(obslite::kVCamSlots - 1));
                std::memcpy(stagingYuy2.data(), shm->slots[slot], obslite::kVCamYuy2Bytes);
                copiedLive = true;
            }
        }
        if (!copiedLive) {
            if (shm && shm->magic != obslite::kVCamMagic) {
                ::UnmapViewOfFile(shm);
                shm = nullptr;
                ::CloseHandle(hMap);
                hMap = nullptr;
            }
            FillStandbyYuy2Frame(stagingYuy2.data(), obslite::kVCamWidth, obslite::kVCamHeight, frameIdx);
        }

        IMediaSample* pSample = nullptr;
        const HRESULT gHr = alloc->GetBuffer(&pSample, nullptr, nullptr, 0);
        if (FAILED(gHr) || !pSample) {
            break;
        }

        BYTE* pDst = nullptr;
        if (SUCCEEDED(pSample->GetPointer(&pDst)) && pDst && pSample->GetSize() >= static_cast<LONG>(sampleBytes)) {
            if (isYuy2) {
                std::memcpy(pDst, stagingYuy2.data(), obslite::kVCamYuy2Bytes);
            } else {
                ConvertYuy2ToRgb24(
                    stagingYuy2.data(),
                    pDst,
                    obslite::kVCamWidth,
                    obslite::kVCamHeight,
                    bottomUpRgb);
            }
            pSample->SetActualDataLength(static_cast<LONG>(sampleBytes));
            REFERENCE_TIME rtStart = static_cast<REFERENCE_TIME>(frameIdx) * kFrameDuration100ns;
            REFERENCE_TIME rtEnd = rtStart + kFrameDuration100ns;
            pSample->SetTime(&rtStart, &rtEnd);
            pSample->SetSyncPoint(TRUE);
            pSample->SetDiscontinuity(frameIdx == 0 ? TRUE : FALSE);
            pSample->SetPreroll(FALSE);

            const HRESULT rHr = memInput->Receive(pSample);
            pSample->Release();
            if (rHr != S_OK) {
                break;
            }
        } else {
            pSample->Release();
            break;
        }

        if (!m_isRunning.load(std::memory_order_acquire)) {
            sentPausedPoster = true;
            continue;
        }

        ++frameIdx;
        const int64_t nextQpc = anchorQpc + (static_cast<int64_t>(frameIdx) * qpcFreq) / static_cast<int64_t>(obslite::kVCamFps);
        LARGE_INTEGER nowLi{};
        ::QueryPerformanceCounter(&nowLi);
        if (nowLi.QuadPart < nextQpc) {
            const DWORD waitMs = static_cast<DWORD>(std::clamp<int64_t>(
                ((nextQpc - nowLi.QuadPart) * 1000LL) / qpcFreq,
                1LL,
                50LL));
            if (::WaitForSingleObject(stopEv, waitMs) == WAIT_OBJECT_0) {
                break;
            }
        }
    }

    if (shm) {
        ::UnmapViewOfFile(shm);
    }
    if (hMap) {
        ::CloseHandle(hMap);
    }
    alloc->Release();
    memInput->Release();
    FreeMediaTypeFields(mt);
    ::CoUninitialize();
}

class CObsLiteClassFactory final : public IClassFactory {
public:
    CObsLiteClassFactory() { g_dllRefCount.fetch_add(1, std::memory_order_relaxed); }
    ~CObsLiteClassFactory() { g_dllRefCount.fetch_sub(1, std::memory_order_relaxed); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(m_ref.fetch_add(1, std::memory_order_relaxed) + 1); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = static_cast<ULONG>(m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (r == 0) delete this;
        return r;
    }

    STDMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;
        auto* filter = new CObsLiteVCamFilter();
        const HRESULT hr = filter->QueryInterface(riid, ppv);
        filter->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL fLock) override {
        if (fLock) g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        else g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    std::atomic<LONG> m_ref{1};
};

// DirectShow FilterData binary blob compatible with HKCU & HKLM SysDevEnum / FilterMapper2
std::vector<uint8_t> BuildLegacyFilterDataBlob() {
    // Version 2 binary layout written by DirectShow IFilterMapper2:
    // DWORD dwVersion (2), DWORD dwMerit (0x00200000), DWORD cPins (1), DWORD reserved (0)
    // followed by 1 REGFILTERPINS2 + 1 REGPINTYPES (MEDIATYPE_Video, MEDIASUBTYPE_YUY2).
    // Note: SysDevEnum only needs Instance CLSID & FriendlyName; omitting fragile binary offsets
    // isn't needed if IFilterMapper2 runs on HKLM, and for HKCU we can use CLSID + FriendlyName cleanly.
    std::vector<uint8_t> buf(sizeof(DWORD) * 4, 0u);
    DWORD* hdr = reinterpret_cast<DWORD*>(buf.data());
    hdr[0] = 2u;          // dwVersion
    hdr[1] = 0x00200000u; // MERIT_DO_NOT_USE (never auto-inserted unintentionally into decoders)
    hdr[2] = 0u;          // cPins (0 pin descriptors in fallback minimal FilterData)
    hdr[3] = 0u;
    return buf;
}

std::wstring GetDllPathW() {
    wchar_t path[MAX_PATH]{};
    const DWORD n = ::GetModuleFileNameW(g_hModule, path, MAX_PATH);
    return (n > 0 && n < MAX_PATH) ? std::wstring(path, n) : std::wstring();
}

bool WriteRegistrySz(HKEY root, const std::wstring& subKey, const wchar_t* valName, const std::wstring& data) {
    HKEY hKey = nullptr;
    if (::RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const DWORD bytes = static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t));
    const LSTATUS st = ::RegSetValueExW(hKey, valName, 0, REG_SZ, reinterpret_cast<const BYTE*>(data.c_str()), bytes);
    ::RegCloseKey(hKey);
    return (st == ERROR_SUCCESS);
}

bool RegisterComAndCategoryInRoot(HKEY classesRoot) {
    const std::wstring dllPath = GetDllPathW();
    if (dllPath.empty()) {
        return false;
    }

    const std::wstring clsidKey = std::wstring(L"CLSID\\") + kClsidStr;
    const std::wstring inprocKey = clsidKey + L"\\InprocServer32";
    const std::wstring instanceKey = std::wstring(L"CLSID\\") + kVideoInputCatStr + L"\\Instance\\" + kClsidStr;

    if (!WriteRegistrySz(classesRoot, clsidKey, nullptr, obslite::kVCamFriendlyName)) return false;
    if (!WriteRegistrySz(classesRoot, inprocKey, nullptr, dllPath)) return false;
    if (!WriteRegistrySz(classesRoot, inprocKey, L"ThreadingModel", L"Both")) return false;
    if (!WriteRegistrySz(classesRoot, instanceKey, L"FriendlyName", obslite::kVCamFriendlyName)) return false;
    if (!WriteRegistrySz(classesRoot, instanceKey, L"CLSID", kClsidStr)) return false;

    const auto filterData = BuildLegacyFilterDataBlob();
    HKEY hInst = nullptr;
    if (::RegOpenKeyExW(classesRoot, instanceKey.c_str(), 0, KEY_WRITE, &hInst) == ERROR_SUCCESS) {
        ::RegSetValueExW(hInst, L"FilterData", 0, REG_BINARY, filterData.data(), static_cast<DWORD>(filterData.size()));
        ::RegCloseKey(hInst);
    }
    return true;
}

void UnregisterFromRoot(HKEY classesRoot) {
    const std::wstring clsidKey = std::wstring(L"CLSID\\") + kClsidStr;
    const std::wstring instanceKey = std::wstring(L"CLSID\\") + kVideoInputCatStr + L"\\Instance\\" + kClsidStr;
    ::RegDeleteTreeW(classesRoot, instanceKey.c_str());
    ::RegDeleteTreeW(classesRoot, clsidKey.c_str());
}

HRESULT RegisterSystemWideWithMapper() {
    HKEY hkClasses = nullptr;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes", 0, KEY_WRITE, &hkClasses) != ERROR_SUCCESS) {
        return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
    }
    const bool comOk = RegisterComAndCategoryInRoot(hkClasses);
    ::RegCloseKey(hkClasses);
    if (!comOk) {
        return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
    }

    const HRESULT comHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFilterMapper2* mapper = nullptr;
    HRESULT hr = ::CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, reinterpret_cast<void**>(&mapper));
    if (SUCCEEDED(hr) && mapper) {
        const REGPINTYPES pinTypes[2] = {
            { &MEDIATYPE_Video, &MEDIASUBTYPE_YUY2 },
            { &MEDIATYPE_Video, &MEDIASUBTYPE_RGB24 }
        };
        REGFILTERPINS2 rfPin{};
        rfPin.dwFlags = REG_PINFLAG_B_OUTPUT;
        rfPin.cInstances = 1;
        rfPin.nMediaTypes = 2;
        rfPin.lpMediaType = pinTypes;
        rfPin.nMediums = 0;
        rfPin.lpMedium = nullptr;
        rfPin.clsPinCategory = &PIN_CATEGORY_CAPTURE;

        REGFILTER2 rf2{};
        rf2.dwVersion = 2;
        rf2.dwMerit = MERIT_DO_NOT_USE;
        rf2.cPins2 = 1;
        rf2.rgPins2 = &rfPin;

        hr = mapper->RegisterFilter(
            obslite::CLSID_ObsLiteVirtualCam,
            obslite::kVCamFriendlyName,
            nullptr,
            &CLSID_VideoInputDeviceCategory,
            kClsidStr,
            &rf2);
        mapper->Release();
    }
    if (SUCCEEDED(comHr)) {
        ::CoUninitialize();
    }
    return hr;
}

HRESULT RegisterPerUserFallback() {
    HKEY hkClasses = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes", 0, KEY_WRITE, &hkClasses) != ERROR_SUCCESS) {
        return SELFREG_E_CLASS;
    }
    const bool ok = RegisterComAndCategoryInRoot(hkClasses);
    ::RegCloseKey(hkClasses);
    return ok ? S_OK : SELFREG_E_CLASS;
}

} // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hModule = hinstDLL;
        ::DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return (g_dllRefCount.load(std::memory_order_acquire) <= 0) ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    if (rclsid != obslite::CLSID_ObsLiteVirtualCam) {
        *ppv = nullptr;
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    auto* factory = new CObsLiteClassFactory();
    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllRegisterServer() {
    const HRESULT sysHr = RegisterSystemWideWithMapper();
    if (SUCCEEDED(sysHr)) {
        return S_OK;
    }
    return RegisterPerUserFallback();
}

STDAPI DllUnregisterServer() {
    const HRESULT comHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFilterMapper2* mapper = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_FilterMapper2, nullptr, CLSCTX_INPROC_SERVER, IID_IFilterMapper2, reinterpret_cast<void**>(&mapper))) && mapper) {
        (void)mapper->UnregisterFilter(&CLSID_VideoInputDeviceCategory, kClsidStr, obslite::CLSID_ObsLiteVirtualCam);
        mapper->Release();
    }
    if (SUCCEEDED(comHr)) {
        ::CoUninitialize();
    }

    HKEY hkLocalClasses = nullptr;
    if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes", 0, KEY_WRITE, &hkLocalClasses) == ERROR_SUCCESS) {
        UnregisterFromRoot(hkLocalClasses);
        ::RegCloseKey(hkLocalClasses);
    }

    HKEY hkUserClasses = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes", 0, KEY_WRITE, &hkUserClasses) == ERROR_SUCCESS) {
        UnregisterFromRoot(hkUserClasses);
        ::RegCloseKey(hkUserClasses);
    }
    return S_OK;
}

STDAPI DllInstall(BOOL bInstall, LPCWSTR pszCmdLine) {
    if (!bInstall) {
        return DllUnregisterServer();
    }
    if (pszCmdLine && _wcsicmp(pszCmdLine, L"user") == 0) {
        return RegisterPerUserFallback();
    }
    return DllRegisterServer();
}
