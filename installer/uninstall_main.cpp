#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include "yami_win32_ui.h"

#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

namespace {

constexpr int ID_CHK_PURGE = 1001;
constexpr int ID_BTN_UNINSTALL = 1002;
constexpr int ID_BTN_CANCEL = 1003;
constexpr int IDI_APPICON = 101;

struct UninstallState {
    HWND hwnd = nullptr;
    HWND chkPurge = nullptr;
    HWND btnUninstall = nullptr;
    HWND btnCancel = nullptr;

    UINT dpi = 96;
    HFONT fontRegular = nullptr;
    HFONT fontBold = nullptr;
    HFONT fontSmall = nullptr;
    HICON appIcon = nullptr;

    std::wstring selfExePath;
    std::wstring installDir;
    bool purgeConfig = false;
    bool completed = false;
    bool busy = false;
    std::wstring statusMsg = L"OBS-Lite sisteminizden kaldırılmaya hazır.";
};

bool PathStartsWithNoCase(const std::wstring& path, const std::wstring& prefix) {
    if (path.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::towlower(path[i]) != std::towlower(prefix[i])) return false;
    }
    return true;
}

void CloseRunningObsLiteInDir(const std::wstring& installDir) {
    const std::wstring targetExe = (std::filesystem::path(installDir) / L"OBS-Lite.exe").wstring();

    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return;
    }

    std::vector<DWORD> pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (::Process32FirstW(snap, &pe)) {
        do {
            HANDLE proc = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
            if (proc) {
                wchar_t exePath[MAX_PATH * 2]{};
                DWORD len = static_cast<DWORD>(sizeof(exePath) / sizeof(exePath[0]));
                if (::QueryFullProcessImageNameW(proc, 0, exePath, &len)) {
                    if (PathStartsWithNoCase(exePath, targetExe)) {
                        pids.push_back(pe.th32ProcessID);
                    }
                }
                ::CloseHandle(proc);
            }
        } while (::Process32NextW(snap, &pe));
    }
    ::CloseHandle(snap);

    for (DWORD pid : pids) {
        struct EnumCtx { DWORD targetPid; };
        EnumCtx ctx{ pid };
        ::EnumWindows([](HWND hw, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lp);
            DWORD winPid = 0;
            ::GetWindowThreadProcessId(hw, &winPid);
            if (winPid == c->targetPid) {
                ::PostMessageW(hw, WM_CLOSE, 0, 0);
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));

        HANDLE proc = ::OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        if (proc) {
            if (::WaitForSingleObject(proc, 1500) != WAIT_OBJECT_0) {
                ::TerminateProcess(proc, 0);
                ::WaitForSingleObject(proc, 1000);
            }
            ::CloseHandle(proc);
        }
    }
}

void RemoveShortcutsForInstallDir(const std::wstring& installDir) {
    const std::wstring targetExe = (std::filesystem::path(installDir) / L"OBS-Lite.exe").wstring();

    const std::wstring desktopDir = obslite::yami::GetKnownFolderW(FOLDERID_Desktop);
    if (!desktopDir.empty()) {
        const std::filesystem::path desktopLnk = std::filesystem::path(desktopDir) / L"OBS-Lite.lnk";
        std::error_code ec;
        if (std::filesystem::exists(desktopLnk, ec)) {
            const std::wstring resolved = obslite::yami::ResolveShellShortcutTargetW(desktopLnk.wstring());
            if (resolved.empty() || PathStartsWithNoCase(resolved, targetExe) || PathStartsWithNoCase(resolved, installDir)) {
                std::filesystem::remove(desktopLnk, ec);
            }
        }
    }

    const std::wstring programsDir = obslite::yami::GetKnownFolderW(FOLDERID_Programs);
    if (!programsDir.empty()) {
        const std::filesystem::path smFolder = std::filesystem::path(programsDir) / L"OBS-Lite";
        std::error_code ec;
        if (std::filesystem::exists(smFolder, ec)) {
            const std::filesystem::path appLnk = smFolder / L"OBS-Lite.lnk";
            const std::filesystem::path uninstLnk = smFolder / L"Kaldır.lnk";
            if (std::filesystem::exists(appLnk, ec)) {
                const std::wstring resolved = obslite::yami::ResolveShellShortcutTargetW(appLnk.wstring());
                if (resolved.empty() || PathStartsWithNoCase(resolved, targetExe) || PathStartsWithNoCase(resolved, installDir)) {
                    std::filesystem::remove(appLnk, ec);
                    std::filesystem::remove(uninstLnk, ec);
                    std::filesystem::remove(smFolder, ec);
                }
            } else {
                std::filesystem::remove_all(smFolder, ec);
            }
        }
    }
}

