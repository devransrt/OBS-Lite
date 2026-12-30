#include "platform/hotkeys_tray.h"
#include "platform/config_store.h"

#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <sstream>
#include <vector>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

namespace obslite {

namespace {

constexpr UINT kTrayIconId = 1;
constexpr UINT kTrayCallbackMsg = WM_USER + 101;

constexpr int kHotkeyIdRecord      = 1;
constexpr int kHotkeyIdPause       = 2;
constexpr int kHotkeyIdMicMute     = 3;
constexpr int kHotkeyIdSpeed2x     = 4;
constexpr int kHotkeyIdSpeed4x     = 5;
constexpr int kHotkeyIdTrim5       = 6;
constexpr int kHotkeyIdTrim10      = 7;
constexpr int kHotkeyIdScreenshot  = 8;
constexpr int kHotkeyIdBookmark    = 9;
constexpr int kHotkeyIdSplit       = 10;
constexpr int kHotkeyIdStudioVoice = 11;
constexpr int kHotkeyIdPrivacy     = 12;

constexpr UINT kMenuCmdShowHide = 1001;
constexpr UINT kMenuCmdToggleRecord = 1002;
constexpr UINT kMenuCmdTogglePause = 1003;
constexpr UINT kMenuCmdToggleMicMute = 1004;
constexpr UINT kMenuCmdOpenFolder = 1005;
constexpr UINT kMenuCmdExit = 1006;

const wchar_t* TooltipForState(RecordState state) {
    switch (state) {
        case RecordState::Starting:  return L"OBS-Lite - Kayıt Başlatılıyor...";
        case RecordState::Recording: return L"OBS-Lite - Kayıt Yapılıyor";
        case RecordState::Paused:    return L"OBS-Lite - Kayıt Duraklatıldı";
        case RecordState::Stopping:  return L"OBS-Lite - Kayıt Sonlandırılıyor...";
        case RecordState::Idle:
        default:                     return L"OBS-Lite - Hazır";
    }
}

} // namespace

std::string VirtualKeyToName(uint32_t packedHotkey) {
    const uint32_t vk = HotkeyVk(packedHotkey);
    const uint32_t mods = HotkeyMods(packedHotkey);
    if (vk == 0) {
        return "Yok";
    }

    std::string prefix;
    if ((mods & kHotkeyModCtrl) != 0) prefix += "Ctrl + ";
    if ((mods & kHotkeyModAlt) != 0) prefix += "Alt + ";
    if ((mods & kHotkeyModShift) != 0) prefix += "Shift + ";

    auto fmtName = [&](const std::string& base) -> std::string {
        return prefix + base;
    };

    if (vk >= VK_F1 && vk <= VK_F24) {
        return fmtName("F" + std::to_string(vk - VK_F1 + 1));
    }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        return fmtName(std::string(1, static_cast<char>(vk)));
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return fmtName("Num " + std::to_string(vk - VK_NUMPAD0));
    }

    switch (vk) {
        case VK_INSERT:   return fmtName("Insert");
        case VK_DELETE:   return fmtName("Delete");
        case VK_HOME:     return fmtName("Home");
        case VK_END:      return fmtName("End");
        case VK_PRIOR:    return fmtName("Page Up");
        case VK_NEXT:     return fmtName("Page Down");
        case VK_PAUSE:    return fmtName("Pause");
        case VK_SCROLL:   return fmtName("Scroll Lock");
        case VK_SNAPSHOT: return fmtName("Print Screen");
        case VK_SPACE:    return fmtName("Space");
        case VK_RETURN:   return fmtName("Enter");
        case VK_ESCAPE:   return fmtName("Esc");
        case VK_TAB:      return fmtName("Tab");
        case VK_BACK:     return fmtName("Backspace");
        case VK_UP:       return fmtName("Up");
        case VK_DOWN:     return fmtName("Down");
        case VK_LEFT:     return fmtName("Left");
        case VK_RIGHT:    return fmtName("Right");
        case VK_MULTIPLY: return fmtName("Num *");
        case VK_ADD:      return fmtName("Num +");
        case VK_SUBTRACT: return fmtName("Num -");
        case VK_DECIMAL:  return fmtName("Num .");
        case VK_DIVIDE:   return fmtName("Num /");
        case VK_CAPITAL:  return fmtName("Caps Lock");
        default: break;
    }

