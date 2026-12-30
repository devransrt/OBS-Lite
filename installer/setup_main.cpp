#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <compressapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "payload_format.h"
#include "yami_win32_ui.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int IDI_APPICON = 101;
constexpr int IDR_PAYLOAD = 201;

constexpr int ID_EDIT_PATH      = 2001;
constexpr int ID_BTN_BROWSE     = 2002;
constexpr int ID_CHK_DESKTOP    = 2003;
constexpr int ID_CHK_STARTMENU  = 2004;
constexpr int ID_CHK_LAUNCH     = 2005;
constexpr int ID_BTN_PRIMARY    = 2006;
constexpr int ID_BTN_CANCEL     = 2007;

constexpr UINT WM_APP_PROGRESS  = WM_APP + 10;
constexpr UINT WM_APP_DONE      = WM_APP + 11;

enum class SetupPage {
    Options = 0,
    Progress = 1,
    Done = 2
};

struct ExtractedFile {
    std::string name;
    std::vector<uint8_t> data;
};

bool LoadAndDecompressPayload(std::vector<ExtractedFile>& outFiles, std::wstring& outErr) {
    outFiles.clear();
    HRSRC res = ::FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PAYLOAD), RT_RCDATA);
    if (!res) {
        outErr = L"Kurulum paketi kaynağı bulunamadı.";
        return false;
    }
    const DWORD resSize = ::SizeofResource(nullptr, res);
    HGLOBAL resMem = ::LoadResource(nullptr, res);
    const uint8_t* ptr = resMem ? static_cast<const uint8_t*>(::LockResource(resMem)) : nullptr;
    if (!ptr || resSize <= sizeof(uint64_t)) {
        outErr = L"Kurulum paketi geçersiz.";
        return false;
    }

    uint64_t rawSize = 0;
    std::memcpy(&rawSize, ptr, sizeof(rawSize));
    if (rawSize < sizeof(obslite::pack::ArchiveHeader) || rawSize > 128ULL * 1024ULL * 1024ULL) {
        outErr = L"Sıkıştırılmış veri boyutu geçersiz.";
        return false;
    }

    DECOMPRESSOR_HANDLE hDecomp = nullptr;
    if (!::CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &hDecomp)) {
        outErr = L"LZMS açıcı başlatılamadı (Cabinet.dll).";
        return false;
    }

    std::vector<uint8_t> archive(static_cast<size_t>(rawSize));
    SIZE_T actualOut = 0;
    const BOOL decOk = ::Decompress(
        hDecomp,
        ptr + sizeof(uint64_t),
        resSize - sizeof(uint64_t),
        archive.data(),
        archive.size(),
        &actualOut);
    ::CloseDecompressor(hDecomp);

    if (!decOk || actualOut != archive.size()) {
        outErr = L"LZMS arşiv açma işlemi başarısız oldu.";
        return false;
    }

    size_t cursor = 0;
    if (archive.size() < sizeof(obslite::pack::ArchiveHeader)) {
        outErr = L"Arşiv başlığı bozuk.";
        return false;
    }

    obslite::pack::ArchiveHeader hdr{};
    std::memcpy(&hdr, archive.data(), sizeof(hdr));
    cursor += sizeof(hdr);

    if (std::memcmp(hdr.magic, obslite::pack::kMagic, sizeof(hdr.magic)) != 0 ||
        hdr.version != obslite::pack::kFormatVersion ||
        hdr.fileCount == 0 ||
        hdr.fileCount > 16) {
        outErr = L"Arşiv biçimi doğrulanamadı.";
        return false;
    }

    for (uint32_t i = 0; i < hdr.fileCount; ++i) {
        if (cursor + sizeof(obslite::pack::FileEntryHeader) > archive.size()) {
            outErr = L"Dosya başlığı eksik.";
            return false;
        }
        obslite::pack::FileEntryHeader eh{};
        std::memcpy(&eh, archive.data() + cursor, sizeof(eh));
        cursor += sizeof(eh);
        eh.name[sizeof(eh.name) - 1] = '\0';

        if (cursor + eh.size > archive.size()) {
            outErr = L"Dosya verisi eksik.";
            return false;
        }

        const uint32_t actualCrc = obslite::pack::ComputeCrc32(archive.data() + cursor, eh.size);
        if (actualCrc != eh.crc32) {
            outErr = L"Dosya bütünlük doğrulaması (CRC32) başarısız.";
            return false;
        }

        ExtractedFile f;
        f.name = eh.name;
        f.data.assign(archive.data() + cursor, archive.data() + cursor + eh.size);
        outFiles.push_back(std::move(f));
        cursor += eh.size;
    }

    return true;
}

std::wstring AsciiToWide(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}

bool WriteFileAll(const std::filesystem::path& path, const std::vector<uint8_t>& data) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    if (!data.empty()) {
        ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    ofs.flush();
    return ofs.good();
}

