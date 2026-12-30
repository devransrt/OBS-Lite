#include "ui/welcome_modal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace obslite {

namespace {

bool ContainsTokenCI(const std::string& s, const char* token) {
    if (!token || !*token) return true;
    std::string t(token);
    return std::search(s.begin(), s.end(), t.begin(), t.end(), [](char a, char b) {
        auto low = [](unsigned char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : static_cast<char>(c); };
        return low(static_cast<unsigned char>(a)) == low(static_cast<unsigned char>(b));
    }) != s.end();
}

void DrawMiniThemeMockup(
    ImDrawList* dl,
    const ImVec2& rMin,
    const ImVec2& rMax,
    bool isLightMockup) {
    using ObsTheme::Sp;
    const ImU32 bgCol      = isLightMockup ? IM_COL32(0xEA, 0xED, 0xF3, 0xFF) : IM_COL32(0x1D, 0x1F, 0x26, 0xFF);
    const ImU32 dockCol    = isLightMockup ? IM_COL32(0xFF, 0xFF, 0xFF, 0xFF) : IM_COL32(0x27, 0x2A, 0x33, 0xFF);
    const ImU32 prevCol    = isLightMockup ? IM_COL32(0x1E, 0x20, 0x28, 0xFF) : IM_COL32(0x13, 0x14, 0x1A, 0xFF);
    const ImU32 borderCol  = isLightMockup ? IM_COL32(0xC5, 0xCB, 0xD8, 0xFF) : IM_COL32(0x3C, 0x40, 0x4D, 0xFF);
    const ImU32 hdrCol     = isLightMockup ? IM_COL32(0xDF, 0xE3, 0xEC, 0xFF) : IM_COL32(0x32, 0x35, 0x40, 0xFF);
    const ImU32 accentCol  = IM_COL32(0x28, 0x4C, 0xB8, 0xFF);

    const float w = rMax.x - rMin.x;
    const float h = rMax.y - rMin.y;

    // Window outer frame
    dl->AddRectFilled(rMin, rMax, bgCol, Sp(4.0f));
    dl->AddRect(rMin, rMax, borderCol, Sp(4.0f), 0, 1.0f);

    // Top menu bar strip
    dl->AddRectFilled(
        ImVec2(rMin.x + 1.0f, rMin.y + 1.0f),
        ImVec2(rMax.x - 1.0f, rMin.y + Sp(8.0f)),
        hdrCol,
        Sp(3.0f),
        ImDrawFlags_RoundCornersTop);

    // Centered mini 16:9 preview box
    const float prevPadX = std::floor(w * 0.22f);
    const float prevTop = rMin.y + Sp(11.0f);
    const float prevBot = rMin.y + std::floor(h * 0.62f);
    dl->AddRectFilled(
        ImVec2(rMin.x + prevPadX, prevTop),
        ImVec2(rMax.x - prevPadX, prevBot),
        prevCol,
        Sp(2.0f));
    dl->AddRect(
        ImVec2(rMin.x + prevPadX, prevTop),
        ImVec2(rMax.x - prevPadX, prevBot),
        borderCol,
        Sp(2.0f));

    // 4 mini bottom docks
    const float dockTop = prevBot + Sp(4.0f);
    const float dockBot = rMax.y - Sp(5.0f);
    const float pad = Sp(6.0f);
    const float gap = Sp(4.0f);
    const float eachW = (w - pad * 2.0f - gap * 3.0f) * 0.25f;
    for (int i = 0; i < 4; ++i) {
        const float dx = rMin.x + pad + static_cast<float>(i) * (eachW + gap);
        dl->AddRectFilled(ImVec2(dx, dockTop), ImVec2(dx + eachW, dockBot), dockCol, Sp(2.0f));
        dl->AddRect(ImVec2(dx, dockTop), ImVec2(dx + eachW, dockBot), borderCol, Sp(2.0f));
        if (i == 0) {
            dl->AddRectFilled(ImVec2(dx + Sp(2.0f), dockTop + Sp(3.0f)), ImVec2(dx + eachW - Sp(2.0f), dockTop + Sp(7.0f)), accentCol, 1.0f);
        } else if (i == 3) {
            dl->AddRectFilled(ImVec2(dx + Sp(2.0f), dockTop + Sp(3.0f)), ImVec2(dx + eachW - Sp(2.0f), dockTop + Sp(8.0f)), accentCol, 1.0f);
        }
    }
}

void DrawBadgePill(
    ImDrawList* dl,
    ImFont* font,
    float fontSize,
    const ImVec2& rightTopAnchor,
    const char* text,
    ImU32 bgCol,
    ImU32 txtCol) {
    using ObsTheme::Sp;
    const ImVec2 ts = font ? font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text) : ImGui::CalcTextSize(text);
    const float padX = Sp(8.0f);
    const float padY = Sp(2.0f);
    const float pillW = ts.x + padX * 2.0f;
    const float pillH = ts.y + padY * 2.0f;
    const ImVec2 pMin(rightTopAnchor.x - pillW, rightTopAnchor.y);
    const ImVec2 pMax(rightTopAnchor.x, rightTopAnchor.y + pillH);
    dl->AddRectFilled(pMin, pMax, bgCol, Sp(4.0f));
    dl->AddText(font, fontSize, ImVec2(pMin.x + padX, pMin.y + padY), txtCol, text);
}

} // namespace

