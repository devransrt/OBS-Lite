#pragma once

#include "core/interfaces.h"
#include "core/types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace obslite {

class D3D11Context;

/// Windows.Graphics.Capture (WGC) backend for hardware-accelerated window capture.
class WgcCapture final : public ICaptureBackend {
public:
    static std::vector<WindowInfo> EnumCapturableWindows(uintptr_t excludeHwnd = 0);

    explicit WgcCapture(D3D11Context* ctx);
    ~WgcCapture() override;

    WgcCapture(const WgcCapture&) = delete;
    WgcCapture& operator=(const WgcCapture&) = delete;

    bool Initialize(const AppConfig& cfg, std::string& outError) override;
    void Shutdown() override;
    bool AcquireNextFrame(uint32_t timeoutMs, CapturedFrame& outFrame) override;
    void ReleaseFrame() override;
    void SetCaptureCursor(bool enabled) override;
    uint32_t GetWidth() const override;
    uint32_t GetHeight() const override;
    const char* GetName() const override { return "WGC Pencere"; }

private:
    struct Impl;

    D3D11Context* m_ctx = nullptr;
    std::shared_ptr<Impl> m_impl;
};

} // namespace obslite