bool RegisterUninstallEntry(
    const std::wstring& installDir,
    const std::wstring& exePath,
    const std::wstring& uninstallPath,
    DWORD estimatedKb) {
    HKEY hKey = nullptr;
    const LONG rc = ::RegCreateKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\OBS-Lite",
        0,
        nullptr,
        0,
        KEY_WRITE,
        nullptr,
        &hKey,
        nullptr);
    if (rc != ERROR_SUCCESS || !hKey) {
        return false;
    }

    auto setSz = [&](const wchar_t* name, const std::wstring& val) {
        ::RegSetValueExW(
            hKey,
            name,
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(val.c_str()),
            static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    };
    auto setDword = [&](const wchar_t* name, DWORD val) {
        ::RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    };

    const std::wstring quotedUninst = L"\"" + uninstallPath + L"\"";
    const std::wstring quietUninst = L"\"" + uninstallPath + L"\" --silent";

    setSz(L"DisplayName", L"OBS-Lite");
    setSz(L"DisplayVersion", L"2.3.0");
    setSz(L"Publisher", L"OBS-Lite");
    setSz(L"InstallLocation", installDir);
    setSz(L"DisplayIcon", exePath);
    setSz(L"UninstallString", quotedUninst);
    setSz(L"QuietUninstallString", quietUninst);
    setDword(L"EstimatedSize", estimatedKb);
    setDword(L"NoModify", 1);
    setDword(L"NoRepair", 1);

    ::RegCloseKey(hKey);
    return true;
}

template <typename ProgressFn>
bool PerformInstallCore(
    const std::wstring& installDir,
    bool createDesktopShortcut,
    bool createStartMenuShortcut,
    ProgressFn&& onProgress,
    std::wstring& outErr) {
    onProgress(15, L"LZMS kurulum arşivi açılıyor...");

    std::vector<ExtractedFile> files;
    if (!LoadAndDecompressPayload(files, outErr)) {
        return false;
    }

    onProgress(40, L"Hedef klasör ve program dosyaları yazılıyor...");

    std::error_code ec;
    const std::filesystem::path targetDir(installDir);
    std::filesystem::create_directories(targetDir, ec);
    if (ec && !std::filesystem::exists(targetDir)) {
        outErr = L"Kurulum klasörü oluşturulamadı: " + installDir;
        return false;
    }

    size_t totalBytes = 0;
    std::filesystem::path mainExePath;
    std::filesystem::path uninstExePath;

    for (const auto& f : files) {
        const std::filesystem::path outFile = targetDir / AsciiToWide(f.name);
        if (!WriteFileAll(outFile, f.data)) {
            outErr = L"Dosya yazılamadı: " + outFile.wstring();
            return false;
        }
        totalBytes += f.data.size();
        if (f.name == "OBS-Lite.exe") {
            mainExePath = outFile;
        } else if (f.name == "Uninstall.exe") {
            uninstExePath = outFile;
        }
    }

    if (mainExePath.empty()) {
        mainExePath = targetDir / L"OBS-Lite.exe";
    }
    if (uninstExePath.empty()) {
        uninstExePath = targetDir / L"Uninstall.exe";
    }

    if (createDesktopShortcut || createStartMenuShortcut) {
        onProgress(70, L"Kısayollar oluşturuluyor...");
        if (createDesktopShortcut) {
            const std::wstring desktop = obslite::yami::GetKnownFolderW(FOLDERID_Desktop);
            if (!desktop.empty()) {
                const std::wstring lnk = (std::filesystem::path(desktop) / L"OBS-Lite.lnk").wstring();
                (void)obslite::yami::CreateShellShortcutW(
                    lnk,
                    mainExePath.wstring(),
                    L"",
                    targetDir.wstring(),
                    L"OBS-Lite - Ultra Hafif 4K Ekran ve Stüdyo Ses Kaydedici");
            }
        }
        if (createStartMenuShortcut) {
            const std::wstring programs = obslite::yami::GetKnownFolderW(FOLDERID_Programs);
            if (!programs.empty()) {
                const std::filesystem::path smFolder = std::filesystem::path(programs) / L"OBS-Lite";
                (void)obslite::yami::CreateShellShortcutW(
                    (smFolder / L"OBS-Lite.lnk").wstring(),
                    mainExePath.wstring(),
                    L"",
                    targetDir.wstring(),
                    L"OBS-Lite - Ultra Hafif 4K Ekran ve Stüdyo Ses Kaydedici");
                (void)obslite::yami::CreateShellShortcutW(
                    (smFolder / L"Kaldır.lnk").wstring(),
                    uninstExePath.wstring(),
                    L"",
                    targetDir.wstring(),
                    L"OBS-Lite Kaldırıcı");
            }
        }
    }

    onProgress(88, L"Windows Uygulamalar ve Özellikler kaydı yapılıyor...");
    const DWORD estimatedKb = static_cast<DWORD>((std::max<size_t>)(1, totalBytes / 1024));
    if (!RegisterUninstallEntry(
            targetDir.wstring(),
            mainExePath.wstring(),
            uninstExePath.wstring(),
            estimatedKb)) {
        outErr = L"Windows kaldırma kaydı (HKCU) yazılamadı.";
        return false;
    }

    onProgress(100, L"Kurulum başarıyla tamamlandı!");
    return true;
}

bool BrowseFolderModern(HWND owner, std::wstring& inOutDir) {
    Microsoft::WRL::ComPtr<IFileOpenDialog> dlg;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))) || !dlg) {
        return false;
    }
    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    dlg->SetTitle(L"OBS-Lite Kurulum Klasörünü Seçin");
    if (!inOutDir.empty()) {
        Microsoft::WRL::ComPtr<IShellItem> folder;
        if (SUCCEEDED(::SHCreateItemFromParsingName(inOutDir.c_str(), nullptr, IID_PPV_ARGS(&folder))) && folder) {
            dlg->SetFolder(folder.Get());
        }
    }
    if (FAILED(dlg->Show(owner))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IShellItem> res;
    if (FAILED(dlg->GetResult(&res)) || !res) return false;
    PWSTR psz = nullptr;
    if (FAILED(res->GetDisplayName(SIGDN_FILESYSPATH, &psz)) || !psz) return false;
    inOutDir = psz;
    ::CoTaskMemFree(psz);
    return true;
}

