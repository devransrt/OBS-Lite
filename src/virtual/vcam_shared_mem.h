#pragma once

#include <windows.h>
#include <cstdint>

namespace obslite {

// {E5A4C912-7B38-4D62-9F0E-6A4B8C2D1E55}
inline constexpr GUID CLSID_ObsLiteVirtualCam = {
    0xE5A4C912u, 0x7B38u, 0x4D62u, { 0x9Fu, 0x0Eu, 0x6Au, 0x4Bu, 0x8Cu, 0x2Du, 0x1Eu, 0x55u }
};

inline constexpr const wchar_t* kVCamSharedMemName = L"Local\\OBSLite_VCam_FrameBuf_v1";
inline constexpr const wchar_t* kVCamFriendlyName  = L"OBS-Lite Virtual Camera";
inline constexpr uint32_t kVCamMagic               = 0x4F425356u; // 'OBSV'
inline constexpr uint32_t kVCamVersion             = 1u;
inline constexpr uint32_t kVCamWidth               = 1280u;
inline constexpr uint32_t kVCamHeight              = 720u;
inline constexpr uint32_t kVCamFps                 = 30u;
inline constexpr uint32_t kVCamSlots               = 3u;
inline constexpr uint32_t kVCamYuy2Bytes           = kVCamWidth * kVCamHeight * 2u;

struct VCamSharedBuffer {
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    volatile LONG active;
    volatile LONG writeSlot;
    volatile LONG64 frameSeq;
    volatile LONG64 heartbeatTickMs;
    alignas(64) uint8_t slots[kVCamSlots][kVCamYuy2Bytes];
};

} // namespace obslite