    const UINT scanCode = ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    if (scanCode != 0) {
        wchar_t keyName[64]{};
        LONG lParam = static_cast<LONG>(scanCode << 16);
        if (::GetKeyNameTextW(lParam, keyName, static_cast<int>(std::size(keyName))) > 0) {
            std::string utf8 = WideToUtf8(keyName);
            if (!utf8.empty()) {
                return fmtName(utf8);
            }
        }
    }

    return fmtName("VK_" + std::to_string(vk));
}

HotkeysAndTray::~HotkeysAndTray() {
    Shutdown();
}

bool HotkeysAndTray::Initialize(HWND hwnd, HICON baseIcon, const AppConfig& cfg, std::function<void(TrayCommand)> onCmd) {
    Shutdown();

    if (!hwnd) {
        return false;
    }

    m_hwnd = hwnd;
    m_baseIcon = baseIcon ? baseIcon : ::LoadIconW(nullptr, IDI_APPLICATION);
    m_onCmd = std::move(onCmd);
    m_state = RecordState::Idle;
    m_taskbarCreatedMsg = ::RegisterWindowMessageW(L"TaskbarCreated");

    m_recordingIcon = CreateBadgeIcon(m_baseIcon, RGB(239, 68, 68));
    m_pausedIcon = CreateBadgeIcon(m_baseIcon, RGB(245, 158, 11));

    std::memset(m_keyDown, 0, sizeof(m_keyDown));
    m_modCtrl = false;
    m_modAlt = false;
    m_modShift = false;
    m_suspended = false;

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
    rid.usUsage     = 0x06; // HID_USAGE_GENERIC_KEYBOARD
    rid.dwFlags     = RIDEV_INPUTSINK;
    rid.hwndTarget  = m_hwnd;
    m_rawInputRegistered = (::RegisterRawInputDevices(&rid, 1, sizeof(rid)) != FALSE);

    m_initialized = true;
    AddTrayIcon();
    UpdateHotkeys(cfg);

    return true;
}

void HotkeysAndTray::Shutdown() {
    UnregisterAllHotkeys();

    if (m_rawInputRegistered) {
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01;
        rid.usUsage     = 0x06;
        rid.dwFlags     = RIDEV_REMOVE;
        rid.hwndTarget  = nullptr;
        ::RegisterRawInputDevices(&rid, 1, sizeof(rid));
        m_rawInputRegistered = false;
    }

    if (m_trayAdded && m_hwnd) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = m_hwnd;
        nid.uID = kTrayIconId;
        ::Shell_NotifyIconW(NIM_DELETE, &nid);
        m_trayAdded = false;
    }

    if (m_recordingIcon) {
        ::DestroyIcon(m_recordingIcon);
        m_recordingIcon = nullptr;
    }
    if (m_pausedIcon) {
        ::DestroyIcon(m_pausedIcon);
        m_pausedIcon = nullptr;
    }

    m_baseIcon = nullptr;
    m_hwnd = nullptr;
    m_onCmd = nullptr;
    m_suspended = false;
    std::memset(m_keyDown, 0, sizeof(m_keyDown));
    m_modCtrl = false;
    m_modAlt = false;
    m_modShift = false;
    m_initialized = false;
}

void HotkeysAndTray::UnregisterAllHotkeys() {
    m_bindings.clear();
}

bool HotkeysAndTray::UpdateHotkeys(const AppConfig& cfg) {
    UnregisterAllHotkeys();

    auto addBinding = [&](uint32_t packedHotkey, TrayCommand cmd) {
        const uint32_t vk = HotkeyVk(packedHotkey);
        if (vk == 0 || vk >= 256) return;
        const uint32_t mods = HotkeyMods(packedHotkey);
        for (const auto& existing : m_bindings) {
            if (existing.vk == vk && existing.mods == mods) {
                return;
            }
        }
        m_bindings.push_back(HotkeyBinding{ vk, mods, cmd });
    };

    addBinding(cfg.hotkeyRecordToggle, TrayCommand::ToggleRecord);
    addBinding(cfg.hotkeyPauseToggle, TrayCommand::TogglePause);
    addBinding(cfg.hotkeyMicMute, TrayCommand::ToggleMicMute);

    if (cfg.liveMacrosEnabled) {
        addBinding(cfg.hotkeySpeed2x, TrayCommand::ToggleSpeed2x);
        addBinding(cfg.hotkeySpeed4x, TrayCommand::ToggleSpeed4x);
        addBinding(cfg.hotkeyTrimLast, TrayCommand::TrimLastSeconds);
        addBinding(cfg.hotkeyTrimLast10, TrayCommand::TrimLast10Seconds);
        addBinding(cfg.hotkeyScreenshot, TrayCommand::TakeScreenshot);
        addBinding(cfg.hotkeyBookmark, TrayCommand::AddBookmark);
        addBinding(cfg.hotkeySplitFile, TrayCommand::SplitRecording);
        addBinding(cfg.hotkeyStudioVoice, TrayCommand::ToggleStudioVoice);
        addBinding(cfg.hotkeyPrivacyBlackout, TrayCommand::TogglePrivacyBlackout);
    }

    return m_rawInputRegistered;
}