bool CaptureWindowToPng(HWND hwnd, const std::wstring& outPngPath) {
    RECT wr{};
    ::GetWindowRect(hwnd, &wr);
    const int w = wr.right - wr.left;
    const int h = wr.bottom - wr.top;
    if (w <= 0 || h <= 0) return false;

    HDC screenDc = ::GetDC(nullptr);
    HDC memDc = ::CreateCompatibleDC(screenDc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* pvBits = nullptr;
    HBITMAP dib = ::CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, &pvBits, nullptr, 0);
    if (!dib || !pvBits) {
        if (dib) ::DeleteObject(dib);
        ::DeleteDC(memDc);
        ::ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ oldBmp = ::SelectObject(memDc, dib);
    constexpr UINT kPwRenderFullContent = 2;
    BOOL capOk = ::PrintWindow(hwnd, memDc, kPwRenderFullContent);
    if (!capOk) {
        capOk = ::PrintWindow(hwnd, memDc, 0);
    }

    bool pngOk = false;
    if (capOk) {
        std::error_code ec;
        const std::filesystem::path p(outPngPath);
        if (p.has_parent_path()) {
            std::filesystem::create_directories(p.parent_path(), ec);
        }

        Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
        if (SUCCEEDED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) && wic) {
            Microsoft::WRL::ComPtr<IWICStream> stream;
            Microsoft::WRL::ComPtr<IWICBitmapEncoder> enc;
            Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
            if (SUCCEEDED(wic->CreateStream(&stream)) &&
                SUCCEEDED(stream->InitializeFromFilename(outPngPath.c_str(), GENERIC_WRITE)) &&
                SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
                SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
                SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
                SUCCEEDED(frame->Initialize(nullptr)) &&
                SUCCEEDED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) {
                WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
                if (SUCCEEDED(frame->SetPixelFormat(&pf))) {
                    const UINT stride = static_cast<UINT>(w) * 4u;
                    if (SUCCEEDED(frame->WritePixels(static_cast<UINT>(h), stride, stride * static_cast<UINT>(h), static_cast<BYTE*>(pvBits))) &&
                        SUCCEEDED(frame->Commit()) &&
                        SUCCEEDED(enc->Commit())) {
                        pngOk = true;
                    }
                }
            }
        }
    }

    ::SelectObject(memDc, oldBmp);
    ::DeleteObject(dib);
    ::DeleteDC(memDc);
    ::ReleaseDC(nullptr, screenDc);
    return pngOk;
}

struct SetupState {
    HWND hwnd = nullptr;
    HWND editPath = nullptr;
    HWND btnBrowse = nullptr;
    HWND chkDesktop = nullptr;
    HWND chkStartMenu = nullptr;
    HWND chkLaunch = nullptr;
    HWND btnPrimary = nullptr;
    HWND btnCancel = nullptr;

    UINT dpi = 96;
    HFONT fontRegular = nullptr;
    HFONT fontBold = nullptr;
    HFONT fontTitle = nullptr;
    HFONT fontSmall = nullptr;
    HBRUSH editBgBrush = nullptr;
    HICON appIcon = nullptr;

    SetupPage page = SetupPage::Options;
    std::wstring installDir;
    bool optDesktop = true;
    bool optStartMenu = true;
    bool optLaunch = true;

    std::mutex statusMutex;
    int progressPct = 0;
    std::wstring progressStatus = L"Hazırlanıyor...";
    bool installOk = false;
    std::wstring errorMsg;
    std::thread worker;
};

