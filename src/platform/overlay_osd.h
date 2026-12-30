#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "core/types.h"
#include <cstdint>
#include <string>

namespace obslite {

/// Capture-excluded top-most translucent Win32 OSD pill showing live REC/PAUSED timer,
/// active speed multiplier, privacy mode, Mic Mute status, and transient macro toasts.
class RecordingOsdOverlay {
public:
    RecordingOsdOverlay() = default;
    ~RecordingOsdOverlay();

    RecordingOsdOverlay(const RecordingOsdOverlay&) = delete;
    RecordingOsdOverlay& operator=(const RecordingOsdOverlay&) = delete;

    bool Initialize(HINSTANCE hInst);
    void Shutdown();

    /// Updates visibility, text, and screen placement. Repaints only when visible state/seconds/badges change.
    void Update(
        bool enabled,
        RecordState state,
        double elapsedSec,
        bool micMuted,
        int cornerIndex,
        int monitorIndex,
        int speedMultiplier = 1,
        bool privacyBlackout = false,
        const std::wstring& toastText = {});

    bool IsCaptureExcluded() const { return m_captureExcluded; }
    bool IsVisible() const { return m_visible; }

private:
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void RenderPill(
        RecordState state,
        int totalSec,
        bool micMuted,
        int cornerIndex,
        int monitorIndex,
        int speedMultiplier,
        bool privacyBlackout,
        const std::wstring& toastText);
    void ComputeWindowPosition(int width, int height, int cornerIndex, int monitorIndex, int& outX, int& outY) const;

    HINSTANCE m_hInst = nullptr;
    HWND m_hwnd = nullptr;
    HFONT m_fontBold = nullptr;
    HFONT m_fontBadge = nullptr;
    bool m_classRegistered = false;
    bool m_captureExcluded = false;
    bool m_visible = false;

    RecordState m_lastState = RecordState::Idle;
    int m_lastSec = -1;
    bool m_lastMicMuted = false;
    int m_lastCorner = -1;
    int m_lastMonitor = -1;
    int m_lastSpeedMultiplier = 1;
    bool m_lastPrivacyBlackout = false;
    std::wstring m_lastToastText;
};

} // namespace obslite