void HotkeysAndTray::SetSuspended(bool suspended) {
    if (m_suspended && !suspended) {
        std::memset(m_keyDown, 0, sizeof(m_keyDown));
    }
    m_suspended = suspended;
}

bool HotkeysAndTray::HandleRawKeyboardEvent(uint32_t vk, bool isKeyDown, int explicitModsMask) {
    if (vk == 0 || vk >= 256 || vk == 0xFF) {
        return false;
    }

    if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) {
        m_modCtrl = isKeyDown;
        return false;
    }
    if (vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU) {
        m_modAlt = isKeyDown;
        return false;
    }
    if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) {
        m_modShift = isKeyDown;
        return false;
    }

    const bool wasDown = m_keyDown[vk];
    m_keyDown[vk] = isKeyDown;

    if (!isKeyDown || wasDown || m_suspended || !m_onCmd) {
        return false;
    }

    uint32_t activeMods = 0;
    if (explicitModsMask >= 0) {
        activeMods = static_cast<uint32_t>(explicitModsMask) & 0x7u;
    } else {
        if (m_modCtrl || (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) activeMods |= kHotkeyModCtrl;
        if (m_modAlt  || (::GetAsyncKeyState(VK_MENU)    & 0x8000) != 0) activeMods |= kHotkeyModAlt;
        if (m_modShift|| (::GetAsyncKeyState(VK_SHIFT)   & 0x8000) != 0) activeMods |= kHotkeyModShift;
    }

    for (const auto& b : m_bindings) {
        if (b.vk == vk && b.mods == activeMods) {
            m_onCmd(b.cmd);
            return true;
        }
    }
    return false;
}

