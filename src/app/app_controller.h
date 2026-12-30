#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "audio/audio_mixer.h"
#include "capture/d3d11_context.h"
#include "capture/gpu_scaler.h"
#include "capture/scene_overlay.h"
#include "core/interfaces.h"
#include "core/types.h"
#include "encoder/mf_encoder.h"
#include "encoder/mp4_splicer.h"
#include "platform/hotkeys_tray.h"
#include "platform/overlay_osd.h"
#include "platform/sound_cues.h"
#include "platform/telemetry.h"
#include "platform/win32_shell.h"
#include "ui/main_window.h"
#include "ui/obs_theme.h"
#include "ui/settings_modal.h"
#include "virtual/virtual_cam_sender.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <wrl/client.h>

namespace obslite {

enum class ScreenshotPreset {
    Main = 0,
    SettingsStudioAudio = 1,
    SettingsVideo4k = 2,
    StatsWindow = 3,
    MainLight = 4,
    WelcomeModal = 5,
    SettingsVirtualDevices = 6,
    SettingsHotkeys = 7
};

/// Coordinates capture, GPU scaling, async hardware encoding, WASAPI + Studio DSP mixing,
/// DirectShow Virtual Camera, Virtual Microphone routing, Win32 shell/hotkeys/tray, OSD, and OBS Yami UI.
class AppController {
public:
    AppController() = default;
    ~AppController();

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    /// Launches the full interactive GUI application.
    int RunGui(HINSTANCE hInst);

    /// Renders a headless OBS-Lite Yami UI frame to PNG for automated visual verification.
    int RunScreenshotMode(
        HINSTANCE hInst,
        const std::wstring& outPngPath,
        ScreenshotPreset preset = ScreenshotPreset::Main,
        float dpiScale = 1.0f);

private:
    struct QueuedVideoFrame {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> nv12;
        int64_t timestamp100ns = 0;
        bool holdsPoolRef = false;
    };

    static constexpr size_t kMaxVideoQueueSize = 6; // Guarded by fixed 24-slot FIFO NV12 ring + in-flight tracking

    void RefreshDevices();
    bool StartAudioEngine(std::string& outError);
    void CaptureWorkerLoop();
    void VideoEncodeWorkerLoop();
    bool RebuildCaptureBackendLocked(
        const AppConfig& snapshot,
        std::unique_ptr<ICaptureBackend>& backend,
        std::string& outError);

    void StartRecording();
    void StopRecording();
    void WaitForPendingFinalize();
    void FinalizeRecordingWorker(
        std::wstring outFile,
        std::vector<CutInterval100ns> cuts,
        std::vector<double> bookmarks);
    void ToggleRecord();
    void TogglePause();
    void ToggleMicMute();
    void ToggleSpeedMultiplier(int targetSpeed);
    void TrimLastSeconds(int seconds);
    void RequestInstantScreenshot();
    void AddChapterBookmark();
    void SplitRecordingNow();
    void ToggleStudioVoiceHotkey();
    void TogglePrivacyBlackout();
    void AddImageOverlayDialog();
    int64_t MapRealQpcToOutput100ns(int64_t realQpc) const;
    ID3D11Texture2D* EnsureBlackNv12Texture(uint32_t width, uint32_t height);
    void ShowMacroToast(const std::wstring& wideMsg, const std::string& utf8Msg);
    void ToggleVirtualCam();
    void RegisterVirtualCam(bool systemWideUac);
    void UnregisterVirtualCam();
    VirtualDevicesUiState BuildVirtualDevicesState() const;
    void OpenRecordingsFolder();
    void PlayLastRecording();
    void UpdateOsdOverlay(const TelemetrySnapshot* optionalSnap = nullptr);
    void SyncAudioDsp();
    void ApplyActiveTheme();
    void HandleTrayCommand(TrayCommand cmd);

    void RenderMainUiFrame(
        const TelemetrySnapshot& telemetry,
        void* previewSrv,
        uint32_t previewW,
        uint32_t previewH);

