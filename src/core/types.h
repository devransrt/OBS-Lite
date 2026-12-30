#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace obslite {

enum class CaptureMode : uint8_t {
    DisplayDXGI = 0,
    WindowWGC = 1
};

enum class AppTheme : uint8_t {
    Dark = 0,
    Light = 1
};

enum class PreviewQuality : uint8_t {
    Low360p = 0,      // 640 max width (Ultra Hafif)
    Balanced720p = 1, // 1280 max width (HD)
    High1080p = 2,    // 1920 max width (Full HD)
    UltraSource = 3   // 3840 max width (4K / Kaynak Tam Kalite)
};

inline constexpr uint32_t PreviewQualityMaxWidth(PreviewQuality q) {
    switch (q) {
        case PreviewQuality::Low360p:      return 640u;
        case PreviewQuality::Balanced720p: return 1280u;
        case PreviewQuality::High1080p:    return 1920u;
        case PreviewQuality::UltraSource:
        default:                           return 3840u;
    }
}

enum class OverlaySourceType : uint8_t {
    Image = 0,
    Webcam = 1
};

struct WebcamDeviceInfo {
    std::wstring name;
    std::wstring symLink;
};

struct SceneOverlayConfig {
    uint32_t id = 1;
    OverlaySourceType type = OverlaySourceType::Image;
    std::wstring name;
    std::wstring pathOrSymLink;
    float normX = 0.72f;
    float normY = 0.68f;
    float normW = 0.25f;
    float normH = 0.25f;
    float aspect = 1.777778f;
    float opacity = 1.0f;
    bool visible = true;
    bool locked = false;
    bool mirrorX = false;
};

enum class VideoCodec : uint8_t {
    H264_QSV = 0,
    HEVC_QSV = 1,
    H264_SW_FALLBACK = 2
};

enum class RecordState : uint8_t {
    Idle = 0,
    Starting = 1,
    Recording = 2,
    Paused = 3,
    Stopping = 4
};

enum class QualityPreset : uint8_t {
    MinecraftPerformance = 0, // 1280x720@60, H264 HW, 8500 kbps
    FullHdBalanced = 1,       // 1920x1080@30, H264 HW, 12000 kbps
    FullHd60Fast = 2,         // 1920x1080@60, H264 HW, 16000 kbps
    HevcCompact = 3,          // 1920x1080@30, HEVC HW, 7500 kbps
    Qhd1440p60 = 4,           // 2560x1440@60, H264 HW, 24000 kbps
    Uhd4k30 = 5,              // 3840x2160@30, H264 HW, 35000 kbps
    Uhd4k60 = 6,              // 3840x2160@60, HEVC HW, 50000 kbps
    Custom = 7
};

inline constexpr uint32_t kHotkeyModAlt   = 0x0001u;
inline constexpr uint32_t kHotkeyModCtrl  = 0x0002u;
inline constexpr uint32_t kHotkeyModShift = 0x0004u;

inline constexpr uint32_t MakeHotkey(uint32_t vk, uint32_t mods = 0) {
    return (vk & 0xFFFFu) | ((mods & 0x7u) << 16);
}
inline constexpr uint32_t HotkeyVk(uint32_t packed) { return packed & 0xFFFFu; }
inline constexpr uint32_t HotkeyMods(uint32_t packed) { return (packed >> 16) & 0x7u; }

struct MonitorInfo {
    int index = 0;
    std::wstring name;
    int width = 1920;
    int height = 1080;
    int refreshHz = 60;
    bool isPrimary = true;
};

struct WindowInfo {
    uintptr_t hwnd = 0;
    std::wstring title;
    std::wstring processName;
    int width = 0;
    int height = 0;
};

struct AudioDeviceInfo {
    std::wstring id;
    std::wstring name;
    bool isDefault = false;
};

struct AppConfig {
    // Video (T480s Varsayılan: 720p60 Akıcı Minecraft Profili)
    CaptureMode captureMode = CaptureMode::DisplayDXGI;
    int monitorIndex = 0;
    std::wstring targetWindowTitle;
    uintptr_t targetHwnd = 0;
    uint32_t outputWidth = 1280;
    uint32_t outputHeight = 720;
    uint32_t fps = 60;
    bool captureCursor = true;
    bool previewEnabled = true;
    bool autoPausePreviewOnRecord = true;
    PreviewQuality previewQuality = PreviewQuality::High1080p;