bool HotkeysAndTray::AddTrayIcon() {
    if (!m_hwnd) return false;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = m_hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayCallbackMsg;

    HICON activeIcon = m_baseIcon;
    if (m_state == RecordState::Recording && m_recordingIcon) {
        activeIcon = m_recordingIcon;
    } else if (m_state == RecordState::Paused && m_pausedIcon) {
        activeIcon = m_pausedIcon;
    }
    nid.hIcon = activeIcon;
    wcsncpy_s(nid.szTip, TooltipForState(m_state), _TRUNCATE);

    m_trayAdded = (::Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    return m_trayAdded;
}

void HotkeysAndTray::SetRecordingState(RecordState state) {
    m_state = state;
    if (!m_trayAdded || !m_hwnd) return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = m_hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_ICON | NIF_TIP;

    HICON activeIcon = m_baseIcon;
    if (m_state == RecordState::Recording && m_recordingIcon) {
        activeIcon = m_recordingIcon;
    } else if (m_state == RecordState::Paused && m_pausedIcon) {
        activeIcon = m_pausedIcon;
    }
    nid.hIcon = activeIcon;
    wcsncpy_s(nid.szTip, TooltipForState(m_state), _TRUNCATE);

    ::Shell_NotifyIconW(NIM_MODIFY, &nid);
}

bool HotkeysAndTray::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!m_initialized) return false;

    if (msg == WM_INPUT) {
        UINT dataSize = 0;
        if (::GetRawInputData(
                reinterpret_cast<HRAWINPUT>(lParam),
                RID_INPUT,
                nullptr,
                &dataSize,
                sizeof(RAWINPUTHEADER)) == 0 &&
            dataSize > 0 &&
            dataSize <= 128) {
            alignas(8) uint8_t rawBuf[128]{};
            if (::GetRawInputData(
                    reinterpret_cast<HRAWINPUT>(lParam),
                    RID_INPUT,
                    rawBuf,
                    &dataSize,
                    sizeof(RAWINPUTHEADER)) == dataSize) {
                const auto* raw = reinterpret_cast<const RAWINPUT*>(rawBuf);
                if (raw->header.dwType == RIM_TYPEKEYBOARD) {
                    const uint32_t vk = raw->data.keyboard.VKey;
                    const bool isKeyDown = (raw->data.keyboard.Flags & RI_KEY_BREAK) == 0;
                    return HandleRawKeyboardEvent(vk, isKeyDown);
                }
            }
        }
        return false;
    }

    if (msg == WM_HOTKEY) {
        if (!m_onCmd) return true;
        switch (static_cast<int>(wParam)) {
            case kHotkeyIdRecord:      m_onCmd(TrayCommand::ToggleRecord); return true;
            case kHotkeyIdPause:       m_onCmd(TrayCommand::TogglePause); return true;
            case kHotkeyIdMicMute:     m_onCmd(TrayCommand::ToggleMicMute); return true;
            case kHotkeyIdSpeed2x:     m_onCmd(TrayCommand::ToggleSpeed2x); return true;
            case kHotkeyIdSpeed4x:     m_onCmd(TrayCommand::ToggleSpeed4x); return true;
            case kHotkeyIdTrim5:       m_onCmd(TrayCommand::TrimLastSeconds); return true;
            case kHotkeyIdTrim10:      m_onCmd(TrayCommand::TrimLast10Seconds); return true;
            case kHotkeyIdScreenshot:  m_onCmd(TrayCommand::TakeScreenshot); return true;
            case kHotkeyIdBookmark:    m_onCmd(TrayCommand::AddBookmark); return true;
            case kHotkeyIdSplit:       m_onCmd(TrayCommand::SplitRecording); return true;
            case kHotkeyIdStudioVoice: m_onCmd(TrayCommand::ToggleStudioVoice); return true;
            case kHotkeyIdPrivacy:     m_onCmd(TrayCommand::TogglePrivacyBlackout); return true;
            default:
                return false;
        }
    }

    if (msg == kTrayCallbackMsg) {
        const UINT mouseMsg = LOWORD(lParam);
        if (mouseMsg == WM_LBUTTONDBLCLK) {
            if (m_onCmd) {
                m_onCmd(TrayCommand::ToggleShowWindow);
            }
            return true;
        }
        if (mouseMsg == WM_RBUTTONUP || mouseMsg == WM_CONTEXTMENU) {
            ShowContextMenu();
            return true;
        }
        return true;
    }

    if (m_taskbarCreatedMsg != 0 && msg == m_taskbarCreatedMsg) {
        AddTrayIcon();
        return true;
    }

    return false;
}

void HotkeysAndTray::ShowContextMenu() {
    if (!m_hwnd) return;

    HMENU menu = ::CreatePopupMenu();
    if (!menu) return;

    const bool canPause = (m_state == RecordState::Recording || m_state == RecordState::Paused);

    ::AppendMenuW(menu, MF_STRING, kMenuCmdShowHide, L"Göster / Gizle");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, kMenuCmdToggleRecord, L"Kaydı Başlat / Durdur");
    ::AppendMenuW(menu, MF_STRING | (canPause ? MF_ENABLED : MF_GRAYED), kMenuCmdTogglePause, L"Duraklat / Devam Et");
    ::AppendMenuW(menu, MF_STRING, kMenuCmdToggleMicMute, L"Mikrofonu Sustur");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, kMenuCmdOpenFolder, L"Kayıt Klasörünü Aç");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, kMenuCmdExit, L"Çıkış");

    POINT pt{};
    ::GetCursorPos(&pt);

    ::SetForegroundWindow(m_hwnd);
    const UINT chosen = ::TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        pt.x,
        pt.y,
        0,
        m_hwnd,
        nullptr);
    ::PostMessageW(m_hwnd, WM_NULL, 0, 0);
    ::DestroyMenu(menu);

    if (!m_onCmd || chosen == 0) return;

    switch (chosen) {
        case kMenuCmdShowHide:      m_onCmd(TrayCommand::ToggleShowWindow); break;
        case kMenuCmdToggleRecord:  m_onCmd(TrayCommand::ToggleRecord); break;
        case kMenuCmdTogglePause:   m_onCmd(TrayCommand::TogglePause); break;
        case kMenuCmdToggleMicMute: m_onCmd(TrayCommand::ToggleMicMute); break;
        case kMenuCmdOpenFolder:    m_onCmd(TrayCommand::OpenOutputFolder); break;
        case kMenuCmdExit:          m_onCmd(TrayCommand::ExitApp); break;
        default: break;
    }
}

