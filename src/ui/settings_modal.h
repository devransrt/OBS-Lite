#pragma once

#include "core/types.h"
#include "ui/obs_theme.h"

#include <string>
#include <vector>

namespace obslite {

struct UiDevicesState {
    std::vector<MonitorInfo> monitors;
    std::vector<WindowInfo> windows;
    std::vector<AudioDeviceInfo> playbackDevices;
    std::vector<AudioDeviceInfo> captureDevices;
    std::vector<WebcamDeviceInfo> webcams;
};

struct VirtualDevicesUiState {
    int vcamRegStatus = 0; // 0: NotInstalled, 1: UserRegistered, 2: SystemRegistered
    bool vcamActive = false;
    uint64_t vcamFramesSent = 0;
};

struct SettingsModalActions {
    bool applied = false;
    bool browseOutputDir = false;
    bool refreshDevices = false;
    bool toggleVirtualCam = false;
    bool registerVirtualCamAdmin = false;
    bool registerVirtualCamUser = false;
    bool unregisterVirtualCam = false;
    bool toggleMicMonitor = false;
    bool stopMicMonitor = false;
    bool previewAudioDraft = false;
    bool revertAudioPreview = false;
};

enum class SettingsCategory : int {
    General = 0,
    Output = 1,
    Audio = 2,
    Video = 3,
    VirtualDevices = 4,
    Hotkeys = 5,
    Performance = 6
};

class SettingsModal {
public:
    void Open(const AppConfig& currentCfg);
    void Open(const AppConfig& currentCfg, SettingsCategory initialCategory);
    bool IsOpen() const;
    bool IsListeningHotkey() const { return m_isOpen && m_listeningHotkey != HotkeyTarget::None; }
    const AppConfig& GetDraftConfig() const { return m_draftCfg; }
    void UpdateOutputDirectory(const std::wstring& dir);
    void SetMonitorError(const std::string& err) { m_monitorError = err; }

    SettingsModalActions Render(
        const UiDevicesState& devices,
        const VirtualDevicesUiState& virtualDev,
        const TelemetrySnapshot& telemetry,
        const MeterSnapshot& micMeter,
        const ObsTheme::Fonts& fonts,
        const AppConfig& liveCfg);

private:
    enum class HotkeyTarget : int {
        None = 0,
        RecordToggle = 1,
        PauseToggle = 2,
        MicMute = 3,
        Speed2x = 4,
        Speed4x = 5,
        TrimLast = 6,
        TrimLast10 = 7,
        Screenshot = 8,
        Bookmark = 9,
        SplitFile = 10,
        StudioVoice = 11,
        PrivacyBlackout = 12
    };

    static bool AudioSettingsDiffer(const AppConfig& a, const AppConfig& b);

    void RenderCategoryList(const ObsTheme::Fonts& fonts);
    void RenderGeneralTab();
    void RenderOutputTab(SettingsModalActions& actions);
    void RenderAudioTab(
        const UiDevicesState& devices,
        const TelemetrySnapshot& telemetry,
        const MeterSnapshot& micMeter,
        const ObsTheme::Fonts& fonts,
        SettingsModalActions& actions);
    void RenderVideoTab(const UiDevicesState& devices, SettingsModalActions& actions);
    void RenderVirtualDevicesTab(const UiDevicesState& devices, const VirtualDevicesUiState& virtualDev, SettingsModalActions& actions);
    void RenderHotkeysTab(const ObsTheme::Fonts& fonts);
    void RenderPerformanceTab();
    void PollHotkeyCapture();

    AppConfig m_draftCfg{};
    AppConfig m_lastPreviewAudioCfg{};
    SettingsCategory m_category = SettingsCategory::General;
    bool m_isOpen = false;
    bool m_requestOpenPopup = false;
    bool m_audioPreviewActive = false;
    std::string m_monitorError;
    HotkeyTarget m_listeningHotkey = HotkeyTarget::None;
    bool m_prevKeyStates[256]{};
};

} // namespace obslite