void LayoutSetupControls(SetupState* st) {
    if (!st || !st->hwnd) return;
    RECT cr{};
    ::GetClientRect(st->hwnd, &cr);
    const int w = cr.right - cr.left;
    const int h = cr.bottom - cr.top;
    const UINT d = st->dpi;

    const int padX = obslite::yami::Spx(20, d);
    const int headerH = obslite::yami::Spx(74, d);
    const int footerH = obslite::yami::Spx(60, d);
    const int cardTop = headerH;
    const int cardBot = h - footerH;
    const int inX = padX + obslite::yami::Spx(20, d);
    const int inW = w - inX * 2;

    const bool showOpt = (st->page == SetupPage::Options);
    const int editY = cardTop + obslite::yami::Spx(124, d);
    const int editH = obslite::yami::Spx(22, d);
    const int framePad = obslite::yami::Spx(6, d);
    const int browseW = obslite::yami::Spx(100, d);
    const int gap = obslite::yami::Spx(10, d);

    if (st->editPath) {
        ::SetWindowPos(
            st->editPath,
            nullptr,
            inX + obslite::yami::Spx(8, d),
            editY + framePad,
            inW - browseW - gap - obslite::yami::Spx(16, d),
            editH,
            SWP_NOZORDER);
        ::ShowWindow(st->editPath, showOpt ? SW_SHOW : SW_HIDE);
    }
    if (st->btnBrowse) {
        ::SetWindowPos(
            st->btnBrowse,
            nullptr,
            inX + inW - browseW,
            editY,
            browseW,
            editH + framePad * 2,
            SWP_NOZORDER);
        ::ShowWindow(st->btnBrowse, showOpt ? SW_SHOW : SW_HIDE);
    }

    const int chkY0 = editY + editH + framePad * 2 + obslite::yami::Spx(18, d);
    const int chkH = obslite::yami::Spx(24, d);
    const int chkStep = obslite::yami::Spx(30, d);

    if (st->chkDesktop) {
        ::SetWindowPos(st->chkDesktop, nullptr, inX, chkY0, inW, chkH, SWP_NOZORDER);
        ::ShowWindow(st->chkDesktop, showOpt ? SW_SHOW : SW_HIDE);
    }
    if (st->chkStartMenu) {
        ::SetWindowPos(st->chkStartMenu, nullptr, inX, chkY0 + chkStep, inW, chkH, SWP_NOZORDER);
        ::ShowWindow(st->chkStartMenu, showOpt ? SW_SHOW : SW_HIDE);
    }
    if (st->chkLaunch) {
        ::SetWindowPos(st->chkLaunch, nullptr, inX, chkY0 + chkStep * 2, inW, chkH, SWP_NOZORDER);
        ::ShowWindow(st->chkLaunch, showOpt ? SW_SHOW : SW_HIDE);
    }

    const int btnH = obslite::yami::Spx(32, d);
    const int btnY = cardBot + (footerH - btnH) / 2;
    const int wCancel = obslite::yami::Spx(96, d);
    const int wPrimary = obslite::yami::Spx(114, d);

    if (st->page == SetupPage::Done) {
        if (st->btnCancel) ::ShowWindow(st->btnCancel, SW_HIDE);
        if (st->btnPrimary) {
            ::SetWindowPos(st->btnPrimary, nullptr, w - padX - wPrimary, btnY, wPrimary, btnH, SWP_NOZORDER);
            ::SetWindowTextW(st->btnPrimary, L"Bitir");
            ::EnableWindow(st->btnPrimary, TRUE);
            ::ShowWindow(st->btnPrimary, SW_SHOW);
        }
    } else if (st->page == SetupPage::Progress) {
        if (st->btnCancel) {
            ::SetWindowPos(st->btnCancel, nullptr, w - padX - wCancel, btnY, wCancel, btnH, SWP_NOZORDER);
            ::EnableWindow(st->btnCancel, FALSE);
            ::ShowWindow(st->btnCancel, SW_SHOW);
        }
        if (st->btnPrimary) {
            ::SetWindowPos(st->btnPrimary, nullptr, w - padX - wCancel - gap - wPrimary, btnY, wPrimary, btnH, SWP_NOZORDER);
            ::EnableWindow(st->btnPrimary, FALSE);
            ::ShowWindow(st->btnPrimary, SW_SHOW);
        }
    } else {
        if (st->btnCancel) {
            ::SetWindowPos(st->btnCancel, nullptr, w - padX - wCancel, btnY, wCancel, btnH, SWP_NOZORDER);
            ::EnableWindow(st->btnCancel, TRUE);
            ::ShowWindow(st->btnCancel, SW_SHOW);
        }
        if (st->btnPrimary) {
            ::SetWindowPos(st->btnPrimary, nullptr, w - padX - wCancel - gap - wPrimary, btnY, wPrimary, btnH, SWP_NOZORDER);
            ::SetWindowTextW(st->btnPrimary, L"Kur");
            ::EnableWindow(st->btnPrimary, TRUE);
            ::ShowWindow(st->btnPrimary, SW_SHOW);
        }
    }
}