    // Encoder (Intel QSV)
    QualityPreset activePreset = QualityPreset::MinecraftPerformance;
    VideoCodec codec = VideoCodec::H264_QSV;
    uint32_t videoBitrateKbps = 8500;
    uint32_t keyframeIntervalSec = 2;
    uint32_t audioBitrateKbps = 192;

    // Audio
    std::wstring desktopDeviceId; // Boş = Windows Varsayılan Çıkış
    std::wstring micDeviceId;     // Boş = Windows Varsayılan Mikrofon (Realtek + RNNoise)
    float desktopVolume = 1.0f;   // 0.0 .. 1.5
    float micVolume = 1.0f;       // 0.0 .. 1.5
    bool desktopMuted = false;
    bool micMuted = false;
    bool captureDesktopAudio = true;
    bool captureMicAudio = true;
    bool multiTrackAudio = false; // Ayrı ses izleri (Track 1: Karışım/Masaüstü, Track 2: Mikrofon)
    bool micNoiseGateEnabled = false;
    float micGateOpenDb = -48.0f;
    float micGateCloseDb = -54.0f;
    float micGainBoostDb = 6.0f; // 0.0 .. 24.0 dB (kısık konuşma ve uzak mikrofon desteği)
    bool desktopDuckingEnabled = false;
    float desktopDuckAmountDb = -8.0f;

    // Studio Voice (Mini Broadcast DSP)
    bool studioVoiceEnabled = false;
    bool micSpectralDenoise = true;
    float micDenoiseStrength = 0.75f; // 0.0 .. 1.0
    bool micHighPass80Hz = true;
    bool micStudioEq = true;
    bool micCompressor = true;

    // Virtual Camera
    bool virtualCamEnabled = false;

    // Output & Hotkeys
    std::wstring outputDirectory; // Boş = %USERPROFILE%\Videos\Kayitlar
    uint32_t hotkeyRecordToggle = MakeHotkey(0x78u); // F9
    uint32_t hotkeyPauseToggle  = MakeHotkey(0x79u); // F10
    uint32_t hotkeyMicMute      = MakeHotkey(0x77u); // F8

    // Live Recording Key Combinations (default OFF at first start; introduced on Welcome screen)
    bool liveMacrosEnabled          = false;
    uint32_t hotkeyTrimSeconds      = 5;
    uint32_t hotkeySpeed2x          = MakeHotkey(0x7Bu);                               // F12
    uint32_t hotkeySpeed4x          = MakeHotkey(0x7Bu, kHotkeyModShift);              // Shift + F12
    uint32_t hotkeyTrimLast         = MakeHotkey(0x7Au);                               // F11
    uint32_t hotkeyTrimLast10       = MakeHotkey(0x7Au, kHotkeyModShift);              // Shift + F11
    uint32_t hotkeyScreenshot       = MakeHotkey(0x7Au, kHotkeyModCtrl);               // Ctrl + F11
    uint32_t hotkeyBookmark         = MakeHotkey(0x76u);                               // F7
    uint32_t hotkeySplitFile        = MakeHotkey(0x78u, kHotkeyModCtrl);               // Ctrl + F9
    uint32_t hotkeyStudioVoice      = MakeHotkey(0x77u, kHotkeyModCtrl);               // Ctrl + F8
    uint32_t hotkeyPrivacyBlackout  = MakeHotkey('B', kHotkeyModCtrl | kHotkeyModShift); // Ctrl + Shift + B

    bool minimizeToTrayOnRecord = false;
    bool showRecordingOverlay = true;
    int overlayCorner = 0; // 0: Sol Üst, 1: Sağ Üst, 2: Sol Alt, 3: Sağ Alt
    bool playHotkeySounds = true;

    // UI Scene & Layout Selection
    int activeSceneIndex = 0; // 0: Tam Ekran / Oyun, 1: Pencere Kaydı, 2: Masaüstü
    float dockHeightRatio = 0.31f;
    AppTheme theme = AppTheme::Dark;
    bool onboardingCompleted = false;

    // OBS-style Scene Overlay Layers (Images / Webcam PiP)
    uint32_t nextOverlayId = 1;
    std::vector<SceneOverlayConfig> overlays;
};