HICON HotkeysAndTray::CreateBadgeIcon(HICON baseIcon, COLORREF dotColor) {
    if (!baseIcon) return nullptr;

    const int size = std::max(16, ::GetSystemMetrics(SM_CXSMICON));

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    uint32_t* pixels = nullptr;
    HDC screenDc = ::GetDC(nullptr);
    HDC colorDc = ::CreateCompatibleDC(screenDc);
    HDC maskDc = ::CreateCompatibleDC(screenDc);
    HBITMAP colorBmp = ::CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
    HBITMAP maskBmp = ::CreateBitmap(size, size, 1, 1, nullptr);
    ::ReleaseDC(nullptr, screenDc);

    if (!colorDc || !maskDc || !colorBmp || !maskBmp || !pixels) {
        if (colorBmp) ::DeleteObject(colorBmp);
        if (maskBmp) ::DeleteObject(maskBmp);
        if (colorDc) ::DeleteDC(colorDc);
        if (maskDc) ::DeleteDC(maskDc);
        return nullptr;
    }

    HGDIOBJ oldColor = ::SelectObject(colorDc, colorBmp);
    HGDIOBJ oldMask = ::SelectObject(maskDc, maskBmp);

    std::fill_n(pixels, static_cast<size_t>(size) * static_cast<size_t>(size), 0u);
    ::PatBlt(maskDc, 0, 0, size, size, WHITENESS);

    ::DrawIconEx(colorDc, 0, 0, baseIcon, size, size, 0, nullptr, DI_NORMAL);
    ::DrawIconEx(maskDc, 0, 0, baseIcon, size, size, 0, nullptr, DI_MASK);

    // Draw crisp bottom-right circular status badge with dark border
    const float cx = static_cast<float>(size) * 0.72f;
    const float cy = static_cast<float>(size) * 0.72f;
    const float outerR = static_cast<float>(size) * 0.26f;
    const float innerR = std::max(1.5f, outerR - 1.3f);

    const uint32_t argbBorder = 0xFF14161Bu;
    const uint32_t argbDot = 0xFF000000u
        | (static_cast<uint32_t>(GetRValue(dotColor)) << 16)
        | (static_cast<uint32_t>(GetGValue(dotColor)) << 8)
        | static_cast<uint32_t>(GetBValue(dotColor));

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f) - cx;
            const float dy = (static_cast<float>(y) + 0.5f) - cy;
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist <= outerR) {
                pixels[static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)] =
                    (dist <= innerR) ? argbDot : argbBorder;
                ::SetPixel(maskDc, x, y, RGB(0, 0, 0));
            }
        }
    }

    ::SelectObject(colorDc, oldColor);
    ::SelectObject(maskDc, oldMask);

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = colorBmp;
    ii.hbmMask = maskBmp;
    HICON result = ::CreateIconIndirect(&ii);

    ::DeleteObject(colorBmp);
    ::DeleteObject(maskBmp);
    ::DeleteDC(colorDc);
    ::DeleteDC(maskDc);

    return result;
}

