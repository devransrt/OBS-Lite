#include "ui/obs_theme.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>

namespace obslite::ObsTheme {

namespace {

AppTheme g_activeTheme = AppTheme::Dark;

constexpr ImVec4 HexCol(int r, int g, int b, float a = 1.0f) {
    return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, a);
}

ImU32 ToU32(const ImVec4& v) {
    return IM_COL32(
        static_cast<int>(std::clamp(v.x, 0.0f, 1.0f) * 255.0f + 0.5f),
        static_cast<int>(std::clamp(v.y, 0.0f, 1.0f) * 255.0f + 0.5f),
        static_cast<int>(std::clamp(v.z, 0.0f, 1.0f) * 255.0f + 0.5f),
        static_cast<int>(std::clamp(v.w, 0.0f, 1.0f) * 255.0f + 0.5f));
}

bool FileExistsW(const wchar_t* path) {
    const DWORD attrs = ::GetFileAttributesW(path);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

ImFont* LoadFontWithFallback(
    ImFontAtlas* atlas,
    const char* utf8Path,
    const wchar_t* widePath,
    float pixelSize,
    const ImFontConfig& cfg,
    const ImWchar* ranges) {
    if (atlas && FileExistsW(widePath)) {
        if (ImFont* loaded = atlas->AddFontFromFileTTF(utf8Path, pixelSize, &cfg, ranges)) {
            return loaded;
        }
    }
    return atlas ? atlas->AddFontDefault() : nullptr;
}

} // namespace

std::string WideToUtf8(const std::wstring& wstr) {
    if (wstr.empty()) {
        return {};
    }
    const int srcLen = static_cast<int>(wstr.size());
    const int bytesNeeded = ::WideCharToMultiByte(CP_UTF8, 0, wstr.data(), srcLen, nullptr, 0, nullptr, nullptr);
    if (bytesNeeded <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(bytesNeeded), '\0');
    const int written = ::WideCharToMultiByte(CP_UTF8, 0, wstr.data(), srcLen, out.data(), bytesNeeded, nullptr, nullptr);
    if (written <= 0) {
        return {};
    }
    return out;
}

AppTheme GetActiveTheme() {
    return g_activeTheme;
}

void ApplyThemeColors(AppTheme theme) {
    g_activeTheme = theme;

    if (theme == AppTheme::Light) {
        BgWindow      = HexCol(0xEA, 0xED, 0xF3); // Clean matte light slate frame
        BgBase        = HexCol(0xFF, 0xFF, 0xFF); // Crisp white dock/card surfaces
        BgPreview     = HexCol(0x1E, 0x20, 0x28); // Cinema dark mat for canvas clarity
        Grey5         = HexCol(0xDF, 0xE3, 0xEC); // Dock header strips
        Border        = HexCol(0xC5, 0xCB, 0xD8); // Hairline 1px flat borders
        ButtonBg      = HexCol(0xE4, 0xE8, 0xF0);
        ButtonHover   = HexCol(0xD5, 0xDB, 0xE7);
        ButtonDown    = HexCol(0xC6, 0xCE, 0xDD);
        Grey1         = HexCol(0x70, 0x78, 0x8C);
        Primary       = HexCol(0x28, 0x4C, 0xB8);
        PrimaryLight  = HexCol(0x3B, 0x62, 0xD6);
        PrimaryDark   = HexCol(0x1E, 0x3B, 0x94);
        Text          = HexCol(0x16, 0x19, 0x22);
        TextLight     = HexCol(0x25, 0x2A, 0x38);
        TextMuted     = HexCol(0x5E, 0x66, 0x79);
        TextOnPrimary = HexCol(0xFF, 0xFF, 0xFF);
        GreenLit      = HexCol(0x26, 0xB8, 0x3A);
        GreenUnlit    = HexCol(0xCE, 0xEF, 0xD2);
        YellowLit     = HexCol(0xD9, 0x9B, 0x0E);
        YellowUnlit   = HexCol(0xF5, 0xE5, 0xB8);
        RedLit        = HexCol(0xD9, 0x2B, 0x48);
        RedUnlit      = HexCol(0xF5, 0xC6, 0xCE);
    } else {
        BgWindow      = HexCol(0x1D, 0x1F, 0x26); // Official OBS Yami.obt
        BgBase        = HexCol(0x27, 0x2A, 0x33);
        BgPreview     = HexCol(0x13, 0x14, 0x1A);
        Grey5         = HexCol(0x32, 0x35, 0x40);
        Border        = HexCol(0x3C, 0x40, 0x4D);
        ButtonBg      = HexCol(0x3C, 0x40, 0x4D);
        ButtonHover   = HexCol(0x46, 0x4B, 0x59);
        ButtonDown    = HexCol(0x1D, 0x1F, 0x26);
        Grey1         = HexCol(0x5B, 0x62, 0x73);
        Primary       = HexCol(0x28, 0x4C, 0xB8);
        PrimaryLight  = HexCol(0x47, 0x6B, 0xD7);
        PrimaryDark   = HexCol(0x21, 0x3E, 0x97);
        Text          = HexCol(0xFF, 0xFF, 0xFF);
        TextLight     = HexCol(0xE1, 0xE1, 0xE1);
        TextMuted     = HexCol(0x96, 0x96, 0x96);
        TextOnPrimary = HexCol(0xFF, 0xFF, 0xFF);
        GreenLit      = HexCol(0x37, 0xD2, 0x47);
        GreenUnlit    = HexCol(0x17, 0x64, 0x1E);
        YellowLit     = HexCol(0xE5, 0xAF, 0x24);
        YellowUnlit   = HexCol(0x6E, 0x52, 0x0D);
        RedLit        = HexCol(0xE3, 0x3B, 0x57);
        RedUnlit      = HexCol(0x7D, 0x12, 0x24);
    }

    BgWindowU32      = ToU32(BgWindow);
    BgBaseU32        = ToU32(BgBase);
    BgPreviewU32     = ToU32(BgPreview);
    Grey5U32         = ToU32(Grey5);
    BorderU32        = ToU32(Border);
    ButtonBgU32      = ToU32(ButtonBg);
    ButtonHoverU32   = ToU32(ButtonHover);
    ButtonDownU32    = ToU32(ButtonDown);
    Grey1U32         = ToU32(Grey1);
    PrimaryU32       = ToU32(Primary);
    PrimaryLightU32  = ToU32(PrimaryLight);
    PrimaryDarkU32   = ToU32(PrimaryDark);
    TextU32          = ToU32(Text);
    TextLightU32     = ToU32(TextLight);
    TextMutedU32     = ToU32(TextMuted);
    TextOnPrimaryU32 = ToU32(TextOnPrimary);
    GreenLitU32      = ToU32(GreenLit);
    GreenUnlitU32    = ToU32(GreenUnlit);
    YellowLitU32     = ToU32(YellowLit);
    YellowUnlitU32   = ToU32(YellowUnlit);
    RedLitU32        = ToU32(RedLit);
    RedUnlitU32      = ToU32(RedUnlit);

    if (ImGui::GetCurrentContext() == nullptr) {
        return;
    }

    ImVec4* c = ImGui::GetStyle().Colors;
    const bool isLight = (theme == AppTheme::Light);

    c[ImGuiCol_Text]                      = Text;
    c[ImGuiCol_TextDisabled]              = TextMuted;
    c[ImGuiCol_WindowBg]                  = BgWindow;
    c[ImGuiCol_ChildBg]                   = BgBase;
    c[ImGuiCol_PopupBg]                   = BgBase;
    c[ImGuiCol_Border]                    = Border;
    c[ImGuiCol_BorderShadow]              = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

    c[ImGuiCol_FrameBg]                   = isLight ? HexCol(0xF3, 0xF5, 0xF9) : BgWindow;
    c[ImGuiCol_FrameBgHovered]            = isLight ? HexCol(0xE8, 0xEC, 0xF4) : Grey5;
    c[ImGuiCol_FrameBgActive]             = isLight ? HexCol(0xDC, 0xE2, 0xEE) : ButtonBg;

    c[ImGuiCol_TitleBg]                   = BgWindow;
    c[ImGuiCol_TitleBgActive]             = Grey5;
    c[ImGuiCol_TitleBgCollapsed]          = BgWindow;
    c[ImGuiCol_MenuBarBg]                 = isLight ? BgBase : BgWindow;

    c[ImGuiCol_ScrollbarBg]               = isLight ? HexCol(0xF1, 0xF3, 0xF8) : BgWindow;
    c[ImGuiCol_ScrollbarGrab]             = isLight ? HexCol(0xC2, 0xC9, 0xD6) : ButtonBg;
    c[ImGuiCol_ScrollbarGrabHovered]      = isLight ? HexCol(0xA4, 0xAE, 0xBF) : ButtonHover;
    c[ImGuiCol_ScrollbarGrabActive]       = Grey1;

    c[ImGuiCol_CheckMark]                 = isLight ? Primary : PrimaryLight;
    c[ImGuiCol_SliderGrab]                = Grey1;
    c[ImGuiCol_SliderGrabActive]          = isLight ? Primary : PrimaryLight;

    c[ImGuiCol_Button]                    = ButtonBg;
    c[ImGuiCol_ButtonHovered]             = ButtonHover;
    c[ImGuiCol_ButtonActive]              = ButtonDown;

    c[ImGuiCol_Header]                    = Primary;
    c[ImGuiCol_HeaderHovered]             = ButtonHover;
    c[ImGuiCol_HeaderActive]              = PrimaryDark;

    c[ImGuiCol_Separator]                 = Border;
    c[ImGuiCol_SeparatorHovered]          = Grey1;
    c[ImGuiCol_SeparatorActive]           = Primary;

    c[ImGuiCol_ResizeGrip]                = Border;
    c[ImGuiCol_ResizeGripHovered]         = Grey1;
    c[ImGuiCol_ResizeGripActive]          = Primary;

    c[ImGuiCol_Tab]                       = BgWindow;
    c[ImGuiCol_TabHovered]                = ButtonHover;
    c[ImGuiCol_TabSelected]               = Grey5;
    c[ImGuiCol_TabSelectedOverline]       = Primary;
    c[ImGuiCol_TabDimmed]                 = BgWindow;
    c[ImGuiCol_TabDimmedSelected]         = BgBase;
    c[ImGuiCol_TabDimmedSelectedOverline] = Border;

    c[ImGuiCol_PlotLines]                 = PrimaryLight;
    c[ImGuiCol_PlotLinesHovered]          = Text;
    c[ImGuiCol_PlotHistogram]             = Primary;
    c[ImGuiCol_PlotHistogramHovered]      = PrimaryLight;

    c[ImGuiCol_TableHeaderBg]             = Grey5;
    c[ImGuiCol_TableBorderStrong]         = Border;
    c[ImGuiCol_TableBorderLight]          = Border;
    c[ImGuiCol_TableRowBg]                = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_TableRowBgAlt]             = isLight ? ImVec4(0.0f, 0.0f, 0.0f, 0.025f) : ImVec4(1.0f, 1.0f, 1.0f, 0.02f);