inline void ApplyQualityPreset(AppConfig& cfg, QualityPreset preset) {
    cfg.activePreset = preset;
    switch (preset) {
        case QualityPreset::MinecraftPerformance:
            cfg.outputWidth = 1280;
            cfg.outputHeight = 720;
            cfg.fps = 60;
            cfg.codec = VideoCodec::H264_QSV;
            cfg.videoBitrateKbps = 8500;
            cfg.audioBitrateKbps = 192;
            break;
        case QualityPreset::FullHdBalanced:
            cfg.outputWidth = 1920;
            cfg.outputHeight = 1080;
            cfg.fps = 30;
            cfg.codec = VideoCodec::H264_QSV;
            cfg.videoBitrateKbps = 12000;
            cfg.audioBitrateKbps = 192;
            break;
        case QualityPreset::FullHd60Fast:
            cfg.outputWidth = 1920;
            cfg.outputHeight = 1080;
            cfg.fps = 60;
            cfg.codec = VideoCodec::H264_QSV;
            cfg.videoBitrateKbps = 20000;
            cfg.audioBitrateKbps = 192;
            break;
        case QualityPreset::HevcCompact:
            cfg.outputWidth = 1920;
            cfg.outputHeight = 1080;
            cfg.fps = 30;
            cfg.codec = VideoCodec::HEVC_QSV;
            cfg.videoBitrateKbps = 7500;
            cfg.audioBitrateKbps = 192;
            break;
        case QualityPreset::Qhd1440p60:
            cfg.outputWidth = 2560;
            cfg.outputHeight = 1440;
            cfg.fps = 60;
            cfg.codec = VideoCodec::H264_QSV;
            cfg.videoBitrateKbps = 30000;
            cfg.audioBitrateKbps = 192;
            break;
        case QualityPreset::Uhd4k30:
            cfg.outputWidth = 3840;
            cfg.outputHeight = 2160;
            cfg.fps = 30;
            cfg.codec = VideoCodec::H264_QSV;
            cfg.videoBitrateKbps = 45000;
            cfg.audioBitrateKbps = 192;
            break;
        case QualityPreset::Uhd4k60:
            cfg.outputWidth = 3840;
            cfg.outputHeight = 2160;
            cfg.fps = 60;
            cfg.codec = VideoCodec::HEVC_QSV;
            cfg.videoBitrateKbps = 65000;
            cfg.audioBitrateKbps = 192;
            break;
        case QualityPreset::Custom:
        default:
            break;
    }
}

struct MeterSnapshot {
    float peakL = -60.0f;
    float peakR = -60.0f;
    float rmsL = -60.0f;
    float rmsR = -60.0f;
};

struct AudioMeterState {
    std::atomic<float> peakL{-60.0f};
    std::atomic<float> peakR{-60.0f};
    std::atomic<float> rmsL{-60.0f};
    std::atomic<float> rmsR{-60.0f};

    MeterSnapshot Load() const {
        return MeterSnapshot{
            peakL.load(std::memory_order_relaxed),
            peakR.load(std::memory_order_relaxed),
            rmsL.load(std::memory_order_relaxed),
            rmsR.load(std::memory_order_relaxed)
        };
    }

    void Reset() {
        peakL.store(-60.0f, std::memory_order_relaxed);
        peakR.store(-60.0f, std::memory_order_relaxed);
        rmsL.store(-60.0f, std::memory_order_relaxed);
        rmsR.store(-60.0f, std::memory_order_relaxed);
    }
};

struct TelemetrySnapshot {
    RecordState state = RecordState::Idle;
    double elapsedSec = 0.0;
    double actualFps = 0.0;
    uint64_t encodedFrames = 0;
    uint64_t droppedFrames = 0;
    float processCpuPercent = 0.0f;
    float processRamMB = 0.0f;
    double avgGpuScaleMs = 0.0;
    uint64_t currentRecordingBytes = 0;
    double diskFreeGB = 0.0;
    bool micGateOpen = true;
    float activeDuckGainDb = 0.0f;
    bool studioVoiceActive = false;
    float studioDenoiseGainDb = 0.0f;
    bool micMonitorActive = false;
    bool virtualCamActive = false;
    int recordingSpeedMultiplier = 1;
    double totalTrimmedSec = 0.0;
    uint32_t bookmarkCount = 0;
    bool privacyBlackoutActive = false;
    std::string lastMacroToast;
    std::string activeEncoderName = "Intel QSV H.264";
    std::string activeCaptureName = "DXGI DDA";
    std::string lastError;
    std::wstring lastOutputFile;
};

} // namespace obslite