    TelemetrySnapshot BuildTelemetrySnapshot();

    AppConfig m_cfg{};
    UiDevicesState m_devices{};
    ObsTheme::Fonts m_fonts{};

    D3D11Context m_d3d;
    GpuScaler m_gpuScaler;
    SceneOverlayManager m_sceneOverlays;
    MFEncoder m_encoder;
    AudioEngine m_audio;
    VirtualCamSender m_vcam;
    Win32Shell m_shell;
    HotkeysAndTray m_hotkeysTray;
    RecordingOsdOverlay m_osd;
    SoundCues m_soundCues;
    ProcessTelemetry m_procTelemetry;
    ObsMainWindow m_mainWindow;

    static constexpr UINT_PTR kOsdTimerId = 777;
    static constexpr UINT kMsgRefreshOsd = WM_APP + 2;

    std::mutex m_cfgSyncMutex;
    AppConfig m_workerCfgSnapshot{};
    std::atomic<bool> m_captureReconfigRequested{true};
    std::atomic<bool> m_cursorSettingDirty{false};
    std::atomic<bool> m_previewRenderDesired{true};

    std::mutex m_videoQueueMutex;
    std::condition_variable m_videoQueueCv;
    std::condition_variable m_encodeIdleCv;
    std::deque<QueuedVideoFrame> m_videoQueue;
    bool m_encodingActive = false;

    std::atomic<int> m_inFlightAudioCalls{0};
    std::atomic<RecordState> m_recordState{RecordState::Idle};
    std::atomic<bool> m_appRunning{false};
    std::atomic<bool> m_quitRequested{false};
    std::thread m_captureThread;
    std::thread m_encodeThread;
    std::thread m_finalizeThread;

    int64_t m_qpcFreq = 10000000LL;
    std::atomic<int64_t> m_recStartQpc{0};
    std::atomic<int64_t> m_recPausedAccumQpc{0};
    std::atomic<int64_t> m_recPauseEnteredQpc{0};
    std::atomic<uint64_t> m_encodedFrames{0};
    std::atomic<uint64_t> m_droppedFrames{0};
    std::atomic<double> m_actualFps{0.0};
    std::atomic<double> m_avgGpuScaleMs{0.0};

    std::mutex m_statusMutex;
    std::string m_activeEncoderName = "Intel QSV H.264";
    std::string m_activeCaptureName = "DXGI DDA";
    std::string m_lastError;
    std::wstring m_lastOutputFile;
    std::wstring m_activeOutputFile;

    // Live Recording Macros state (2x/4x speed, lossless cuts, chapters, blackout, instant PNG, toast)
    mutable std::mutex m_timelineMutex;
    int64_t m_tlLastRealQpc = 0;
    int64_t m_tlAccumOut100ns = 0;
    int m_tlSpeed = 1;
    std::atomic<int> m_speedMultiplier{1};

    std::mutex m_audioSpeedMutex;
    std::vector<int16_t> m_audioSpeedMixedAccum;
    std::vector<int16_t> m_audioSpeedMicAccum;
    int m_audioSpeedChunksHeld = 0;
    int m_audioSpeedLastRate = 1;
    int64_t m_audioSpeedFirstQpc = 0;

    std::mutex m_cutMutex;
    std::vector<CutInterval100ns> m_cutIntervals;
    int64_t m_totalTrimmed100ns = 0;
    std::vector<double> m_bookmarkSec;

    std::atomic<bool> m_privacyBlackout{false};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_blackNv12Tex;
    uint32_t m_blackNv12W = 0;
    uint32_t m_blackNv12H = 0;

    std::atomic<bool> m_screenshotRequested{false};

    mutable std::mutex m_toastMutex;
    std::wstring m_toastWide;
    std::string m_toastUtf8;
    uint64_t m_toastExpireTickMs = 0;
};

} // namespace obslite