    c[ImGuiCol_TextLink]                  = isLight ? Primary : PrimaryLight;
    c[ImGuiCol_TextSelectedBg]            = ImVec4(Primary.x, Primary.y, Primary.z, isLight ? 0.25f : 0.65f);
    c[ImGuiCol_DragDropTarget]            = PrimaryLight;
    c[ImGuiCol_NavCursor]                 = PrimaryLight;
    c[ImGuiCol_NavWindowingHighlight]     = PrimaryLight;
    c[ImGuiCol_NavWindowingDimBg]         = ImVec4(0.0f, 0.0f, 0.0f, 0.40f);
    c[ImGuiCol_ModalWindowDimBg]          = ImVec4(0.0f, 0.0f, 0.0f, isLight ? 0.35f : 0.55f);
}

bool LoadFontsAndApplyStyle(Fonts& outFonts, float dpiScale, AppTheme theme) {
    if (ImGui::GetCurrentContext() == nullptr) {
        return false;
    }

    const float scale = (std::isfinite(dpiScale) && dpiScale > 0.25f) ? std::clamp(dpiScale, 0.5f, 4.0f) : 1.0f;
    UiScale = scale;

    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    static const ImWchar kTurkishGlyphRanges[] = {
        0x0020, 0x00FF,
        0x011E, 0x011F,
        0x0130, 0x0131,
        0x015E, 0x015F,
        0x2013, 0x2026,
        0
    };

    ImFontConfig fontCfg;
    fontCfg.OversampleH = 2;
    fontCfg.OversampleV = 1;
    fontCfg.PixelSnapH = true;

    const float regularPx = std::round(15.0f * scale);
    const float smallPx   = std::round(13.0f * scale);

    constexpr const char* kSegoeRegularPath    = "C:\\Windows\\Fonts\\segoeui.ttf";
    constexpr const wchar_t* kSegoeRegularWide = L"C:\\Windows\\Fonts\\segoeui.ttf";
    constexpr const char* kSegoeBoldPath       = "C:\\Windows\\Fonts\\segoeuib.ttf";
    constexpr const wchar_t* kSegoeBoldWide    = L"C:\\Windows\\Fonts\\segoeuib.ttf";

    outFonts.regular = LoadFontWithFallback(io.Fonts, kSegoeRegularPath, kSegoeRegularWide, regularPx, fontCfg, kTurkishGlyphRanges);
    outFonts.bold    = LoadFontWithFallback(io.Fonts, kSegoeBoldPath,    kSegoeBoldWide,    regularPx, fontCfg, kTurkishGlyphRanges);
    outFonts.small   = LoadFontWithFallback(io.Fonts, kSegoeRegularPath, kSegoeRegularWide, smallPx,   fontCfg, kTurkishGlyphRanges);
    outFonts.status  = LoadFontWithFallback(io.Fonts, kSegoeRegularPath, kSegoeRegularWide, smallPx,   fontCfg, kTurkishGlyphRanges);

    if (outFonts.regular == nullptr) {
        outFonts.regular = io.Fonts->AddFontDefault();
    }
    if (outFonts.bold == nullptr) {
        outFonts.bold = outFonts.regular;
    }
    if (outFonts.small == nullptr) {
        outFonts.small = outFonts.regular;
    }
    if (outFonts.status == nullptr) {
        outFonts.status = outFonts.small;
    }

    io.FontDefault = outFonts.regular;

    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();

    style.WindowRounding     = 0.0f;
    style.ChildRounding      = 4.0f;
    style.FrameRounding      = 4.0f;
    style.PopupRounding      = 4.0f;
    style.GrabRounding       = 2.0f;
    style.ScrollbarRounding  = 4.0f;
    style.TabRounding        = 4.0f;

    style.ScrollbarSize      = 12.0f;
    style.GrabMinSize        = 10.0f;

    style.WindowBorderSize   = 1.0f;
    style.FrameBorderSize    = 1.0f;
    style.ChildBorderSize    = 1.0f;
    style.PopupBorderSize    = 1.0f;
    style.TabBorderSize      = 0.0f;
    style.TabBarBorderSize   = 1.0f;
    style.TabBarOverlineSize = 2.0f;

    style.WindowPadding      = ImVec2(8.0f, 8.0f);
    style.FramePadding       = ImVec2(8.0f, 5.0f);
    style.CellPadding        = ImVec2(6.0f, 4.0f);
    style.ItemSpacing        = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing   = ImVec2(6.0f, 4.0f);
    style.IndentSpacing      = 16.0f;
    style.ButtonTextAlign    = ImVec2(0.5f, 0.5f);
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);

    style.AntiAliasedLines   = true;
    style.AntiAliasedLinesUseTex = true;
    style.AntiAliasedFill    = true;
    style.DisabledAlpha      = 0.55f;

    ApplyThemeColors(theme);

    if (std::fabs(scale - 1.0f) > 0.01f) {
        style.ScaleAllSizes(scale);
    }

    return outFonts.regular != nullptr;
}

} // namespace obslite::ObsTheme
