#pragma once

#include "core/types.h"
#include "imgui.h"

#include <cmath>
#include <string>

#ifdef small
#undef small
#endif

namespace obslite::ObsTheme {

inline float UiScale = 1.0f;
inline float Sp(float px) {
    return std::round(px * UiScale);
}

// Active OBS theme palette (initialized to official obsproject/obs-studio Yami.obt Dark colors;
// updated dynamically when switching between AppTheme::Dark and AppTheme::Light).
inline ImVec4 BgWindow      = ImVec4(0x1D / 255.0f, 0x1F / 255.0f, 0x26 / 255.0f, 1.0f); // #1D1F26
inline ImVec4 BgBase        = ImVec4(0x27 / 255.0f, 0x2A / 255.0f, 0x33 / 255.0f, 1.0f); // #272A33
inline ImVec4 BgPreview     = ImVec4(0x13 / 255.0f, 0x14 / 255.0f, 0x1A / 255.0f, 1.0f); // #13141A
inline ImVec4 Grey5         = ImVec4(0x32 / 255.0f, 0x35 / 255.0f, 0x40 / 255.0f, 1.0f); // #323540
inline ImVec4 Border        = ImVec4(0x3C / 255.0f, 0x40 / 255.0f, 0x4D / 255.0f, 1.0f); // #3C404D
inline ImVec4 ButtonBg      = ImVec4(0x3C / 255.0f, 0x40 / 255.0f, 0x4D / 255.0f, 1.0f); // #3C404D
inline ImVec4 ButtonHover   = ImVec4(0x46 / 255.0f, 0x4B / 255.0f, 0x59 / 255.0f, 1.0f); // #464B59
inline ImVec4 ButtonDown    = ImVec4(0x1D / 255.0f, 0x1F / 255.0f, 0x26 / 255.0f, 1.0f); // #1D1F26
inline ImVec4 Grey1         = ImVec4(0x5B / 255.0f, 0x62 / 255.0f, 0x73 / 255.0f, 1.0f); // #5B6273
inline ImVec4 Primary       = ImVec4(0x28 / 255.0f, 0x4C / 255.0f, 0xB8 / 255.0f, 1.0f); // #284CB8
inline ImVec4 PrimaryLight  = ImVec4(0x47 / 255.0f, 0x6B / 255.0f, 0xD7 / 255.0f, 1.0f); // #476BD7
inline ImVec4 PrimaryDark   = ImVec4(0x21 / 255.0f, 0x3E / 255.0f, 0x97 / 255.0f, 1.0f); // #213E97
inline ImVec4 Text          = ImVec4(0xFF / 255.0f, 0xFF / 255.0f, 0xFF / 255.0f, 1.0f); // #FFFFFF
inline ImVec4 TextLight     = ImVec4(0xE1 / 255.0f, 0xE1 / 255.0f, 0xE1 / 255.0f, 1.0f); // #E1E1E1
inline ImVec4 TextMuted     = ImVec4(0x96 / 255.0f, 0x96 / 255.0f, 0x96 / 255.0f, 1.0f); // #969696
inline ImVec4 TextOnPrimary = ImVec4(0xFF / 255.0f, 0xFF / 255.0f, 0xFF / 255.0f, 1.0f); // #FFFFFF
inline ImVec4 GreenLit      = ImVec4(0x37 / 255.0f, 0xD2 / 255.0f, 0x47 / 255.0f, 1.0f); // #37D247
inline ImVec4 GreenUnlit    = ImVec4(0x17 / 255.0f, 0x64 / 255.0f, 0x1E / 255.0f, 1.0f); // #17641E
inline ImVec4 YellowLit     = ImVec4(0xE5 / 255.0f, 0xAF / 255.0f, 0x24 / 255.0f, 1.0f); // #E5AF24
inline ImVec4 YellowUnlit   = ImVec4(0x6E / 255.0f, 0x52 / 255.0f, 0x0D / 255.0f, 1.0f); // #6E520D
inline ImVec4 RedLit        = ImVec4(0xE3 / 255.0f, 0x3B / 255.0f, 0x57 / 255.0f, 1.0f); // #E33B57
inline ImVec4 RedUnlit      = ImVec4(0x7D / 255.0f, 0x12 / 255.0f, 0x24 / 255.0f, 1.0f); // #7D1224

// Packed ImU32 counterparts synchronized with ApplyThemeColors()
inline ImU32 BgWindowU32      = IM_COL32(0x1D, 0x1F, 0x26, 0xFF);
inline ImU32 BgBaseU32        = IM_COL32(0x27, 0x2A, 0x33, 0xFF);
inline ImU32 BgPreviewU32     = IM_COL32(0x13, 0x14, 0x1A, 0xFF);
inline ImU32 Grey5U32         = IM_COL32(0x32, 0x35, 0x40, 0xFF);
inline ImU32 BorderU32        = IM_COL32(0x3C, 0x40, 0x4D, 0xFF);
inline ImU32 ButtonBgU32      = IM_COL32(0x3C, 0x40, 0x4D, 0xFF);
inline ImU32 ButtonHoverU32   = IM_COL32(0x46, 0x4B, 0x59, 0xFF);
inline ImU32 ButtonDownU32    = IM_COL32(0x1D, 0x1F, 0x26, 0xFF);
inline ImU32 Grey1U32         = IM_COL32(0x5B, 0x62, 0x73, 0xFF);
inline ImU32 PrimaryU32       = IM_COL32(0x28, 0x4C, 0xB8, 0xFF);
inline ImU32 PrimaryLightU32  = IM_COL32(0x47, 0x6B, 0xD7, 0xFF);
inline ImU32 PrimaryDarkU32   = IM_COL32(0x21, 0x3E, 0x97, 0xFF);
inline ImU32 TextU32          = IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);
inline ImU32 TextLightU32     = IM_COL32(0xE1, 0xE1, 0xE1, 0xFF);
inline ImU32 TextMutedU32     = IM_COL32(0x96, 0x96, 0x96, 0xFF);
inline ImU32 TextOnPrimaryU32 = IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);
inline ImU32 GreenLitU32      = IM_COL32(0x37, 0xD2, 0x47, 0xFF);
inline ImU32 GreenUnlitU32    = IM_COL32(0x17, 0x64, 0x1E, 0xFF);
inline ImU32 YellowLitU32     = IM_COL32(0xE5, 0xAF, 0x24, 0xFF);
inline ImU32 YellowUnlitU32   = IM_COL32(0x6E, 0x52, 0x0D, 0xFF);
inline ImU32 RedLitU32        = IM_COL32(0xE3, 0x3B, 0x57, 0xFF);
inline ImU32 RedUnlitU32      = IM_COL32(0x7D, 0x12, 0x24, 0xFF);

struct Fonts {
    ImFont* regular = nullptr;
    ImFont* bold = nullptr;
    ImFont* small = nullptr;
    ImFont* status = nullptr;
};

/// Updates palette tokens and ImGui style colors for Dark (OBS Yami) or Light (Beyaz) mode.
void ApplyThemeColors(AppTheme theme);

/// Returns currently applied theme mode.
AppTheme GetActiveTheme();

/// Loads Segoe UI fonts with Turkish glyph coverage and applies OBS theme geometry + colors.
bool LoadFontsAndApplyStyle(Fonts& outFonts, float dpiScale = 1.0f, AppTheme theme = AppTheme::Dark);

/// Converts UTF-16 std::wstring to UTF-8 std::string via WideCharToMultiByte.
std::string WideToUtf8(const std::wstring& wstr);

} // namespace obslite::ObsTheme