bool PerformUninstallCore(const std::wstring& installDir, bool purgeConfig) {
    CloseRunningObsLiteInDir(installDir);
    RemoveShortcutsForInstallDir(installDir);

    ::RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\OBS-Lite");
    ::RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\CLSID\\{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\{E5A4C912-7B38-4D62-9F0E-6A4B8C2D1E55}");
    ::RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\CLSID\\{E5A4C912-7B38-4D62-9F0E-6A4B8C2D1E55}");

    std::error_code ec;
    const std::wstring localApp = obslite::yami::GetKnownFolderW(FOLDERID_LocalAppData);
    if (!localApp.empty()) {
        const std::filesystem::path vcamDir = std::filesystem::path(localApp) / L"OBS-Lite" / L"vcam";
        const std::filesystem::path vcamDll = vcamDir / L"OBS-Lite-VCam.dll";
        if (std::filesystem::exists(vcamDll, ec)) {
            std::wstring cmd = L"regsvr32.exe /s /u \"" + vcamDll.wstring() + L"\"";
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                ::WaitForSingleObject(pi.hProcess, 2500);
                ::CloseHandle(pi.hThread);
                ::CloseHandle(pi.hProcess);
            }
        }
        std::filesystem::remove_all(vcamDir, ec);
    }

    const std::filesystem::path mainExe = std::filesystem::path(installDir) / L"OBS-Lite.exe";
    for (int retry = 0; retry < 5; ++retry) {
        if (!std::filesystem::exists(mainExe, ec) || std::filesystem::remove(mainExe, ec)) {
            break;
        }
        ::Sleep(250);
    }

    if (purgeConfig) {
        const std::wstring appData = obslite::yami::GetKnownFolderW(FOLDERID_RoamingAppData);
        if (!appData.empty()) {
            const std::filesystem::path cfgDir = std::filesystem::path(appData) / L"OBS-Lite";
            std::filesystem::remove_all(cfgDir, ec);
        }
    }

    return !std::filesystem::exists(mainExe, ec);
}

void ScheduleSelfDelete(const std::wstring& selfExePath, const std::wstring& installDir) {
    wchar_t tempDir[MAX_PATH]{};
    if (::GetTempPathW(MAX_PATH, tempDir) == 0) {
        tempDir[0] = L'C'; tempDir[1] = L':'; tempDir[2] = L'\\'; tempDir[3] = L'\0';
    }

    std::wstring cmdLine =
        L"cmd.exe /C ping 127.0.0.1 -n 2 >nul & del /F /Q \"" +
        selfExePath + L"\" & rmdir \"" + installDir + L"\"";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    if (::CreateProcessW(
            nullptr,
            cmdLine.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            tempDir,
            &si,
            &pi)) {
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
    }
}

void LayoutControls(UninstallState* st) {
    if (!st || !st->hwnd) return;
    RECT cr{};
    ::GetClientRect(st->hwnd, &cr);
    const int w = cr.right - cr.left;
    const int h = cr.bottom - cr.top;
    const UINT d = st->dpi;

    const int padX = obslite::yami::Spx(18, d);
    const int cardTop = obslite::yami::Spx(68, d);
    const int footerH = obslite::yami::Spx(58, d);
    const int cardBot = h - footerH;

    if (st->chkPurge) {
        ::SetWindowPos(
            st->chkPurge,
            nullptr,
            padX + obslite::yami::Spx(16, d),
            cardTop + obslite::yami::Spx(88, d),
            w - (padX + obslite::yami::Spx(16, d)) * 2,
            obslite::yami::Spx(24, d),
            SWP_NOZORDER);
    }

    const int btnH = obslite::yami::Spx(32, d);
    const int btnY = cardBot + (footerH - btnH) / 2;
    const int gap = obslite::yami::Spx(10, d);
    const int wCancel = obslite::yami::Spx(96, d);
    const int wUninst = obslite::yami::Spx(110, d);

    if (st->btnCancel) {
        ::SetWindowPos(st->btnCancel, nullptr, w - padX - wCancel, btnY, wCancel, btnH, SWP_NOZORDER);
    }
    if (st->btnUninstall) {
        ::SetWindowPos(st->btnUninstall, nullptr, w - padX - wCancel - gap - wUninst, btnY, wUninst, btnH, SWP_NOZORDER);
    }
}

