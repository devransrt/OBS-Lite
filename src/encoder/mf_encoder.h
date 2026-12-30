#pragma once

#include "core/interfaces.h"
#include "core/types.h"

#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct IMFDXGIDeviceManager;

namespace obslite {

/// Hardware-accelerated Media Foundation encoder (Intel QSV H.264 / HEVC with
/// automatic software H.264 fallback) and MP4 container muxer.
class MFEncoder final : public IVideoEncoder {
public:
    MFEncoder(ID3D11Device* d3dDevice = nullptr,
              ID3D11DeviceContext* d3dCtx = nullptr,
              IMFDXGIDeviceManager* dxgiManager = nullptr);
    ~MFEncoder() override;

    MFEncoder(const MFEncoder&) = delete;
    MFEncoder& operator=(const MFEncoder&) = delete;
    MFEncoder(MFEncoder&&) = delete;
    MFEncoder& operator=(MFEncoder&&) = delete;

    /// Updates D3D11 and MF DXGI device manager pointers when not recording.
    void SetD3DContext(ID3D11Device* d3dDevice,
                       ID3D11DeviceContext* d3dCtx,
                       IMFDXGIDeviceManager* dxgiManager);

    bool Start(const std::wstring& outputPath,
               const AppConfig& cfg,
               bool enableAudio,
               std::string& outError) override;

    bool SubmitVideoFrame(ID3D11Texture2D* nv12Texture, int64_t timestamp100ns) override;

    bool SubmitAudioPcm(const int16_t* interleavedStereo,
                        uint32_t frameCount,
                        int64_t timestamp100ns) override;

    bool SubmitAudioMicPcm(const int16_t* interleavedStereo,
                           uint32_t frameCount,
                           int64_t timestamp100ns) override;

    void SetPaused(bool paused) override;

    /// Requests the active video encoder to emit an IDR keyframe on the next submitted frame.
    void RequestKeyFrame();

    bool StopAndFinalize(std::string& outError) override;

    std::string GetActiveEncoderName() const override;
    bool IsDxgiBufferMode() const;

    /// Probes available GPU hardware encoder MFT (NVIDIA NVENC / AMD AMF / Intel QSV).
    static std::string ProbeHardwareEncoderName(VideoCodec codec);

    /// Headless 1-second 1280x720@60fps NV12 + 48kHz stereo PCM self-test.
    static bool RunEncoderSelfTest(const std::wstring& outMp4Path, std::string& outLog);

    /// Headless 1-second 3840x2160@30fps 4K UHD NV12 + 48kHz stereo PCM self-test.
    static bool RunEncoder4kSelfTest(const std::wstring& outMp4Path, std::string& outLog);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace obslite
