#include "platform/overlay_osd.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace obslite {

namespace {

constexpr wchar_t kOsdClassName[] = L"OBSLiteRecordingOsdClass";

struct FindMonitorCtx {
    int targetIndex = 0;
    int currentIndex = 0;
    RECT foundWorkArea{};
    bool found = false;
};

BOOL CALLBACK EnumMonitorsForOsdProc(HMONITOR hMon, HDC, LPRECT, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindMonitorCtx*>(lParam);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (::GetMonitorInfoW(hMon, &mi)) {
        if (ctx->currentIndex == ctx->targetIndex) {
            ctx->foundWorkArea = mi.rcWork;
            ctx->found = true;
            return FALSE;
        }
        ++ctx->currentIndex;
    }
    return TRUE;
}

float DistanceToRoundedRectEdge(float px, float py, float w, float h, float r) {
    const float halfW = w * 0.5f - r;
    const float halfH = h * 0.5f - r;
    const float dx = std::max(0.0f, std::fabs(px - w * 0.5f) - halfW);
    const float dy = std::max(0.0f, std::fabs(py - h * 0.5f) - halfH);
    return std::sqrt(dx * dx + dy * dy) - r;
}

} // namespace

RecordingOsdOverlay::~RecordingOsdOverlay() {
    Shutdown();
}

