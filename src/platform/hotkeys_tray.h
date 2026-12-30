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
#include <functional>
#include <string>
#include <vector>

namespace obslite {

enum class TrayCommand {
    ToggleShowWindow,
    ToggleRecord,
    TogglePause,
    ToggleMicMute,
    ToggleSpeed2x,
    ToggleSpeed4x,
    TrimLastSeconds,
    TrimLast10Seconds,
    TakeScreenshot,
    AddBookmark,
    SplitRecording,
    ToggleStudioVoice,
    TogglePrivacyBlackout,
    OpenOutputFolder,
    ExitApp
};

/// Returns a readable key combination name (e.g. "Ctrl + F11", "Shift + F12", "F9").
std::string VirtualKeyToName(uint32_t packedHotkey);

/// Manages global Raw Input keyboard shortcuts (RIDEV_INPUTSINK) and Windows system tray icon + menu.
class HotkeysAndTray {
public:
    HotkeysAndTray() = default;
    ~HotkeysAndTray();

    HotkeysAndTray(const HotkeysAndTray&) = delete;
    HotkeysAndTray& operator=(const HotkeysAndTray&) = delete;

    bool Initialize(HWND hwnd, HICON baseIcon, const AppConfig& cfg, std::function<void(TrayCommand)> onCmd);
    void Shutdown();

    /// Rebuilds active hotkey bindings from cfg. Returns true when Raw Input device is armed.
    bool UpdateHotkeys(const AppConfig& cfg);

    /// Temporarily suspends hotkey firing (e.g. while capturing a new shortcut inside Settings).
    void SetSuspended(bool suspended);

    /// Processes a raw keyboard transition (`explicitModsMask < 0` queries live modifier state).
    bool HandleRawKeyboardEvent(uint32_t vk, bool isKeyDown, int explicitModsMask = -1);

    /// Updates tray tooltip and status badge icon according to the current recording state.
    void SetRecordingState(RecordState state);

    /// Processes WM_INPUT, tray callback (WM_USER + 101), and TaskbarCreated messages.
    bool HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    /// Runs an automated verification test of Raw Input registration, modifier combos, and suspension.
    static bool RunHotkeysSelfTest(std::string& outReport);

private:
    struct HotkeyBinding {
        uint32_t vk = 0;
        uint32_t mods = 0;
        TrayCommand cmd = TrayCommand::ToggleRecord;
    };

    void UnregisterAllHotkeys();
    bool AddTrayIcon();
    void ShowContextMenu();
    HICON CreateBadgeIcon(HICON baseIcon, COLORREF dotColor);

    HWND m_hwnd = nullptr;
    HICON m_baseIcon = nullptr;
    HICON m_recordingIcon = nullptr;
    HICON m_pausedIcon = nullptr;
    std::function<void(TrayCommand)> m_onCmd;

    RecordState m_state = RecordState::Idle;
    bool m_initialized = false;
    bool m_trayAdded = false;
    bool m_rawInputRegistered = false;
    bool m_suspended = false;
    bool m_keyDown[256]{};
    bool m_modCtrl = false;
    bool m_modAlt = false;
    bool m_modShift = false;
    UINT m_taskbarCreatedMsg = 0;

    std::vector<HotkeyBinding> m_bindings;
};

} // namespace obslite