bool HotkeysAndTray::RunHotkeysSelfTest(std::string& outReport) {
    std::ostringstream oss;
    HINSTANCE hInst = ::GetModuleHandleW(nullptr);
    const wchar_t* clsName = L"OBSLiteHotkeySelfTestWnd";

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ::DefWindowProcW;
    wc.hInstance = hInst;
    wc.lpszClassName = clsName;
    ::RegisterClassExW(&wc);

    HWND tmpHwnd = ::CreateWindowExW(
        0, clsName, L"SelfTest", WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100, nullptr, nullptr, hInst, nullptr);
    if (!tmpHwnd) {
        ::UnregisterClassW(clsName, hInst);
        outReport = "FAIL: CreateWindowExW failed\n";
        return false;
    }

    std::vector<TrayCommand> fired;
    HotkeysAndTray hk;
    AppConfig cfg;
    cfg.liveMacrosEnabled = true;

    const bool initOk = hk.Initialize(tmpHwnd, nullptr, cfg, [&](TrayCommand cmd) {
        fired.push_back(cmd);
    });
    const bool rawReg = hk.m_rawInputRegistered;

    auto expectOne = [&](uint32_t vk, int modsMask, TrayCommand expected) -> bool {
        fired.clear();
        const bool hit = hk.HandleRawKeyboardEvent(vk, true, modsMask);
        const bool rep = hk.HandleRawKeyboardEvent(vk, true, modsMask);
        hk.HandleRawKeyboardEvent(vk, false, modsMask);
        return hit && !rep && fired.size() == 1 && fired[0] == expected;
    };

    const bool f12Ok   = expectOne(VK_F12, 0, TrayCommand::ToggleSpeed2x);
    const bool sf12Ok  = expectOne(VK_F12, kHotkeyModShift, TrayCommand::ToggleSpeed4x);
    const bool f11Ok   = expectOne(VK_F11, 0, TrayCommand::TrimLastSeconds);
    const bool sf11Ok  = expectOne(VK_F11, kHotkeyModShift, TrayCommand::TrimLast10Seconds);
    const bool cf11Ok  = expectOne(VK_F11, kHotkeyModCtrl, TrayCommand::TakeScreenshot);
    const bool f7Ok    = expectOne(VK_F7,  0, TrayCommand::AddBookmark);
    const bool cf9Ok   = expectOne(VK_F9,  kHotkeyModCtrl, TrayCommand::SplitRecording);
    const bool cf8Ok   = expectOne(VK_F8,  kHotkeyModCtrl, TrayCommand::ToggleStudioVoice);
    const bool csbOk   = expectOne('B',    kHotkeyModCtrl | kHotkeyModShift, TrayCommand::TogglePrivacyBlackout);
    const bool f9Ok    = expectOne(VK_F9,  0, TrayCommand::ToggleRecord);

    // Verify custom Ctrl + PrintScreen works (matches user config 131116)
    cfg.hotkeySpeed2x = MakeHotkey(VK_SNAPSHOT, kHotkeyModCtrl);
    hk.UpdateHotkeys(cfg);
    const bool cPrtOk = expectOne(VK_SNAPSHOT, kHotkeyModCtrl, TrayCommand::ToggleSpeed2x);

    // Verify suspend blocks firing
    fired.clear();
    hk.SetSuspended(true);
    const bool suspBlocked = !hk.HandleRawKeyboardEvent(VK_F9, true, 0) && fired.empty();
    hk.HandleRawKeyboardEvent(VK_F9, false, 0);
    hk.SetSuspended(false);

    // Verify liveMacrosEnabled = false keeps F9 active and disables F12/F11
    cfg.liveMacrosEnabled = false;
    cfg.hotkeySpeed2x = MakeHotkey(VK_F12);
    hk.UpdateHotkeys(cfg);
    const bool coreAfterOff = expectOne(VK_F9, 0, TrayCommand::ToggleRecord);
    const bool macroOffBlocked = !hk.HandleRawKeyboardEvent(VK_F12, true, 0) &&
                                 !hk.HandleRawKeyboardEvent(VK_F11, true, 0);

    hk.Shutdown();
    ::DestroyWindow(tmpHwnd);
    ::UnregisterClassW(clsName, hInst);

    const bool passed = initOk && rawReg &&
        f12Ok && sf12Ok && f11Ok && sf11Ok && cf11Ok &&
        f7Ok && cf9Ok && cf8Ok && csbOk && f9Ok &&
        cPrtOk && suspBlocked && coreAfterOff && macroOffBlocked;

    oss << "initOk=" << (initOk ? 1 : 0)
        << " rawInputRegistered=" << (rawReg ? 1 : 0)
        << " f12=" << (f12Ok ? 1 : 0)
        << " shiftF12=" << (sf12Ok ? 1 : 0)
        << " f11=" << (f11Ok ? 1 : 0)
        << " shiftF11=" << (sf11Ok ? 1 : 0)
        << " ctrlF11=" << (cf11Ok ? 1 : 0)
        << " ctrlShiftB=" << (csbOk ? 1 : 0)
        << " ctrlPrintScreen=" << (cPrtOk ? 1 : 0)
        << " suspendBlocked=" << (suspBlocked ? 1 : 0)
        << " macrosDisabledBlocked=" << (macroOffBlocked ? 1 : 0)
        << "\n" << (passed ? "PASS" : "FAIL") << "\n";
    outReport = oss.str();
    return passed;
}

} // namespace obslite