bool RecordingOsdOverlay::Initialize(HINSTANCE hInst) {
    Shutdown();

    m_hInst = hInst ? hInst : ::GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &RecordingOsdOverlay::StaticWndProc;
    wc.hInstance = m_hInst;
    wc.lpszClassName = kOsdClassName;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);

    if (::RegisterClassExW(&wc)) {
        m_classRegistered = true;
    } else if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const DWORD exStyle =
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    m_hwnd = ::CreateWindowExW(
        exStyle,
        kOsdClassName,
        L"OBS-Lite OSD",
        WS_POPUP,
        0, 0, 220, 34,
        nullptr,
        nullptr,
        m_hInst,
        this);

    if (!m_hwnd) {
        Shutdown();
        return false;
    }

    m_captureExcluded = (::SetWindowDisplayAffinity(m_hwnd, WDA_EXCLUDEFROMCAPTURE) != FALSE);

    m_fontBold = ::CreateFontW(
        -15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    m_fontBadge = ::CreateFontW(
        -12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    m_visible = false;
    return true;
}

void RecordingOsdOverlay::Shutdown() {
    if (m_hwnd) {
        ::DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    if (m_classRegistered && m_hInst) {
        ::UnregisterClassW(kOsdClassName, m_hInst);
        m_classRegistered = false;
    }
    if (m_fontBold) {
        ::DeleteObject(m_fontBold);
        m_fontBold = nullptr;
    }
    if (m_fontBadge) {
        ::DeleteObject(m_fontBadge);
        m_fontBadge = nullptr;
    }
    m_captureExcluded = false;
    m_visible = false;
    m_lastState = RecordState::Idle;
    m_lastSec = -1;
}

void RecordingOsdOverlay::Update(
    bool enabled,
    RecordState state,
    double elapsedSec,
    bool micMuted,
    int cornerIndex,
    int monitorIndex,
    int speedMultiplier,
    bool privacyBlackout,
    const std::wstring& toastText) {
    if (!m_hwnd) {
        return;
    }

    const bool hasToast = !toastText.empty();
    const bool isRecOrPaused = (state == RecordState::Recording || state == RecordState::Paused);
    const bool shouldShow = enabled && (isRecOrPaused || hasToast);
    if (!shouldShow) {
        if (m_visible) {
            ::ShowWindow(m_hwnd, SW_HIDE);
            m_visible = false;
            m_lastState = RecordState::Idle;
            m_lastSec = -1;
            m_lastToastText.clear();
        }
        return;
    }

    const int totalSec = (std::max)(0, static_cast<int>(elapsedSec));
    if (m_visible &&
        state == m_lastState &&
        totalSec == m_lastSec &&
        micMuted == m_lastMicMuted &&
        cornerIndex == m_lastCorner &&
        monitorIndex == m_lastMonitor &&
        speedMultiplier == m_lastSpeedMultiplier &&
        privacyBlackout == m_lastPrivacyBlackout &&
        toastText == m_lastToastText) {
        return;
    }

    RenderPill(state, totalSec, micMuted, cornerIndex, monitorIndex, speedMultiplier, privacyBlackout, toastText);

    m_lastState = state;
    m_lastSec = totalSec;
    m_lastMicMuted = micMuted;
    m_lastCorner = cornerIndex;
    m_lastMonitor = monitorIndex;
    m_lastSpeedMultiplier = speedMultiplier;
    m_lastPrivacyBlackout = privacyBlackout;
    m_lastToastText = toastText;
}

void RecordingOsdOverlay::ComputeWindowPosition(
    int width,
    int height,
    int cornerIndex,
    int monitorIndex,
    int& outX,
    int& outY) const {
    RECT work{};
    FindMonitorCtx ctx{};
    ctx.targetIndex = (std::max)(0, monitorIndex);
    ::EnumDisplayMonitors(nullptr, nullptr, &EnumMonitorsForOsdProc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.found) {
        work = ctx.foundWorkArea;
    } else if (!::SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        work = { 0, 0, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN) };
    }

    constexpr int kMargin = 14;
    const int c = std::clamp(cornerIndex, 0, 3);
    const bool right = (c == 1 || c == 3);
    const bool bottom = (c == 2 || c == 3);

    outX = right ? (work.right - width - kMargin) : (work.left + kMargin);
    outY = bottom ? (work.bottom - height - kMargin) : (work.top + kMargin);
}

void RecordingOsdOverlay::RenderPill(
    RecordState state,
    int totalSec,
    bool micMuted,
    int cornerIndex,
    int monitorIndex,
    int speedMultiplier,
    bool privacyBlackout,
    const std::wstring& toastText) {
    const bool isRecOrPaused = (state == RecordState::Recording || state == RecordState::Paused);
    const int hrs = totalSec / 3600;
    const int mins = (totalSec % 3600) / 60;
    const int secs = totalSec % 60;

    wchar_t mainText[64]{};
    if (state == RecordState::Paused) {
        std::swprintf(mainText, sizeof(mainText) / sizeof(mainText[0]), L"DURAKLAT  %02d:%02d:%02d", hrs, mins, secs);
    } else if (state == RecordState::Recording) {
        std::swprintf(mainText, sizeof(mainText) / sizeof(mainText[0]), L"REC  %02d:%02d:%02d", hrs, mins, secs);
    } else {
        std::swprintf(mainText, sizeof(mainText) / sizeof(mainText[0]), L"OBS-LITE");
    }

    struct OsdBadge {
        std::wstring text;
        COLORREF color;
    };
    std::vector<OsdBadge> badges;
    if (speedMultiplier > 1 && isRecOrPaused) {
        wchar_t spdBuf[24]{};
        std::swprintf(spdBuf, sizeof(spdBuf) / sizeof(spdBuf[0]), L"%dx HIZ", speedMultiplier);
        badges.push_back({ spdBuf, RGB(94, 156, 255) });
    }
    if (privacyBlackout && isRecOrPaused) {
        badges.push_back({ L"GİZLİLİK", RGB(229, 175, 36) });
    }
    if (micMuted && isRecOrPaused) {
        badges.push_back({ L"MİK KAPALI", RGB(227, 59, 87) });
    }
    if (!toastText.empty()) {
        badges.push_back({ toastText, RGB(55, 210, 71) });
    }

    HDC screenDc = ::GetDC(nullptr);
    HDC memDc = ::CreateCompatibleDC(screenDc);
    HFONT boldH = m_fontBold ? m_fontBold : static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
    HFONT badgeH = m_fontBadge ? m_fontBadge : static_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));

    SIZE mainSz{};
    HGDIOBJ oldFont = ::SelectObject(memDc, boldH);
    ::GetTextExtentPoint32W(memDc, mainText, static_cast<int>(std::wcslen(mainText)), &mainSz);

    const int leftDotOffset = isRecOrPaused ? 30 : 12;
    int curX = leftDotOffset + mainSz.cx + 12;
    std::vector<int> dividerXs;
    std::vector<RECT> badgeRects;

    ::SelectObject(memDc, badgeH);
    for (const auto& b : badges) {
        dividerXs.push_back(curX);
        curX += 10;
        SIZE bSz{};
        ::GetTextExtentPoint32W(memDc, b.text.c_str(), static_cast<int>(b.text.size()), &bSz);
        RECT rc{ curX, 0, curX + bSz.cx + 2, 34 };
        badgeRects.push_back(rc);
        curX += bSz.cx + 12;
    }
    ::SelectObject(memDc, oldFont);

    const int pillW = std::clamp(curX, 110, 760);
    const int pillH = 34;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = pillW;
    bmi.bmiHeader.biHeight = -pillH; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP hBmp = ::CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (!hBmp || !dibBits) {
        if (hBmp) ::DeleteObject(hBmp);
        ::DeleteDC(memDc);
        ::ReleaseDC(nullptr, screenDc);
        return;
    }

    HGDIOBJ oldBmp = ::SelectObject(memDc, hBmp);

    auto* px = static_cast<uint32_t*>(dibBits);
    const uint32_t bgRgb = (0x1Du << 16) | (0x1Fu << 8) | 0x26u;
    for (int i = 0; i < pillW * pillH; ++i) {
        px[i] = bgRgb;
    }

    ::SetBkMode(memDc, TRANSPARENT);
    oldFont = ::SelectObject(memDc, boldH);
    ::SetTextColor(memDc, (state == RecordState::Paused) ? RGB(229, 175, 36) : RGB(255, 255, 255));
    RECT textRc{ leftDotOffset, 0, leftDotOffset + mainSz.cx + 4, pillH };
    ::DrawTextW(memDc, mainText, -1, &textRc, DT_SINGLELINE | DT_VCENTER | DT_LEFT);

    ::SelectObject(memDc, badgeH);
    for (size_t bi = 0; bi < badges.size(); ++bi) {
        ::SetTextColor(memDc, badges[bi].color);
        RECT bRc = badgeRects[bi];
        ::DrawTextW(memDc, badges[bi].text.c_str(), -1, &bRc, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    }

    ::SelectObject(memDc, oldFont);
    ::GdiFlush();

    const float dotCx = 16.5f;
    const float dotCy = pillH * 0.5f;
    const float dotR = 4.5f;
    const float dotColR = (state == RecordState::Paused) ? 229.0f : 227.0f;
    const float dotColG = (state == RecordState::Paused) ? 175.0f : 59.0f;
    const float dotColB = (state == RecordState::Paused) ? 36.0f : 87.0f;

    constexpr uint8_t kMaxAlpha = 238;
    for (int y = 0; y < pillH; ++y) {
        for (int x = 0; x < pillW; ++x) {
            const float fx = static_cast<float>(x) + 0.5f;
            const float fy = static_cast<float>(y) + 0.5f;
            const float dEdge = DistanceToRoundedRectEdge(fx, fy, static_cast<float>(pillW), static_cast<float>(pillH), 7.0f);

            if (dEdge > 0.7f) {
                px[y * pillW + x] = 0;
                continue;
            }

            uint32_t col = px[y * pillW + x];
            float r = static_cast<float>((col >> 16) & 0xFFu);
            float g = static_cast<float>((col >> 8) & 0xFFu);
            float b = static_cast<float>(col & 0xFFu);

            if (dEdge > -1.35f) {
                r = 0x3C;
                g = 0x40;
                b = 0x4D;
            }

            if (isRecOrPaused) {
                const float dx = fx - dotCx;
                const float dy = fy - dotCy;
                const float distDot = std::sqrt(dx * dx + dy * dy);
                if (distDot < dotR + 0.7f) {
                    const float cov = std::clamp((dotR + 0.5f) - distDot, 0.0f, 1.0f);
                    r = r * (1.0f - cov) + dotColR * cov;
                    g = g * (1.0f - cov) + dotColG * cov;
                    b = b * (1.0f - cov) + dotColB * cov;
                }
            }

            if (y >= 7 && y <= pillH - 8) {
                for (int divX : dividerXs) {
                    if (x == divX) {
                        r = 0x3C;
                        g = 0x40;
                        b = 0x4D;
                        break;
                    }
                }
            }

            const float edgeCov = std::clamp(0.5f - dEdge, 0.0f, 1.0f);
            const uint8_t a = static_cast<uint8_t>(std::lround(edgeCov * static_cast<float>(kMaxAlpha)));
            const float aNorm = static_cast<float>(a) / 255.0f;
            const uint32_t pr = static_cast<uint32_t>(std::lround(r * aNorm));
            const uint32_t pg = static_cast<uint32_t>(std::lround(g * aNorm));
            const uint32_t pb = static_cast<uint32_t>(std::lround(b * aNorm));
            px[y * pillW + x] = (static_cast<uint32_t>(a) << 24) | (pr << 16) | (pg << 8) | pb;
        }
    }

    int winX = 0;
    int winY = 0;
    ComputeWindowPosition(pillW, pillH, cornerIndex, monitorIndex, winX, winY);

    POINT dstPt{ winX, winY };
    SIZE dstSz{ pillW, pillH };
    POINT srcPt{ 0, 0 };
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;

    ::UpdateLayeredWindow(m_hwnd, screenDc, &dstPt, &dstSz, memDc, &srcPt, 0, &bf, ULW_ALPHA);
    ::SetWindowPos(m_hwnd, HWND_TOPMOST, winX, winY, pillW, pillH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    m_visible = true;

    ::SelectObject(memDc, oldBmp);
    ::DeleteObject(hBmp);
    ::DeleteDC(memDc);
    ::ReleaseDC(nullptr, screenDc);
}

LRESULT CALLBACK RecordingOsdOverlay::StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace obslite