void WelcomeModal::Open(
    const AppConfig& cfg,
    const std::string& detectedEncoder,
    const std::string& primaryMonitorDesc) {
    m_isOpen = true;
    m_requestOpen = true;
    m_selectedTheme = cfg.theme;
    m_studioVoice = cfg.studioVoiceEnabled;
    m_liveMacrosEnabled = cfg.liveMacrosEnabled;
    m_encoderName = detectedEncoder.empty() ? "GPU Donanım Kodlayıcı" : detectedEncoder;
    m_monitorDesc = primaryMonitorDesc.empty() ? "1920x1080 @ 60Hz" : primaryMonitorDesc;

    const bool hasDiscreteGpu =
        ContainsTokenCI(m_encoderName, "NVENC") ||
        ContainsTokenCI(m_encoderName, "NVIDIA") ||
        ContainsTokenCI(m_encoderName, "AMF") ||
        ContainsTokenCI(m_encoderName, "AMD");

    m_recommendedPreset = hasDiscreteGpu
        ? QualityPreset::FullHd60Fast
        : QualityPreset::MinecraftPerformance;

    if (cfg.onboardingCompleted) {
        if (cfg.activePreset == QualityPreset::MinecraftPerformance ||
            cfg.activePreset == QualityPreset::FullHd60Fast ||
            cfg.activePreset == QualityPreset::Uhd4k60) {
            m_selectedPreset = cfg.activePreset;
        } else {
            m_selectedPreset = m_recommendedPreset;
        }
    } else {
        m_selectedPreset = m_recommendedPreset;
    }
}

