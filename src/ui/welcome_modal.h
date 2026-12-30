#pragma once

#include "core/types.h"
#include "ui/obs_theme.h"

#include <string>

namespace obslite {

struct WelcomeModalActions {
    bool themeChanged = false;
    bool completed = false;
};

/// Symmetrical first-run welcome/onboarding dialog allowing every user to pick
/// Dark/Light theme, recommended recording preset for their GPU, and Studio Voice DSP.
class WelcomeModal {
public:
    void Open(
        const AppConfig& cfg,
        const std::string& detectedEncoder,
        const std::string& primaryMonitorDesc);

    bool IsOpen() const { return m_isOpen; }

    WelcomeModalActions Render(AppConfig& inOutLiveCfg, const ObsTheme::Fonts& fonts);

private:
    bool m_isOpen = false;
    bool m_requestOpen = false;
    AppTheme m_selectedTheme = AppTheme::Dark;
    QualityPreset m_selectedPreset = QualityPreset::MinecraftPerformance;
    QualityPreset m_recommendedPreset = QualityPreset::MinecraftPerformance;
    bool m_studioVoice = false;
    bool m_liveMacrosEnabled = false;
    std::string m_encoderName = "GPU Donanım Kodlayıcı";
    std::string m_monitorDesc = "1920x1080 @ 60Hz";
};

} // namespace obslite
