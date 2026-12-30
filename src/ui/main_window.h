#pragma once

#include "core/types.h"
#include "ui/obs_theme.h"
#include "ui/settings_modal.h"
#include "ui/welcome_modal.h"

#include <cstdint>
#include <functional>
#include <string>

namespace obslite {

struct MainWindowCallbacks {
    std::function<void()> onStartStopRecord;
    std::function<void()> onPauseResumeRecord;
    std::function<void()> onOpenRecordingsFolder;
    std::function<void()> onPlayLastRecording;
    std::function<void()> onExitRequested;
    std::function<void(QualityPreset)> onApplyPreset;
    std::function<void()> onCaptureSettingsChanged;
    std::function<void()> onAudioLevelsChanged;
    std::function<void()> onAudioDspChanged;
    std::function<void()> onLayoutChanged;
    std::function<void()> onThemeChanged;
    std::function<void()> onOnboardingCompleted;
    std::function<void()> onRefreshDevices;
    std::function<void(const AppConfig&)> onApplySettings;
    std::function<void()> onBrowseOutputFolder;
    std::function<void()> onToggleVirtualCam;
    std::function<void(bool systemWideUac)> onRegisterVirtualCam;
    std::function<void()> onUnregisterVirtualCam;
    std::function<void()> onOverlaysChanged;
    std::function<void()> onAddImageOverlay;
    std::function<bool(bool enabled, std::string& outError)> onSetMicMonitor;
    std::function<void(const AppConfig& draftCfg)> onPreviewAudioSettings;
    std::function<void()> onRevertAudioPreview;
};

class ObsMainWindow {
public:
    void OpenSettings(const AppConfig& cfg, SettingsCategory category = SettingsCategory::General);
    void OpenWelcome(const AppConfig& cfg, const std::string& detectedEncoder, const std::string& primaryMonitorDesc);
    void SetStatsWindowOpen(bool open) { m_statsOpen = open; }
    void NotifyOutputFolderBrowsed(const std::wstring& dir);
    bool IsListeningHotkey() const { return m_settingsModal.IsListeningHotkey(); }

    void Render(
        AppConfig& cfg,
        const TelemetrySnapshot& telemetry,
        const UiDevicesState& devices,
        const VirtualDevicesUiState& virtualDev,
        const MeterSnapshot& desktopMeter,
        const MeterSnapshot& micMeter,
        void* previewSrv,
        uint32_t previewW,
        uint32_t previewH,
        const ObsTheme::Fonts& fonts,
        const MainWindowCallbacks& cb);

private:
    void RenderMenuBar(AppConfig& cfg, const TelemetrySnapshot& telemetry, const VirtualDevicesUiState& virtualDev, const MainWindowCallbacks& cb);
    void RenderPreviewCanvas(
        AppConfig& cfg,
        const TelemetrySnapshot& telemetry,
        void* previewSrv,
        uint32_t previewW,
        uint32_t previewH,
        const ObsTheme::Fonts& fonts,
        const MainWindowCallbacks& cb,
        float height);
    void RenderDockRow(
        AppConfig& cfg,
        const TelemetrySnapshot& telemetry,
        const UiDevicesState& devices,
        const VirtualDevicesUiState& virtualDev,
        const MeterSnapshot& desktopMeter,
        const MeterSnapshot& micMeter,
        const ObsTheme::Fonts& fonts,
        const MainWindowCallbacks& cb,
        float height);
    void RenderScenesDock(AppConfig& cfg, const ObsTheme::Fonts& fonts, const MainWindowCallbacks& cb, float width, float height);
    void RenderSourcesDock(AppConfig& cfg, const UiDevicesState& devices, const ObsTheme::Fonts& fonts, const MainWindowCallbacks& cb, float width, float height);
    void RenderMixerDock(AppConfig& cfg, const MeterSnapshot& desktopMeter, const MeterSnapshot& micMeter, const ObsTheme::Fonts& fonts, const MainWindowCallbacks& cb, float width, float height);
    void RenderControlsDock(const AppConfig& cfg, const TelemetrySnapshot& telemetry, const VirtualDevicesUiState& virtualDev, const ObsTheme::Fonts& fonts, const MainWindowCallbacks& cb, float width, float height);
    void RenderStatusBar(const AppConfig& cfg, const TelemetrySnapshot& telemetry, const ObsTheme::Fonts& fonts, float height);
    void RenderStatsWindow(const AppConfig& cfg, const TelemetrySnapshot& telemetry, const ObsTheme::Fonts& fonts);
    void RenderAboutModal(const AppConfig& cfg, const TelemetrySnapshot& telemetry, const ObsTheme::Fonts& fonts);

    enum class OverlayDragMode {
        None = 0,
        Move = 1,
        ResizeTL = 2,
        ResizeTR = 3,
        ResizeBL = 4,
        ResizeBR = 5
    };

    SettingsModal m_settingsModal;
    WelcomeModal m_welcomeModal;
    bool m_sourceLocked = false;
    bool m_requestOpenAbout = false;
    bool m_aboutOpen = false;
    bool m_statsOpen = false;
    uint32_t m_selectedOverlayId = 0;
    OverlayDragMode m_dragMode = OverlayDragMode::None;
    ImVec2 m_dragStartMouse{};
    float m_dragOrigX = 0.0f;
    float m_dragOrigY = 0.0f;
    float m_dragOrigW = 0.25f;
    float m_dragOrigH = 0.25f;
};

} // namespace obslite