void PaintSetupWindow(HWND hwnd, SetupState* st) {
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

    HBRUSH winBg = ::CreateSolidBrush(obslite::yami::kBgWindow);
    ::FillRect(memDc, &cr, winBg);
    ::DeleteObject(winBg);

    const int padX = obslite::yami::Spx(20, d);
    const int headerH = obslite::yami::Spx(74, d);
    const int footerH = obslite::yami::Spx(60, d);
    const int cardTop = headerH;
    const int cardBot = h - footerH;

    // Header icon & title
    if (st->appIcon) {
        const int icoSz = obslite::yami::Spx(38, d);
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

    const int hdrTxtX = padX + obslite::yami::Spx(48, d);
    ::SetBkMode(memDc, TRANSPARENT);
    ::SetTextColor(memDc, obslite::yami::kText);
    HGDIOBJ oldFont = ::SelectObject(memDc, st->fontTitle);
    RECT hdrTitleRc{ hdrTxtX, obslite::yami::Spx(14, d), w - padX, obslite::yami::Spx(42, d) };
    ::DrawTextW(memDc, L"OBS-Lite v2.3 Kurulum Sihirbazı", -1, &hdrTitleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    ::SelectObject(memDc, st->fontSmall);
    ::SetTextColor(memDc, obslite::yami::kTextMuted);
    RECT hdrSubRc{ hdrTxtX, obslite::yami::Spx(42, d), w - padX, obslite::yami::Spx(62, d) };
    ::DrawTextW(
        memDc,
        L"4K UHD GPU Kayıt (NVENC / AMF / QSV) ve Stüdyo Broadcast Ses Motoru",
        -1,
        &hdrSubRc,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Main Card (#272A33 + 1px #3C404D border)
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

    // Footer top border line
    HPEN footPen = ::CreatePen(PS_SOLID, 1, obslite::yami::kBorder);
    oldPen = ::SelectObject(memDc, footPen);
    ::MoveToEx(memDc, 0, cardBot, nullptr);
    ::LineTo(memDc, w, cardBot);
    ::SelectObject(memDc, oldPen);
    ::DeleteObject(footPen);
    ::DeleteObject(bdPen);

    const int inX = padX + obslite::yami::Spx(20, d);
    const int inR = w - padX - obslite::yami::Spx(20, d);

    if (st->page == SetupPage::Options) {
        ::SelectObject(memDc, st->fontBold);
        ::SetTextColor(memDc, obslite::yami::kTextLight);
        RECT bHdr{ inX, cardTop + obslite::yami::Spx(16, d), inR, cardTop + obslite::yami::Spx(36, d) };
        ::DrawTextW(memDc, L"Neler Kurulacak?", -1, &bHdr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        ::SelectObject(memDc, st->fontSmall);
        ::SetTextColor(memDc, obslite::yami::kTextMuted);
        RECT b1{ inX, cardTop + obslite::yami::Spx(38, d), inR, cardTop + obslite::yami::Spx(57, d) };
        RECT b2{ inX, cardTop + obslite::yami::Spx(57, d), inR, cardTop + obslite::yami::Spx(76, d) };
        RECT b3{ inX, cardTop + obslite::yami::Spx(76, d), inR, cardTop + obslite::yami::Spx(95, d) };
        ::DrawTextW(memDc, L"• Sıfır Kopya GPU Kayıt (NVIDIA NVENC / AMD AMF / Intel QSV — 4K60)", -1, &b1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        ::DrawTextW(memDc, L"• Stüdyo Ses Modu (STFT Gürültü Engelleme + Broadcast EQ + Kompresör)", -1, &b2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        ::DrawTextW(memDc, L"• Sıfır arka plan hizmeti, sıfır CMD penceresi ve temiz Kaldırıcı", -1, &b3, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        ::SelectObject(memDc, st->fontRegular);
        ::SetTextColor(memDc, obslite::yami::kTextLight);
        RECT lblRc{ inX, cardTop + obslite::yami::Spx(100, d), inR, cardTop + obslite::yami::Spx(120, d) };
        ::DrawTextW(memDc, L"Kurulum Klasörü:", -1, &lblRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // Dark flat input box outline around the EDIT control
        const int editY = cardTop + obslite::yami::Spx(124, d);
        const int boxH = obslite::yami::Spx(34, d);
        const int browseW = obslite::yami::Spx(100, d);
        const int gap = obslite::yami::Spx(10, d);
        RECT editOuter{ inX, editY, inR - browseW - gap, editY + boxH };

        HBRUSH edBr = ::CreateSolidBrush(obslite::yami::kBgWindow);
        HPEN edPen = ::CreatePen(PS_SOLID, 1, obslite::yami::kBorder);
        oldBr = ::SelectObject(memDc, edBr);
        oldPen = ::SelectObject(memDc, edPen);
        ::RoundRect(memDc, editOuter.left, editOuter.top, editOuter.right, editOuter.bottom, obslite::yami::Spx(4, d), obslite::yami::Spx(4, d));
        ::SelectObject(memDc, oldBr);
        ::SelectObject(memDc, oldPen);
        ::DeleteObject(edBr);
        ::DeleteObject(edPen);

        ::SelectObject(memDc, st->fontSmall);
        ::SetTextColor(memDc, obslite::yami::kTextMuted);
        RECT reqRc{ inX, cardBot - obslite::yami::Spx(32, d), inR, cardBot - obslite::yami::Spx(10, d) };
        ::DrawTextW(
            memDc,
            L"Gerekli disk alanı: ~1.5 MB   |   Kurulum için yönetici izni gerekmez",
            -1,
            &reqRc,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else if (st->page == SetupPage::Progress) {
        int pct = 0;
        std::wstring statusCopy;
        {
            std::lock_guard<std::mutex> lk(st->statusMutex);
            pct = std::clamp(st->progressPct, 0, 100);
            statusCopy = st->progressStatus;
        }

        ::SelectObject(memDc, st->fontTitle);
        ::SetTextColor(memDc, obslite::yami::kText);
        RECT tRc{ inX, cardTop + obslite::yami::Spx(54, d), inR, cardTop + obslite::yami::Spx(84, d) };
        ::DrawTextW(memDc, L"OBS-Lite Kuruluyor...", -1, &tRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        ::SelectObject(memDc, st->fontRegular);
        ::SetTextColor(memDc, obslite::yami::kTextLight);
        RECT sRc{ inX, cardTop + obslite::yami::Spx(90, d), inR, cardTop + obslite::yami::Spx(116, d) };
        ::DrawTextW(memDc, statusCopy.c_str(), -1, &sRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        const int barTop = cardTop + obslite::yami::Spx(130, d);
        const int barH = obslite::yami::Spx(18, d);
        RECT barRc{ inX, barTop, inR, barTop + barH };

        HBRUSH trackBr = ::CreateSolidBrush(obslite::yami::kBgWindow);
        HPEN trackPen = ::CreatePen(PS_SOLID, 1, obslite::yami::kBorder);
        oldBr = ::SelectObject(memDc, trackBr);
        oldPen = ::SelectObject(memDc, trackPen);
        ::RoundRect(memDc, barRc.left, barRc.top, barRc.right, barRc.bottom, obslite::yami::Spx(4, d), obslite::yami::Spx(4, d));
        ::SelectObject(memDc, oldBr);
        ::SelectObject(memDc, oldPen);
        ::DeleteObject(trackBr);
        ::DeleteObject(trackPen);

        if (pct > 0) {
            const int fillW = ((barRc.right - barRc.left - 4) * pct) / 100;
            RECT fillRc{ barRc.left + 2, barRc.top + 2, barRc.left + 2 + fillW, barRc.bottom - 2 };
            HBRUSH fillBr = ::CreateSolidBrush(obslite::yami::kPrimary);
            ::FillRect(memDc, &fillRc, fillBr);
            ::DeleteObject(fillBr);
        }

        wchar_t pctBuf[16]{};
        std::swprintf(pctBuf, sizeof(pctBuf) / sizeof(pctBuf[0]), L"%d%%", pct);
        ::SelectObject(memDc, st->fontSmall);
        ::SetTextColor(memDc, obslite::yami::kTextMuted);
        RECT pRc{ inX, barTop + barH + obslite::yami::Spx(8, d), inR, barTop + barH + obslite::yami::Spx(28, d) };
        ::DrawTextW(memDc, pctBuf, -1, &pRc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    } else {
        const bool ok = st->installOk;
        const int cx = inX + obslite::yami::Spx(18, d);
        const int cy = cardTop + obslite::yami::Spx(54, d);
        const int r = obslite::yami::Spx(18, d);

        HBRUSH badgeBr = ::CreateSolidBrush(ok ? obslite::yami::kGreen : obslite::yami::kDanger);
        HPEN badgePen = ::CreatePen(PS_SOLID, 1, ok ? obslite::yami::kGreen : RGB(0xE3, 0x3B, 0x57));
        oldBr = ::SelectObject(memDc, badgeBr);
        oldPen = ::SelectObject(memDc, badgePen);
        ::Ellipse(memDc, cx - r, cy - r, cx + r, cy + r);
        ::SelectObject(memDc, oldBr);
        ::SelectObject(memDc, oldPen);
        ::DeleteObject(badgeBr);
        ::DeleteObject(badgePen);

        if (ok) {
            HPEN chkPen = ::CreatePen(PS_SOLID, obslite::yami::Spx(3, d), obslite::yami::kBgWindow);
            oldPen = ::SelectObject(memDc, chkPen);
            POINT pts[3]{
                { cx - r * 45 / 100, cy },
                { cx - r * 10 / 100, cy + r * 38 / 100 },
                { cx + r * 48 / 100, cy - r * 35 / 100 }
            };
            ::Polyline(memDc, pts, 3);
            ::SelectObject(memDc, oldPen);
            ::DeleteObject(chkPen);
        }

        ::SelectObject(memDc, st->fontTitle);
        ::SetTextColor(memDc, obslite::yami::kText);
        RECT doneTitle{ cx + r + obslite::yami::Spx(14, d), cy - r, inR, cy + r };
        ::DrawTextW(
            memDc,
            ok ? L"OBS-Lite Başarıyla Kuruldu!" : L"Kurulum Tamamlanamadı",
            -1,
            &doneTitle,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        ::SelectObject(memDc, st->fontRegular);
        ::SetTextColor(memDc, obslite::yami::kTextLight);
        std::wstring summary = ok
            ? (L"Kurulum Konumu:\n" + st->installDir + L"\n\nWindows Uygulamalar ve Özellikler altından tek tıkla kaldırabilirsiniz.")
            : st->errorMsg;
        RECT sumRc{ inX, cy + r + obslite::yami::Spx(20, d), inR, cardBot - obslite::yami::Spx(18, d) };
        ::DrawTextW(memDc, summary.c_str(), -1, &sumRc, DT_LEFT | DT_WORDBREAK | DT_PATH_ELLIPSIS);
    }

    ::SelectObject(memDc, oldFont);

    ::BitBlt(hdc, 0, 0, w, h, memDc, 0, 0, SRCCOPY);
    ::SelectObject(memDc, oldBmp);
    ::DeleteObject(bmp);
    ::DeleteDC(memDc);
    ::EndPaint(hwnd, &ps);
}

void StartInstallThread(SetupState* st) {
    wchar_t pathBuf[MAX_PATH * 2]{};
    ::GetWindowTextW(st->editPath, pathBuf, static_cast<int>(sizeof(pathBuf) / sizeof(pathBuf[0])));
    st->installDir = pathBuf;
    if (st->installDir.empty()) {
        const std::wstring localApp = obslite::yami::GetKnownFolderW(FOLDERID_LocalAppData);
        st->installDir = (std::filesystem::path(localApp) / L"Programs" / L"OBS-Lite").wstring();
    }

    st->page = SetupPage::Progress;
    {
        std::lock_guard<std::mutex> lk(st->statusMutex);
        st->progressPct = 5;
        st->progressStatus = L"Kurulum başlatılıyor...";
    }
    LayoutSetupControls(st);
    ::InvalidateRect(st->hwnd, nullptr, FALSE);

    const std::wstring targetDir = st->installDir;
    const bool desktop = st->optDesktop;
    const bool startMenu = st->optStartMenu;
    HWND targetHwnd = st->hwnd;

    if (st->worker.joinable()) {
        st->worker.join();
    }
    st->worker = std::thread([st, targetDir, desktop, startMenu, targetHwnd]() {
        ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        std::wstring err;
        const bool ok = PerformInstallCore(
            targetDir,
            desktop,
            startMenu,
            [st, targetHwnd](int pct, const std::wstring& msg) {
                {
                    std::lock_guard<std::mutex> lk(st->statusMutex);
                    st->progressPct = pct;
                    st->progressStatus = msg;
                }
                ::PostMessageW(targetHwnd, WM_APP_PROGRESS, static_cast<WPARAM>(pct), 0);
            },
            err);
        if (!ok) {
            std::lock_guard<std::mutex> lk(st->statusMutex);
            st->errorMsg = err;
        }
        ::CoUninitialize();
        ::PostMessageW(targetHwnd, WM_APP_DONE, ok ? 1 : 0, 0);
    });
}

LRESULT CALLBACK SetupWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SetupState* st = reinterpret_cast<SetupState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        st = static_cast<SetupState*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        if (st) st->hwnd = hwnd;
    }

    switch (msg) {
        case WM_CREATE:
            if (st) {
                st->dpi = obslite::yami::GetSafeDpi(hwnd);
                st->fontRegular = obslite::yami::CreateSegoeFont(15, false, st->dpi);
                st->fontBold    = obslite::yami::CreateSegoeFont(15, true, st->dpi);
                st->fontTitle   = obslite::yami::CreateSegoeFont(19, true, st->dpi);
                st->fontSmall   = obslite::yami::CreateSegoeFont(13, false, st->dpi);
                st->editBgBrush = ::CreateSolidBrush(obslite::yami::kBgWindow);
                st->appIcon     = ::LoadIconW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APPICON));
            }
            return 0;

        case WM_CTLCOLOREDIT:
            if (st) {
                HDC hdcEdit = reinterpret_cast<HDC>(wParam);
                ::SetTextColor(hdcEdit, obslite::yami::kTextLight);
                ::SetBkColor(hdcEdit, obslite::yami::kBgWindow);
                return reinterpret_cast<LRESULT>(st->editBgBrush);
            }
            break;

        case WM_DRAWITEM: {
            if (!st) break;
            const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            if (!dis) break;
            if (dis->CtlID == ID_BTN_PRIMARY) {
                obslite::yami::DrawFlatButton(dis, obslite::yami::BtnStyle::Primary, st->fontBold, st->dpi);
                return TRUE;
            }
            if (dis->CtlID == ID_BTN_CANCEL || dis->CtlID == ID_BTN_BROWSE) {
                obslite::yami::DrawFlatButton(dis, obslite::yami::BtnStyle::Secondary, st->fontRegular, st->dpi);
                return TRUE;
            }
            if (dis->CtlID == ID_CHK_DESKTOP) {
                obslite::yami::DrawOwnerCheckbox(dis, st->optDesktop, obslite::yami::kBgBase, st->fontRegular, st->dpi);
                return TRUE;
            }
            if (dis->CtlID == ID_CHK_STARTMENU) {
                obslite::yami::DrawOwnerCheckbox(dis, st->optStartMenu, obslite::yami::kBgBase, st->fontRegular, st->dpi);
                return TRUE;
            }
            if (dis->CtlID == ID_CHK_LAUNCH) {
                obslite::yami::DrawOwnerCheckbox(dis, st->optLaunch, obslite::yami::kBgBase, st->fontRegular, st->dpi);
                return TRUE;
            }
            break;
        }

        case WM_APP_PROGRESS:
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_APP_DONE:
            if (st) {
                if (st->worker.joinable()) {
                    st->worker.join();
                }
                st->installOk = (wParam != 0);
                st->page = SetupPage::Done;
                LayoutSetupControls(st);
                ::InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_COMMAND:
            if (!st) break;
            switch (LOWORD(wParam)) {
                case ID_BTN_BROWSE:
                    if (st->page == SetupPage::Options) {
                        wchar_t buf[MAX_PATH * 2]{};
                        ::GetWindowTextW(st->editPath, buf, static_cast<int>(sizeof(buf) / sizeof(buf[0])));
                        std::wstring dir = buf;
                        if (BrowseFolderModern(hwnd, dir)) {
                            std::filesystem::path p(dir);
                            if (p.filename() != L"OBS-Lite") {
                                p /= L"OBS-Lite";
                            }
                            st->installDir = p.wstring();
                            ::SetWindowTextW(st->editPath, st->installDir.c_str());
                        }
                    }
                    return 0;

                case ID_CHK_DESKTOP:
                    st->optDesktop = !st->optDesktop;
                    ::InvalidateRect(st->chkDesktop, nullptr, FALSE);
                    return 0;

                case ID_CHK_STARTMENU:
                    st->optStartMenu = !st->optStartMenu;
                    ::InvalidateRect(st->chkStartMenu, nullptr, FALSE);
                    return 0;

                case ID_CHK_LAUNCH:
                    st->optLaunch = !st->optLaunch;
                    ::InvalidateRect(st->chkLaunch, nullptr, FALSE);
                    return 0;

                case ID_BTN_PRIMARY:
                    if (st->page == SetupPage::Options) {
                        StartInstallThread(st);
                    } else if (st->page == SetupPage::Done) {
                        if (st->installOk && st->optLaunch) {
                            const std::wstring exe = (std::filesystem::path(st->installDir) / L"OBS-Lite.exe").wstring();
                            ::ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, st->installDir.c_str(), SW_SHOWNORMAL);
                        }
                        ::DestroyWindow(hwnd);
                    }
                    return 0;

                case ID_BTN_CANCEL:
                    if (st->page == SetupPage::Options) {
                        ::DestroyWindow(hwnd);
                    }
                    return 0;
            }
            break;

        case WM_CLOSE:
            if (st && st->page == SetupPage::Progress) {
                return 0; // Block closing mid-write
            }
            ::DestroyWindow(hwnd);
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
            if (st) {
                PaintSetupWindow(hwnd, st);
                return 0;
            }
            break;

        case WM_DESTROY:
            if (st) {
                if (st->worker.joinable()) st->worker.join();
                if (st->fontRegular) ::DeleteObject(st->fontRegular);
                if (st->fontBold) ::DeleteObject(st->fontBold);
                if (st->fontTitle) ::DeleteObject(st->fontTitle);
                if (st->fontSmall) ::DeleteObject(st->fontSmall);
                if (st->editBgBrush) ::DeleteObject(st->editBgBrush);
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

    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);
    bool silentInstall = false;
    bool noShortcuts = false;
    bool noLaunch = false;
    std::wstring silentDir;
    std::wstring screenshotPng;

    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--silent-install" && i + 1 < argc) {
                silentInstall = true;
                silentDir = argv[++i];
            } else if (a == L"--no-shortcuts") {
                noShortcuts = true;
            } else if (a == L"--no-launch") {
                noLaunch = true;
            } else if (a == L"--screenshot" && i + 1 < argc) {
                screenshotPng = argv[++i];
            }
        }
        ::LocalFree(argv);
    }

    if (silentInstall) {
        std::wstring err;
        const bool ok = PerformInstallCore(
            silentDir,
            !noShortcuts,
            !noShortcuts,
            [](int, const std::wstring&) {},
            err);
        if (ok && !noLaunch) {
            const std::wstring exe = (std::filesystem::path(silentDir) / L"OBS-Lite.exe").wstring();
            ::ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, silentDir.c_str(), SW_SHOWNORMAL);
        }
        ::CoUninitialize();
        return ok ? 0 : 1;
    }

    SetupState st;
    {
        const std::wstring localApp = obslite::yami::GetKnownFolderW(FOLDERID_LocalAppData);
        if (!localApp.empty()) {
            st.installDir = (std::filesystem::path(localApp) / L"Programs" / L"OBS-Lite").wstring();
        } else {
            st.installDir = L"C:\\OBS-Lite";
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SetupWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = ::LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APPICON));
    wc.lpszClassName = L"OBSLiteSetupClass";
    ::RegisterClassExW(&wc);

    const UINT dpi = obslite::yami::GetSafeDpi(nullptr);
    const int winW = obslite::yami::Spx(630, dpi);
    const int winH = obslite::yami::Spx(465, dpi);
    RECT adj{ 0, 0, winW, winH };
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    ::AdjustWindowRectEx(&adj, style, FALSE, 0);
    const int outerW = adj.right - adj.left;
    const int outerH = adj.bottom - adj.top;
    const int scrW = ::GetSystemMetrics(SM_CXSCREEN);
    const int scrH = ::GetSystemMetrics(SM_CYSCREEN);

    HWND hwnd = ::CreateWindowExW(
        0,
        wc.lpszClassName,
        L"OBS-Lite v2.3 Kurulum",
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
    obslite::yami::ResizeAndCenterForClientDpi(hwnd, 630, 465, st.dpi);
    obslite::yami::EnableDarkTitleBar(hwnd);
    st.appIcon = wc.hIcon;

    st.editPath = ::CreateWindowExW(
        0, L"EDIT", st.installDir.c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_EDIT_PATH)), hInstance, nullptr);
    ::SendMessageW(st.editPath, WM_SETFONT, reinterpret_cast<WPARAM>(st.fontRegular), TRUE);

    st.btnBrowse = ::CreateWindowExW(
        0, L"BUTTON", L"Gözat...",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_BROWSE)), hInstance, nullptr);
    st.chkDesktop = ::CreateWindowExW(
        0, L"BUTTON", L"Masaüstü kısayolu oluştur",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_CHK_DESKTOP)), hInstance, nullptr);
    st.chkStartMenu = ::CreateWindowExW(
        0, L"BUTTON", L"Başlat Menüsü kısayolu oluştur",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_CHK_STARTMENU)), hInstance, nullptr);
    st.chkLaunch = ::CreateWindowExW(
        0, L"BUTTON", L"Kurulumdan sonra OBS-Lite'ı başlat",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_CHK_LAUNCH)), hInstance, nullptr);
    st.btnPrimary = ::CreateWindowExW(
        0, L"BUTTON", L"Kur",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_PRIMARY)), hInstance, nullptr);
    st.btnCancel = ::CreateWindowExW(
        0, L"BUTTON", L"İptal",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_BTN_CANCEL)), hInstance, nullptr);

    obslite::yami::InstallHoverTracking(st.btnBrowse);
    obslite::yami::InstallHoverTracking(st.chkDesktop);
    obslite::yami::InstallHoverTracking(st.chkStartMenu);
    obslite::yami::InstallHoverTracking(st.chkLaunch);
    obslite::yami::InstallHoverTracking(st.btnPrimary);
    obslite::yami::InstallHoverTracking(st.btnCancel);
    LayoutSetupControls(&st);

    if (!screenshotPng.empty()) {
        ::ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        ::RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
        MSG m{};
        for (int k = 0; k < 20; ++k) {
            while (::PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                ::TranslateMessage(&m);
                ::DispatchMessageW(&m);
            }
            ::Sleep(5);
        }
        const bool capOk = CaptureWindowToPng(hwnd, screenshotPng);
        ::DestroyWindow(hwnd);
        ::CoUninitialize();
        return capOk ? 0 : 1;
    }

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