WelcomeModalActions WelcomeModal::Render(AppConfig& inOutLiveCfg, const ObsTheme::Fonts& fonts) {
    WelcomeModalActions actions;
    if (!m_isOpen) {
        return actions;
    }

    if (m_requestOpen) {
        ImGui::OpenPopup("##ObsLiteWelcomePopup");
        m_requestOpen = false;
    }

    using ObsTheme::Sp;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float maxW = vp ? std::max(Sp(480.0f), vp->Size.x * 0.92f) : Sp(780.0f);
    const float maxH = vp ? std::max(Sp(360.0f), vp->Size.y * 0.92f) : Sp(628.0f);
    const float winW = std::min(Sp(780.0f), maxW);
    const float winH = std::min(Sp(628.0f), maxH);
    if (vp) {
        ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    }
    ImGui::SetNextWindowSize(ImVec2(winW, winH), ImGuiCond_Always);

    bool open = true;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ObsTheme::BgWindow);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(22.0f), Sp(18.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Sp(10.0f), Sp(10.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, Sp(6.0f));

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    const bool visible = ImGui::BeginPopupModal("##ObsLiteWelcomePopup", &open, flags);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();

    if (!visible) {
        if (!open) m_isOpen = false;
        return actions;
    }

    ImFont* boldFont = fonts.bold ? fonts.bold : ImGui::GetFont();
    ImFont* regFont = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* smallFont = fonts.small ? fonts.small : ImGui::GetFont();
    const float smallPx = smallFont ? smallFont->FontSize : ImGui::GetFontSize();
    const float boldPx = boldFont ? boldFont->FontSize : ImGui::GetFontSize();

    const ImGuiStyle& st = ImGui::GetStyle();
    const float footerBtnH = std::max(Sp(34.0f), ImGui::GetFrameHeight() + Sp(6.0f));
    const float footerBtnW = Sp(156.0f);
    const float footerReserveH = footerBtnH + st.ItemSpacing.y * 2.0f + Sp(6.0f);

    // 1. Fixed Header
    if (boldFont) ImGui::PushFont(boldFont);
    ImGui::TextUnformatted("OBS-Lite'a Hoş Geldiniz");
    if (boldFont) ImGui::PopFont();

    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
    if (smallFont) ImGui::PushFont(smallFont);
    ImGui::Text("Algılanan GPU: %s   •   Birincil Ekran: %s", m_encoderName.c_str(), m_monitorDesc.c_str());
    if (smallFont) ImGui::PopFont();
    ImGui::PopStyleColor();

    ImGui::Separator();

    // 2. Scrollable content region guarantees footer never clips on compact 150%+ DPI screens
    const float scrollH = std::max(Sp(120.0f), ImGui::GetContentRegionAvail().y - footerReserveH);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgWindow);
    ImGui::BeginChild("##WelcomeBodyScroll", ImVec2(0.0f, scrollH), ImGuiChildFlags_None);
    ImGui::PopStyleColor();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float totalW = ImGui::GetContentRegionAvail().x;

    // Theme Selection (50% / 50% symmetrical preview cards)
    if (boldFont) ImGui::PushFont(boldFont);
    ImGui::TextUnformatted("1. Görünüm Teması Seçimi");
    if (boldFont) ImGui::PopFont();

    const float themeGap = Sp(14.0f);
    const float themeW = std::floor((totalW - themeGap) * 0.5f);
    const float mockH = Sp(74.0f);
    const float themeH = mockH + boldPx + smallPx + Sp(32.0f);

    auto drawThemeCard = [&](const char* id, AppTheme themeVal, const char* title, const char* desc, bool isLightCard) {
        const bool selected = (m_selectedTheme == themeVal);
        const ImVec2 pMin = ImGui::GetCursorScreenPos();
        const ImVec2 pMax(pMin.x + themeW, pMin.y + themeH);

        if (ImGui::InvisibleButton(id, ImVec2(themeW, themeH))) {
            if (m_selectedTheme != themeVal) {
                m_selectedTheme = themeVal;
                inOutLiveCfg.theme = themeVal;
                actions.themeChanged = true;
            }
        }
        const bool hovered = ImGui::IsItemHovered();

        const ImU32 cardBg = ObsTheme::BgBaseU32;
        const ImU32 cardBd = selected ? ObsTheme::PrimaryU32 : (hovered ? ObsTheme::Grey1U32 : ObsTheme::BorderU32);
        dl->AddRectFilled(pMin, pMax, cardBg, Sp(6.0f));
        dl->AddRect(pMin, pMax, cardBd, Sp(6.0f), 0, selected ? 2.0f : 1.0f);

        const ImVec2 mockMin(pMin.x + Sp(12.0f), pMin.y + Sp(10.0f));
        const ImVec2 mockMax(pMax.x - Sp(12.0f), pMin.y + Sp(10.0f) + mockH);
        DrawMiniThemeMockup(dl, mockMin, mockMax, isLightCard);

        const float titleY = mockMax.y + Sp(8.0f);
        dl->PushClipRect(pMin, pMax, true);
        dl->AddText(boldFont, boldPx, ImVec2(pMin.x + Sp(12.0f), titleY), ObsTheme::TextU32, title);
        dl->AddText(smallFont, smallPx, ImVec2(pMin.x + Sp(12.0f), titleY + boldPx + Sp(3.0f)), ObsTheme::TextMutedU32, desc);

        if (selected) {
            DrawBadgePill(dl, smallFont, smallPx, ImVec2(pMax.x - Sp(12.0f), titleY), "Seçili", ObsTheme::PrimaryU32, ObsTheme::TextOnPrimaryU32);
        }
        dl->PopClipRect();
    };

    drawThemeCard("##ThemeDarkCard", AppTheme::Dark, "Koyu Tema (OBS Yami)", "Gece ve oyun için mat koyu arayüz", false);
    ImGui::SameLine(0.0f, themeGap);
    drawThemeCard("##ThemeLightCard", AppTheme::Light, "Açık Tema (Beyaz)", "Gündüz çalışma için ferah beyaz arayüz", true);

    // Preset Selection (33.3% / 33.3% / 33.3% symmetrical cards)
    if (boldFont) ImGui::PushFont(boldFont);
    ImGui::TextUnformatted("2. Bilgisayarınıza Uygun Hızlı Profil");
    if (boldFont) ImGui::PopFont();

    const float pGap = Sp(12.0f);
    const float pW = std::floor((totalW - pGap * 2.0f) / 3.0f);
    const float pH = boldPx + smallPx * 2.0f + Sp(46.0f);

    auto drawPresetCard = [&](const char* id, QualityPreset preset, const char* title, const char* line1, const char* line2) {
        const bool selected = (m_selectedPreset == preset);
        const bool recommended = (m_recommendedPreset == preset);
        const ImVec2 pMin = ImGui::GetCursorScreenPos();
        const ImVec2 pMax(pMin.x + pW, pMin.y + pH);

        if (ImGui::InvisibleButton(id, ImVec2(pW, pH))) {
            m_selectedPreset = preset;
        }
        const bool hovered = ImGui::IsItemHovered();

        const ImU32 cardBd = selected ? ObsTheme::PrimaryU32 : (hovered ? ObsTheme::Grey1U32 : ObsTheme::BorderU32);
        dl->AddRectFilled(pMin, pMax, ObsTheme::BgBaseU32, Sp(6.0f));
        dl->AddRect(pMin, pMax, cardBd, Sp(6.0f), 0, selected ? 2.0f : 1.0f);

        const float padX = Sp(12.0f);
        dl->PushClipRect(pMin, pMax, true);
        dl->AddText(boldFont, boldPx, ImVec2(pMin.x + padX, pMin.y + Sp(12.0f)), ObsTheme::TextU32, title);
        dl->AddText(smallFont, smallPx, ImVec2(pMin.x + padX, pMin.y + Sp(18.0f) + boldPx + Sp(4.0f)), ObsTheme::TextLightU32, line1);
        dl->AddText(smallFont, smallPx, ImVec2(pMin.x + padX, pMin.y + Sp(22.0f) + boldPx + smallPx + Sp(4.0f)), ObsTheme::TextMutedU32, line2);

        if (selected) {
            DrawBadgePill(dl, smallFont, smallPx, ImVec2(pMax.x - Sp(10.0f), pMin.y + Sp(11.0f)), "Seçili", ObsTheme::PrimaryU32, ObsTheme::TextOnPrimaryU32);
        } else if (recommended) {
            DrawBadgePill(dl, smallFont, smallPx, ImVec2(pMax.x - Sp(10.0f), pMin.y + Sp(11.0f)), "Önerilen", ObsTheme::Grey5U32, ObsTheme::TextLightU32);
        }
        dl->PopClipRect();
    };

    drawPresetCard("##PreLaptop", QualityPreset::MinecraftPerformance, "Hafif / Laptop", "1280x720  •  60 FPS", "8.5 Mbps  •  Düşük Yük");
    ImGui::SameLine(0.0f, pGap);
    drawPresetCard("##PreFhd60", QualityPreset::FullHd60Fast, "Full HD Akıcı", "1920x1080  •  60 FPS", "20 Mbps  •  Net Oyun Kaydı");
    ImGui::SameLine(0.0f, pGap);
    drawPresetCard("##Pre4k60", QualityPreset::Uhd4k60, "Harici GPU 4K", "3840x2160  •  60 FPS", "65 Mbps  •  HEVC Donanım");

    // Studio Broadcast Voice Card
    const float studioCardH = ImGui::GetFrameHeight() + smallPx + Sp(26.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgBase);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(14.0f), Sp(10.0f)));
    ImGui::BeginChild(
        "##WelcomeStudioCard",
        ImVec2(totalW, studioCardH),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::Checkbox("Stüdyo Ses Modunu Etkinleştir (Mini Broadcast + Kısık Ses Yükseltme)", &m_studioVoice);
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
    if (smallFont) ImGui::PushFont(smallFont);
    ImGui::TextUnformatted("Gerçek zamanlı spektral gürültü engelleme, kısık konuşma koruma, yayın EQ ve vokal kompresör.");
    if (smallFont) ImGui::PopFont();
    ImGui::PopStyleColor();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    // Live Recording Macros Showcase Card (inactive by default; user opts in)
    const float macroCardH = ImGui::GetFrameHeight() + smallPx * 3.8f + Sp(38.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgBase);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(14.0f), Sp(10.0f)));
    ImGui::BeginChild(
        "##WelcomeMacrosCard",
        ImVec2(totalW, macroCardH),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::Checkbox("Canlı Kayıt Makro Kısayollarını Etkinleştir (Başlangıçta Kapalı)", &m_liveMacrosEnabled);
    if (smallFont) ImGui::PushFont(smallFont);
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
    if (ImGui::BeginTable("##WelcomeMacroOverview", 2, ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextUnformatted("F12 / Shift+F12: 2x / 4x Hızlandır (Aç/Kapa)");
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted("F7: Önemli An İşareti (_isaretler.txt)");

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextUnformatted("F11 / Shift+F11: Son 5 sn / 10 sn Kırp");
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted("Ctrl+F9: Dosyayı Böl   |   Ctrl+F8: Stüdyo Ses");

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextUnformatted("Ctrl+F11: Anlık Ekran Görüntüsü (PNG)");
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted("Ctrl+Shift+B: Gizlilik Siyah Ekranı");
        ImGui::EndTable();
    }
    ImGui::PopStyleColor();
    if (smallFont) ImGui::PopFont();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    ImGui::EndChild();

    // 3. Pinned Symmetrical Footer
    ImGui::Separator();

    const float noteOffsetY = std::max(0.0f, (footerBtnH - smallPx) * 0.5f);
    const float startX = ImGui::GetCursorPosX();
    const float startY = ImGui::GetCursorPosY();
    const float availFooterW = ImGui::GetContentRegionAvail().x;

    ImGui::SetCursorPos(ImVec2(startX, startY + noteOffsetY));
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
    if (smallFont) ImGui::PushFont(smallFont);
    ImGui::TextUnformatted("Tüm ayarları istediğiniz zaman Ayarlar menüsünden değiştirebilirsiniz.");
    if (smallFont) ImGui::PopFont();
    ImGui::PopStyleColor();

    ImGui::SetCursorPos(ImVec2(startX + availFooterW - footerBtnW, startY));
    ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextOnPrimary);
    if (boldFont) ImGui::PushFont(boldFont);
    if (ImGui::Button("Hemen Başla", ImVec2(footerBtnW, footerBtnH))) {
        inOutLiveCfg.theme = m_selectedTheme;
        ApplyQualityPreset(inOutLiveCfg, m_selectedPreset);
        inOutLiveCfg.autoPausePreviewOnRecord = (m_selectedPreset == QualityPreset::MinecraftPerformance);
        inOutLiveCfg.studioVoiceEnabled = m_studioVoice;
        inOutLiveCfg.liveMacrosEnabled = m_liveMacrosEnabled;
        inOutLiveCfg.onboardingCompleted = true;
        actions.completed = true;
        m_isOpen = false;
        ImGui::CloseCurrentPopup();
    }
    if (boldFont) ImGui::PopFont();
    ImGui::PopStyleColor(4);

    if (!open) {
        inOutLiveCfg.onboardingCompleted = true;
        actions.completed = true;
        m_isOpen = false;
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
    (void)regFont;
    return actions;
}

} // namespace obslite
