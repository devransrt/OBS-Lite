#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <filesystem>
#include <string>

namespace obslite::yami {

inline constexpr COLORREF kBgWindow    = RGB(0x1D, 0x1F, 0x26);
inline constexpr COLORREF kBgBase      = RGB(0x27, 0x2A, 0x33);
inline constexpr COLORREF kGrey5       = RGB(0x32, 0x35, 0x40);
inline constexpr COLORREF kBorder      = RGB(0x3C, 0x40, 0x4D);
inline constexpr COLORREF kBtnHover    = RGB(0x46, 0x4B, 0x59);
inline constexpr COLORREF kBtnDown     = RGB(0x1D, 0x1F, 0x26);
inline constexpr COLORREF kPrimary     = RGB(0x28, 0x4C, 0xB8);
inline constexpr COLORREF kPrimaryLit  = RGB(0x47, 0x6B, 0xD7);
inline constexpr COLORREF kPrimaryDark = RGB(0x1D, 0x37, 0x85);
inline constexpr COLORREF kDanger      = RGB(0xA6, 0x24, 0x39);
inline constexpr COLORREF kDangerHover = RGB(0xC7, 0x2E, 0x47);
inline constexpr COLORREF kDangerDown  = RGB(0x7D, 0x12, 0x24);
inline constexpr COLORREF kGreen       = RGB(0x37, 0xD2, 0x47);
inline constexpr COLORREF kText        = RGB(0xFF, 0xFF, 0xFF);
inline constexpr COLORREF kTextLight   = RGB(0xE1, 0xE1, 0xE1);
inline constexpr COLORREF kTextMuted   = RGB(0x96, 0x96, 0x96);

enum class BtnStyle : int {
    Secondary = 0,
    Primary = 1,
    Danger = 2
};

inline int Spx(int px96, UINT dpi) {
    return ::MulDiv(px96, static_cast<int>(dpi), 96);
}

inline UINT GetSafeDpi(HWND hwnd) {
    using GetDpiForWinFn = UINT(WINAPI*)(HWND);
    using GetDpiForSysFn = UINT(WINAPI*)();
    if (HMODULE u32 = ::GetModuleHandleW(L"user32.dll")) {
        if (hwnd) {
            auto fn = reinterpret_cast<GetDpiForWinFn>(::GetProcAddress(u32, "GetDpiForWindow"));
            if (fn) {
                const UINT d = fn(hwnd);
                if (d >= 72 && d <= 384) return d;
            }
        }
        auto fnSys = reinterpret_cast<GetDpiForSysFn>(::GetProcAddress(u32, "GetDpiForSystem"));
        if (fnSys) {
            const UINT d = fnSys();
            if (d >= 72 && d <= 384) return d;
        }
    }
    HDC hdc = ::GetDC(nullptr);
    const int logPx = hdc ? ::GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ::ReleaseDC(nullptr, hdc);
    return (logPx >= 72 && logPx <= 384) ? static_cast<UINT>(logPx) : 96u;
}

inline void ResizeAndCenterForClientDpi(HWND hwnd, int baseClientW, int baseClientH, UINT dpi) {
    if (!hwnd) return;
    const int clientW = Spx(baseClientW, dpi);
    const int clientH = Spx(baseClientH, dpi);
    RECT rc{ 0, 0, clientW, clientH };
    const DWORD style = static_cast<DWORD>(::GetWindowLongPtrW(hwnd, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(::GetWindowLongPtrW(hwnd, GWL_EXSTYLE));

    using AdjFn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    bool adjusted = false;
    if (HMODULE u32 = ::GetModuleHandleW(L"user32.dll")) {
        auto fn = reinterpret_cast<AdjFn>(::GetProcAddress(u32, "AdjustWindowRectExForDpi"));
        if (fn && fn(&rc, style, FALSE, exStyle, dpi)) {
            adjusted = true;
        }
    }
    if (!adjusted) {
        ::AdjustWindowRectEx(&rc, style, FALSE, exStyle);
    }

    const int outerW = rc.right - rc.left;
    const int outerH = rc.bottom - rc.top;
    const int scrW = ::GetSystemMetrics(SM_CXSCREEN);
    const int scrH = ::GetSystemMetrics(SM_CYSCREEN);
    ::SetWindowPos(
        hwnd,
        nullptr,
        (scrW - outerW) / 2,
        (scrH - outerH) / 2,
        outerW,
        outerH,
        SWP_NOZORDER | SWP_NOACTIVATE);
}

inline void EnableDarkTitleBar(HWND hwnd) {
    if (!hwnd) return;
    BOOL dark = TRUE;
    constexpr DWORD kAttrNew = 20; // DWMWA_USE_IMMERSIVE_DARK_MODE (Win10 2004+/Win11)
    constexpr DWORD kAttrOld = 19; // Pre-2004 Win10
    if (FAILED(::DwmSetWindowAttribute(hwnd, kAttrNew, &dark, sizeof(dark)))) {
        (void)::DwmSetWindowAttribute(hwnd, kAttrOld, &dark, sizeof(dark));
    }
}

inline HFONT CreateSegoeFont(int heightPx96, bool bold, UINT dpi) {
    return ::CreateFontW(
        -Spx(heightPx96, dpi),
        0, 0, 0,
        bold ? FW_SEMIBOLD : FW_NORMAL,
        FALSE, FALSE, FALSE,
        DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        L"Segoe UI");
}

inline LRESULT CALLBACK HoverButtonSubclassProc(
    HWND hwnd,
    UINT msg,
    WPARAM wParam,
    LPARAM lParam,
    UINT_PTR,
    DWORD_PTR) {
    if (msg == WM_MOUSEMOVE) {
        const bool wasHot = (::GetPropW(hwnd, L"YamiHot") != nullptr);
        if (!wasHot) {
            ::SetPropW(hwnd, L"YamiHot", reinterpret_cast<HANDLE>(1));
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            ::TrackMouseEvent(&tme);
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
    } else if (msg == WM_MOUSELEAVE) {
        ::RemovePropW(hwnd, L"YamiHot");
        ::InvalidateRect(hwnd, nullptr, FALSE);
    } else if (msg == WM_NCDESTROY) {
        ::RemovePropW(hwnd, L"YamiHot");
    }
    return ::DefSubclassProc(hwnd, msg, wParam, lParam);
}

inline void InstallHoverTracking(HWND btn) {
    if (btn) {
        ::SetWindowSubclass(btn, HoverButtonSubclassProc, 1, 0);
    }
}

inline void DrawFlatButton(const DRAWITEMSTRUCT* dis, BtnStyle style, HFONT font, UINT dpi) {
    if (!dis) return;
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;

    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed  = (dis->itemState & ODS_SELECTED) != 0;
    const bool hot      = !disabled && (::GetPropW(dis->hwndItem, L"YamiHot") != nullptr);

    COLORREF bg = kBorder;
    COLORREF bd = RGB(0x4E, 0x53, 0x64);
    COLORREF fg = kText;

    if (style == BtnStyle::Primary) {
        bg = disabled ? RGB(0x23, 0x35, 0x6A) : (pressed ? kPrimaryDark : (hot ? kPrimaryLit : kPrimary));
        bd = disabled ? RGB(0x30, 0x42, 0x7A) : kPrimaryLit;
        fg = disabled ? kTextMuted : kText;
    } else if (style == BtnStyle::Danger) {
        bg = disabled ? RGB(0x4D, 0x1C, 0x26) : (pressed ? kDangerDown : (hot ? kDangerHover : kDanger));
        bd = disabled ? RGB(0x5A, 0x28, 0x32) : RGB(0xE3, 0x3B, 0x57);
        fg = disabled ? kTextMuted : kText;
    } else {
        bg = disabled ? kGrey5 : (pressed ? kBtnDown : (hot ? kBtnHover : kBorder));
        bd = disabled ? kBorder : RGB(0x52, 0x57, 0x68);
        fg = disabled ? kTextMuted : kTextLight;
    }

    HBRUSH outerClear = ::CreateSolidBrush(kBgWindow);
    ::FillRect(hdc, &rc, outerClear);
    ::DeleteObject(outerClear);

    const int rad = Spx(6, dpi);
    HBRUSH fillBr = ::CreateSolidBrush(bg);
    HPEN borderPen = ::CreatePen(PS_SOLID, 1, bd);
    HGDIOBJ oldBr = ::SelectObject(hdc, fillBr);
    HGDIOBJ oldPen = ::SelectObject(hdc, borderPen);
    ::RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, rad, rad);
    ::SelectObject(hdc, oldBr);
    ::SelectObject(hdc, oldPen);
    ::DeleteObject(fillBr);
    ::DeleteObject(borderPen);

    wchar_t text[128]{};
    ::GetWindowTextW(dis->hwndItem, text, 128);

    ::SetBkMode(hdc, TRANSPARENT);
    ::SetTextColor(hdc, fg);
    HGDIOBJ oldFont = font ? ::SelectObject(hdc, font) : nullptr;
    ::DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (oldFont) ::SelectObject(hdc, oldFont);
}

inline void DrawOwnerCheckbox(
    const DRAWITEMSTRUCT* dis,
    bool checked,
    COLORREF panelBg,
    HFONT font,
    UINT dpi) {
    if (!dis) return;
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;

    HBRUSH bgBr = ::CreateSolidBrush(panelBg);
    ::FillRect(hdc, &rc, bgBr);
    ::DeleteObject(bgBr);

    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool hot = !disabled && (::GetPropW(dis->hwndItem, L"YamiHot") != nullptr);

    const int boxSz = Spx(16, dpi);
    const int boxTop = rc.top + ((rc.bottom - rc.top) - boxSz) / 2;
    RECT boxRc{ rc.left + 1, boxTop, rc.left + 1 + boxSz, boxTop + boxSz };

    const COLORREF boxFill = checked ? kPrimary : (hot ? kGrey5 : kBgWindow);
    const COLORREF boxBd   = checked ? kPrimaryLit : (hot ? RGB(0x5E, 0x64, 0x76) : kBorder);

    HBRUSH boxBr = ::CreateSolidBrush(boxFill);
    HPEN boxPen = ::CreatePen(PS_SOLID, 1, boxBd);
    HGDIOBJ oldBr = ::SelectObject(hdc, boxBr);
    HGDIOBJ oldPen = ::SelectObject(hdc, boxPen);
    const int rad = Spx(4, dpi);
    ::RoundRect(hdc, boxRc.left, boxRc.top, boxRc.right, boxRc.bottom, rad, rad);
    ::SelectObject(hdc, oldBr);
    ::SelectObject(hdc, oldPen);
    ::DeleteObject(boxBr);
    ::DeleteObject(boxPen);

    if (checked) {
        HPEN chkPen = ::CreatePen(PS_SOLID, (std::max)(2, Spx(2, dpi)), kText);
        HGDIOBJ oldChk = ::SelectObject(hdc, chkPen);
        POINT pts[3]{
            { boxRc.left + boxSz * 24 / 100, boxRc.top + boxSz * 52 / 100 },
            { boxRc.left + boxSz * 44 / 100, boxRc.top + boxSz * 72 / 100 },
            { boxRc.left + boxSz * 78 / 100, boxRc.top + boxSz * 30 / 100 }
        };
        ::Polyline(hdc, pts, 3);
        ::SelectObject(hdc, oldChk);
        ::DeleteObject(chkPen);
    }

    wchar_t label[256]{};
    ::GetWindowTextW(dis->hwndItem, label, 256);

    RECT txtRc = rc;
    txtRc.left = boxRc.right + Spx(8, dpi);
    ::SetBkMode(hdc, TRANSPARENT);
    ::SetTextColor(hdc, disabled ? kTextMuted : kTextLight);
    HGDIOBJ oldFont = font ? ::SelectObject(hdc, font) : nullptr;
    ::DrawTextW(hdc, label, -1, &txtRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (oldFont) ::SelectObject(hdc, oldFont);
}

inline std::wstring GetKnownFolderW(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)) && p) {
        std::wstring res(p);
        ::CoTaskMemFree(p);
        return res;
    }
    return {};
}

inline bool CreateShellShortcutW(
    const std::wstring& lnkPath,
    const std::wstring& targetExe,
    const std::wstring& args,
    const std::wstring& workDir,
    const std::wstring& description) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(lnkPath).parent_path(), ec);

    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link) {
        return false;
    }
    link->SetPath(targetExe.c_str());
    if (!args.empty()) link->SetArguments(args.c_str());
    if (!workDir.empty()) link->SetWorkingDirectory(workDir.c_str());
    if (!description.empty()) link->SetDescription(description.c_str());
    link->SetIconLocation(targetExe.c_str(), 0);

    Microsoft::WRL::ComPtr<IPersistFile> pf;
    if (FAILED(link.As(&pf)) || !pf) {
        return false;
    }
    return SUCCEEDED(pf->Save(lnkPath.c_str(), TRUE));
}

inline std::wstring ResolveShellShortcutTargetW(const std::wstring& lnkPath) {
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link) {
        return {};
    }
    Microsoft::WRL::ComPtr<IPersistFile> pf;
    if (FAILED(link.As(&pf)) || !pf) {
        return {};
    }
    if (FAILED(pf->Load(lnkPath.c_str(), STGM_READ))) {
        return {};
    }
    wchar_t target[MAX_PATH]{};
    WIN32_FIND_DATAW fd{};
    if (SUCCEEDED(link->GetPath(target, MAX_PATH, &fd, SLGP_RAWPATH))) {
        return std::wstring(target);
    }
    return {};
}

} // namespace obslite::yami