void PaintWindow(HWND hwnd, UninstallState* st) {
    PAINTSTRUCT ps{};
    HDC hdc = ::BeginPaint(hwnd, &ps);

    RECT cr{};
    ::GetClientRect(hwnd, &cr);
    const int w = cr.right - cr.left;
    const int h = cr.bottom - cr.top;
    const UINT d = st->dpi;

    HDC memDc = ::CreateCompatibleDC(hdc);
    HBITMAP bmp = ::CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ oldBmp = ::SelectObject(memDc, bmp);

    // Window background (#1D1F26)
    HBRUSH winBg = ::CreateSolidBrush(obslite::yami::kBgWindow);
    ::FillRect(memDc, &cr, winBg);
    ::DeleteObject(winBg);

    const int padX = obslite::yami::Spx(18, d);
    const int headerH = obslite::yami::Spx(68, d);
    const int footerH = obslite::yami::Spx(58, d);
    const int cardTop = headerH;
    const int cardBot = h - footerH;

    // App Icon in top-left header
    if (st->appIcon) {
        const int icoSz = obslite::yami::Spx(34, d);
        ::DrawIconEx(
            memDc,
            padX,
            (headerH - icoSz) / 2,
            st->appIcon,
            icoSz,
            icoSz,
            0,
            nullptr,
            DI_NORMAL);
    }

    const int textLeft = padX + obslite::yami::Spx(44, d);
    ::SetBkMode(memDc, TRANSPARENT);
    ::SetTextColor(memDc, obslite::yami::kText);
    HGDIOBJ oldFont = ::SelectObject(memDc, st->fontBold);
    RECT titleRc{ textLeft, obslite::yami::Spx(14, d), w - padX, obslite::yami::Spx(38, d) };
    ::DrawTextW(memDc, L"OBS-Lite Kaldırıcı", -1, &titleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    ::SelectObject(memDc, st->fontSmall);
    ::SetTextColor(memDc, obslite::yami::kTextMuted);
    RECT subRc{ textLeft, obslite::yami::Spx(38, d), w - padX, obslite::yami::Spx(58, d) };
    ::DrawTextW(memDc, L"OBS-Lite uygulama dosyalarını ve kısayolları kaldırır", -1, &subRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Main Card (#272A33 with 1px #3C404D border)
    RECT cardRc{ padX, cardTop, w - padX, cardBot };
    HBRUSH cardBr = ::CreateSolidBrush(obslite::yami::kBgBase);
    HPEN bdPen = ::CreatePen(PS_SOLID, 1, obslite::yami::kBorder);
    HGDIOBJ oldBr = ::SelectObject(memDc, cardBr);
    HGDIOBJ oldPen = ::SelectObject(memDc, bdPen);
    const int rad = obslite::yami::Spx(6, d);
    ::RoundRect(memDc, cardRc.left, cardRc.top, cardRc.right, cardRc.bottom, rad, rad);
    ::SelectObject(memDc, oldBr);
    ::SelectObject(memDc, oldPen);
    ::DeleteObject(cardBr);

    // Top divider above footer
    HPEN footPen = ::CreatePen(PS_SOLID, 1, obslite::yami::kBorder);
    oldPen = ::SelectObject(memDc, footPen);
    ::MoveToEx(memDc, 0, cardBot, nullptr);
    ::LineTo(memDc, w, cardBot);
    ::SelectObject(memDc, oldPen);
    ::DeleteObject(footPen);
    ::DeleteObject(bdPen);

    const int inX = cardRc.left + obslite::yami::Spx(16, d);
    const int inR = cardRc.right - obslite::yami::Spx(16, d);

    ::SelectObject(memDc, st->fontRegular);
    ::SetTextColor(memDc, st->completed ? obslite::yami::kGreen : obslite::yami::kText);
    RECT stRc{ inX, cardTop + obslite::yami::Spx(16, d), inR, cardTop + obslite::yami::Spx(40, d) };
    ::DrawTextW(memDc, st->statusMsg.c_str(), -1, &stRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    ::SelectObject(memDc, st->fontSmall);
    ::SetTextColor(memDc, obslite::yami::kTextMuted);
    std::wstring locText = L"Kaldırılacak Konum: " + st->installDir;
    RECT locRc{ inX, cardTop + obslite::yami::Spx(44, d), inR, cardTop + obslite::yami::Spx(80, d) };
    ::DrawTextW(memDc, locText.c_str(), -1, &locRc, DT_LEFT | DT_WORDBREAK | DT_PATH_ELLIPSIS);

    RECT noteRc{ inX, cardBot - obslite::yami::Spx(34, d), inR, cardBot - obslite::yami::Spx(10, d) };
    ::DrawTextW(memDc, L"Not: Kaydettiğiniz MP4 video dosyalarına dokunulmaz.", -1, &noteRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    ::SelectObject(memDc, oldFont);

    ::BitBlt(hdc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
    ::SelectObject(memDc, oldBmp);
    ::DeleteObject(bmp);
    ::DeleteDC(memDc);
    ::EndPaint(hwnd, &ps);
}

LRESULT CALLBACK UninstallWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    UninstallState* st = reinterpret_cast<UninstallState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        st = static_cast<UninstallState*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        if (st) st->hwnd = hwnd;
    }

    switch (msg) {
        case WM_CREATE:
            if (st) {
                st->dpi = obslite::yami::GetSafeDpi(hwnd);
                st->fontRegular = obslite::yami::CreateSegoeFont(15, false, st->dpi);
                st->fontBold    = obslite::yami::CreateSegoeFont(17, true, st->dpi);
                st->fontSmall   = obslite::yami::CreateSegoeFont(13, false, st->dpi);
                st->appIcon     = ::LoadIconW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APPICON));
            }
            return 0;

        case WM_DRAWITEM: {
            if (!st) break;
            const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (!dis) break;
            if (dis->CtlID == ID_CHK_PURGE) {
                obslite::yami::DrawOwnerCheckbox(dis, st->purgeConfig, obslite::yami::kBgBase, st->fontRegular, st->dpi);
                return TRUE;
            }
            if (dis->CtlID == ID_BTN_UNINSTALL) {
                obslite::yami::DrawFlatButton(
                    dis,
                    st->completed ? obslite::yami::BtnStyle::Primary : obslite::yami::BtnStyle::Danger,
                    st->fontBold,
                    st->dpi);
                return TRUE;
            }
            if (dis->CtlID == ID_BTN_CANCEL) {
                obslite::yami::DrawFlatButton(dis, obslite::yami::BtnStyle::Secondary, st->fontRegular, st->dpi);
                return TRUE;
            }
            break;
        }

        case WM_COMMAND:
            if (!st) break;
            switch (LOWORD(wParam)) {
                case ID_CHK_PURGE:
                    if (!st->busy && !st->completed) {
                        st->purgeConfig = !st->purgeConfig;
                        ::InvalidateRect(st->chkPurge, nullptr, FALSE);
                    }
                    return 0;

                case ID_BTN_UNINSTALL:
                    if (st->completed) {
                        ::DestroyWindow(hwnd);
                        return 0;
                    }
                    if (!st->busy) {
                        st->busy = true;
                        ::EnableWindow(st->btnUninstall, FALSE);
                        ::EnableWindow(st->btnCancel, FALSE);
                        ::EnableWindow(st->chkPurge, FALSE);
                        st->statusMsg = L"Dosyalar kaldırılıyor...";
                        ::InvalidateRect(hwnd, nullptr, FALSE);
                        ::UpdateWindow(hwnd);

                        const bool ok = PerformUninstallCore(st->installDir, st->purgeConfig);
                        st->busy = false;
                        st->completed = true;
                        st->statusMsg = ok
                            ? L"OBS-Lite bilgisayarınızdan başarıyla kaldırıldı."
                            : L"Kısayollar ve kayıtlar kaldırıldı (bazı dosyalar çıkışta silinecek).";

                        ::SetWindowTextW(st->btnUninstall, L"Kapat");
                        ::EnableWindow(st->btnUninstall, TRUE);
                        ::ShowWindow(st->btnCancel, SW_HIDE);
                        ::ShowWindow(st->chkPurge, SW_HIDE);
                        ::InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;

                case ID_BTN_CANCEL:
                    ::DestroyWindow(hwnd);
                    return 0;
            }
            break;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            if (st) {
                PaintWindow(hwnd, st);
                return 0;
            }
            break;

        case WM_DESTROY:
            if (st) {
                if (st->completed) {
                    ScheduleSelfDelete(st->selfExePath, st->installDir);
                }
                if (st->fontRegular) ::DeleteObject(st->fontRegular);
                if (st->fontBold) ::DeleteObject(st->fontBold);
                if (st->fontSmall) ::DeleteObject(st->fontSmall);
            }
            ::PostQuitMessage(0);
            return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES };
    ::InitCommonControlsEx(&icc);

    UninstallState st;
    wchar_t modulePath[MAX_PATH * 2]{};
    ::GetModuleFileNameW(nullptr, modulePath, static_cast<DWORD>(sizeof(modulePath) / sizeof(modulePath[0])));
    st.selfExePath = modulePath;
    st.installDir = std::filesystem::path(st.selfExePath).parent_path().wstring();

    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    bool silent = false;
    bool purgeFlag = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--silent") silent = true;
            else if (a == L"--purge-config") purgeFlag = true;
            else if (a == L"--dir" && i + 1 < argc) st.installDir = argv[++i];
        }
        ::LocalFree(argv);
    }

    if (silent) {
        const bool ok = PerformUninstallCore(st.installDir, purgeFlag);
        ScheduleSelfDelete(st.selfExePath, st.installDir);
        ::CoUninitialize();
        return ok ? 0 : 1;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = [](HWND hw, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        // Intercept WM_CREATE locally? Handled cleanly after RegisterClass
        return UninstallWndProc(hw, msg, wp, lp);
    };
    wc.hInstance = hInstance;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = ::LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APPICON));
    wc.lpszClassName = L"OBSLiteUninstallClass";
    ::RegisterClassExW(&wc);

    const UINT dpi = obslite::yami::GetSafeDpi(nullptr);
    const int winW = obslite::yami::Spx(510, dpi);
    const int winH = obslite::yami::Spx(320, dpi);
    RECT adj{ 0, 0, winW, winH };
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    ::AdjustWindowRectEx(&adj, style, FALSE, 0);
    const int outerW = adj.right - adj.left;
    const int outerH = adj.bottom - adj.top;
    const int scrW = ::GetSystemMetrics(SM_CXSCREEN);
    const int scrH = ::GetSystemMetrics(SM_CYSCREEN);

    HWND hwnd = ::CreateWindowExW(
        0,
        wc.lpszClassName,
        L"OBS-Lite Kaldır",
        style,
        (scrW - outerW) / 2,
        (scrH - outerH) / 2,
        outerW,
        outerH,
        nullptr,
        nullptr,
        hInstance,
        &st);
    if (!hwnd) {
        ::CoUninitialize();
        return 1;
    }

    st.dpi = obslite::yami::GetSafeDpi(hwnd);
    obslite::yami::ResizeAndCenterForClientDpi(hwnd, 510, 320, st.dpi);
    obslite::yami::EnableDarkTitleBar(hwnd);
    st.appIcon = wc.hIcon;

    st.chkPurge = ::CreateWindowExW(
        0, L"BUTTON", L"Kullanıcı ayarlarını da sil (%APPDATA%\\OBS-Lite)",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_CHK_PURGE)), hInstance, nullptr);
    st.btnUninstall = ::CreateWindowExW(
        0, L"BUTTON", L"Kaldır",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_UNINSTALL)), hInstance, nullptr);
    st.btnCancel = ::CreateWindowExW(
        0, L"BUTTON", L"İptal",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_CANCEL)), hInstance, nullptr);

    obslite::yami::InstallHoverTracking(st.chkPurge);
    obslite::yami::InstallHoverTracking(st.btnUninstall);
    obslite::yami::InstallHoverTracking(st.btnCancel);
    LayoutControls(&st);

    ::ShowWindow(hwnd, SW_SHOW);
    ::UpdateWindow(hwnd);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!::IsDialogMessageW(hwnd, &msg)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
    }

    ::CoUninitialize();
    return 0;
}
